/**
 * @file device_id.cpp
 * @brief Hardware-derived device identity — implementation
 * @author Falcon Team
 * @date 2026-12-02
 *
 * 平台采集面：
 *   Linux   /sys/class/dmi/id/{board_vendor,board_serial,chassis_serial}
 *   Windows GetSystemFirmwareTable('RSMB')（SMBIOS 原始表，解析 Type 1/2；
 *           不引 WMI COM 依赖，守护进程/服务会话里 WMI 常不可用）
 *   macOS   sysctl kern.uuid（IOPlatformUUID 同源）
 *   其他    平台标志占位元组（kDiskFallback 路径）
 *
 * 密码学面全部走 OpenSSL EVP（RFC 9382 同款审计组件原则——本仓不自实现
 * 原语）：HKDF-SHA256 提取-展开，Ed25519 种子→密钥对。
 */

#include "falcon/protocols/net/device_id.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

#include <openssl/evp.h>
#include <openssl/kdf.h>

#if defined(__linux__)
#include <unistd.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#endif

namespace falcon::net {
namespace {

/* ------------------------------------------------------------------ */
/* Crockford Base32（RFC 4648 字母表去掉易混 I L O U，解码表接受抄写   */
/* 常见误读字母）                                                      */
/* ------------------------------------------------------------------ */

const char* const kCrockfordAlphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

int crockford_decode(char c)
{
    switch (c) {
    case '0': case 'O': case 'o': return 0;
    case '1': case 'I': case 'i': case 'L': case 'l': return 1;
    case '2': return 2;
    case '3': return 3;
    case '4': return 4;
    case '5': return 5;
    case '6': return 6;
    case '7': return 7;
    case '8': return 8;
    case '9': return 9;
    case 'A': case 'a': return 10;
    case 'B': case 'b': return 11;
    case 'C': case 'c': return 12;
    case 'D': case 'd': return 13;
    case 'E': case 'e': return 14;
    case 'F': case 'f': return 15;
    case 'G': case 'g': return 16;
    case 'H': case 'h': return 17;
    case 'J': case 'j': return 18;
    case 'K': case 'k': return 19;
    case 'M': case 'm': return 20;
    case 'N': case 'n': return 21;
    case 'P': case 'p': return 22;
    case 'Q': case 'q': return 23;
    case 'R': case 'r': return 24;
    case 'S': case 's': return 25;
    case 'T': case 't': return 26;
    case 'V': case 'v': return 27;
    case 'W': case 'w': return 28;
    case 'X': case 'x': return 29;
    case 'Y': case 'y': return 30;
    case 'Z': case 'z': return 31;
    default: return -1;
    }
}

std::string crockford_encode(const uint8_t* data, std::size_t len)
{
    // 160 bit → 32 字符（每字符 5 bit）
    std::string out;
    out.reserve(32);
    uint32_t buffer = 0;
    int bits = 0;
    for (std::size_t i = 0; i < len; ++i) {
        buffer = (buffer << 8) | data[i];
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            out += kCrockfordAlphabet[(buffer >> bits) & 0x1F];
        }
    }
    if (bits > 0) {
        out += kCrockfordAlphabet[(buffer << (5 - bits)) & 0x1F];
    }
    return out;
}

/// 简单校验函数：模 31 加权（避免 Base32 5bit 对齐复杂度），捕获
/// 单字符替换；相邻交换由加权位置区分捕获。非密码学校验——仅防手误。
uint8_t display_checksum(const std::string& body10)
{
    uint32_t sum = 0;
    for (std::size_t i = 0; i < body10.size(); ++i) {
        const int v = crockford_decode(body10[i]);
        sum = (sum * 32 + static_cast<uint32_t>(v)) % 991; // 991 素数
    }
    return static_cast<uint8_t>(sum % 32);
}

/* ------------------------------------------------------------------ */
/* 规范化元组：字段按固定顺序拼接，前缀一个存在标志字节。序列号        */
/* 缺失（通用值 "None"/"To Be Filled"/空）按缺失处理—— tuple 只含     */
/* 真实存在的字段。                                                    */
/* ------------------------------------------------------------------ */

bool is_placeholder_serial(const std::string& s)
{
    if (s.empty()) {
        return true;
    }
    std::string lower;
    lower.reserve(s.size());
    for (char c : s) {
        lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    static const char* const kPlaceholders[] = {
        "none", "not specified", "to be filled by o.e.m.",
        "default string", "system serial number", "0", "unknown", "n/a",
    };
    for (const char* p : kPlaceholders) {
        if (lower == p) {
            return true;
        }
    }
    return false;
}

void append_field(std::vector<uint8_t>& out, uint8_t tag,
                  const std::string& value)
{
    out.push_back(tag);
    out.push_back(static_cast<uint8_t>(value.size()));
    out.insert(out.end(), value.begin(), value.end());
}

/// 二进制字段（DDC-001 EK 公钥 ~300 字节超 uint8 长度）：tag + 16 位
/// 大端长度 + 原始字节。仅新 tag（0x06）使用该编码，既有字段不动。
void append_blob(std::vector<uint8_t>& out, uint8_t tag,
                 const std::vector<uint8_t>& blob)
{
    out.push_back(tag);
    out.push_back(static_cast<uint8_t>((blob.size() >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(blob.size() & 0xFF));
    out.insert(out.end(), blob.begin(), blob.end());
}

#if defined(__linux__)

bool read_file_trimmed(const char* path, std::string& out)
{
    std::ifstream f(path);
    if (!f.is_open()) {
        return false;
    }
    std::getline(f, out);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r'
                            || out.back() == ' ')) {
        out.pop_back();
    }
    return true;
}

bool read_dmi(const char* name, std::string& out)
{
    // serial/product_* 是 root-only（0400）：daemon 常以 root 跑（直读
    // 即得）；非特权进程有界回退一次 `sudo -n`（non-interactive，立即
    // 失败），仍不可得则该字段按缺失处理——绝不阻塞、绝不弹权框
    // （桌面授权流属 DDC-005 的 UI/daemon 职责面）。
    const std::string path = std::string("/sys/class/dmi/id/") + name;
    std::string v;
    if (read_file_trimmed(path.c_str(), v) && !is_placeholder_serial(v)) {
        out = v;
        return true;
    }
#if defined(__linux__)
    std::string via_sudo;
    const std::string cmd = "sudo -n cat " + path + " 2>/dev/null";
    FILE* pipe = popen(cmd.c_str(), "r");
    if (pipe) {
        char buf[256];
        if (fgets(buf, sizeof(buf), pipe)) {
            via_sudo = buf;
        }
        pclose(pipe);
    }
    while (!via_sudo.empty()
           && (via_sudo.back() == '\n' || via_sudo.back() == '\r')) {
        via_sudo.pop_back();
    }
    if (!via_sudo.empty() && !is_placeholder_serial(via_sudo)) {
        out = via_sudo;
        return true;
    }
#endif
    return false;
}

/// DDC-001 L1：TPM 2.0 EK 公钥采集（Linux）。
/// 存在性：/sys/class/tpm/{tpmrm0,tpm0}（内核字符设备已驱动）；
/// EK 公钥：tpm2-tools 的 tpm2_readpublic 只读 EK 持久句柄 0x81010001，
/// 落临时文件读回（输出路径跨工具版本最稳），带 timeout 防真实 TPM
/// 设备读挂死。工具缺席 / EK 未 provisioned / 任何失败 → nullopt，
/// 上层降级 DMI。非交互有界，绝不等待用户（与 read_dmi 的 sudo -n
/// 同纪律）；只读，不创建/改写任何 TPM 对象。
std::optional<TpmEk> probe_tpm_ek_linux()
{
    std::error_code ec;
    const bool tpm_node =
        std::filesystem::exists("/sys/class/tpm/tpmrm0", ec) ||
        std::filesystem::exists("/sys/class/tpm/tpm0", ec);
    if (!tpm_node) {
        return std::nullopt;
    }
    static std::atomic<uint32_t> probe_seq{0};
    const std::filesystem::path out = std::filesystem::temp_directory_path(ec)
        / ("falcon-ek-" + std::to_string(::getpid()) + "-"
           + std::to_string(probe_seq.fetch_add(1)) + ".pub");
    if (ec) {
        return std::nullopt;
    }
    const std::string cmd = "timeout 5 tpm2_readpublic -c 0x81010001 -o "
                            + out.generic_string() + " 2>/dev/null";
    FILE* pipe = popen(cmd.c_str(), "r");
    bool ok = false;
    if (pipe) {
        char drain[256];
        while (fgets(drain, sizeof(drain), pipe) != nullptr) {
            // 排干 stdout，防对端管道写满阻塞
        }
        ok = pclose(pipe) == 0;
    }
    if (ok) {
        std::ifstream f(out, std::ios::binary);
        if (f) {
            std::vector<uint8_t> pub((std::istreambuf_iterator<char>(f)),
                                     std::istreambuf_iterator<char>());
            if (!pub.empty()) {
                TpmEk ek;
                ek.ek_public = std::move(pub);
                ek.description = "TPM 2.0 EK (tpm2-tools, handle 0x81010001)";
                std::filesystem::remove(out, ec);
                return ek;
            }
        }
    }
    std::filesystem::remove(out, ec);
    return std::nullopt;
}

#endif

#if defined(_WIN32)

/// SMBIOS 原始表头（System Management BIOS Reference Specification）
#pragma pack(push, 1)
struct RawSmbiosData {
    uint8_t used_20_calling;
    uint8_t smbios_major_version;
    uint8_t smbios_minor_version;
    uint8_t dmi_revision;
    uint32_t length;
    uint8_t smbios_data[1];
};
struct SmiosHeader {
    uint8_t type;
    uint8_t length;
    uint16_t handle;
};
#pragma pack(pop)

/// 从 SMBIOS 结构化数据取以 NUL 结尾的多字符串第 idx 个（1-based）
std::string smbios_string(const uint8_t* table_start, const SmiosHeader* h,
                          int idx)
{
    if (idx <= 0) {
        return {};
    }
    const uint8_t* p = reinterpret_cast<const uint8_t*>(h) + h->length;
    for (int i = 1; *p != 0; ++i) {
        const char* s = reinterpret_cast<const char*>(p);
        const std::size_t n = std::strlen(s);
        if (i == idx) {
            return std::string(s, n);
        }
        p += n + 1;
    }
    return {};
}

/// Type 1 = System（serial=string[2]）, Type 2 = Baseboard
/// （manufacturer=string[1], serial=string[2]）。非字符串字段不做——
/// 两个序列号足够区分整机，且版本字段 OEM 填写质量参差。
void parse_smbios(const uint8_t* data, std::size_t len,
                  std::string& board_vendor, std::string& board_serial,
                  std::string& chassis_serial)
{
    std::size_t off = 0;
    while (off + sizeof(SmiosHeader) <= len) {
        const auto* h = reinterpret_cast<const SmiosHeader*>(data + off);
        if (h->type == 127) { // End-of-Table
            break;
        }
        if (h->length < sizeof(SmiosHeader)) {
            break;
        }
        if (h->type == 1) {
            chassis_serial = smbios_string(data + off, h, 2);
        } else if (h->type == 2) {
            board_vendor = smbios_string(data + off, h, 1);
            board_serial = smbios_string(data + off, h, 2);
        }
        // 跳过本结构（length 含固定部分）+ 字符串区（双 NUL 结尾）
        const uint8_t* p = data + off + h->length;
        while (p + 1 < data + len && (p[0] != 0 || p[1] != 0)) {
            ++p;
        }
        off = static_cast<std::size_t>(p - data) + 2;
    }
}

#endif

/* ------------------------------------------------------------------ */
/* HKDF-SHA256 提取-展开（RFC 5869；OpenSSL EVP_PKEY_HKDF）             */
/* ------------------------------------------------------------------ */

bool hkdf_sha256(const std::vector<uint8_t>& ikm,
                 const std::string& salt,
                 const std::string& info,
                 uint8_t* out, std::size_t out_len)
{
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF, nullptr);
    if (!ctx) {
        return false;
    }
    bool ok = EVP_PKEY_derive_init(ctx) > 0
        && EVP_PKEY_CTX_set_hkdf_md(ctx, EVP_sha256()) > 0
        && EVP_PKEY_CTX_set1_hkdf_salt(ctx,
               reinterpret_cast<const uint8_t*>(salt.data()),
               static_cast<int>(salt.size())) > 0
        && EVP_PKEY_CTX_set1_hkdf_key(ctx, ikm.data(),
               static_cast<int>(ikm.size())) > 0
        && EVP_PKEY_CTX_add1_hkdf_info(ctx,
               reinterpret_cast<const uint8_t*>(info.data()),
               static_cast<int>(info.size())) > 0
        && EVP_PKEY_derive(ctx, out, &out_len) > 0;
    EVP_PKEY_CTX_free(ctx);
    return ok;
}

} // namespace

/// L2：DMI/SMBIOS 元组采集（平台分支 + 规范化，DDC-002 批既有逻辑）
HardwareFingerprint collect_dmi_tuple()
{
    HardwareFingerprint fp;
    std::string board_vendor;
    std::string board_serial;
    std::string chassis_serial;
    std::string product_uuid;

#if defined(__linux__)
    read_dmi("board_vendor", board_vendor);
    read_dmi("board_serial", board_serial);
    read_dmi("chassis_serial", chassis_serial);
    // VM（PVE/qemu 等）不注入序列号，但 product_uuid（SMBIOS Type 1，
    // 从 VM 配置派生）重装系统不变——同一采集面直接收进来。
    read_dmi("product_uuid", product_uuid);
#elif defined(_WIN32)
    const UINT smbios_size = GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    if (smbios_size > 0) {
        std::vector<uint8_t> buffer(smbios_size);
        if (GetSystemFirmwareTable('RSMB', 0, buffer.data(), smbios_size)
                == smbios_size) {
            // GetSystemFirmwareTable 返回 RawSMBIOSData 包头 + 表
            std::string v, bs, cs;
            parse_smbios(buffer.data() + 8, buffer.size() - 8, v, bs, cs);
            board_vendor = v;
            board_serial = bs;
            chassis_serial = cs;
        }
    }
#elif defined(__APPLE__)
    std::size_t len = 0;
    sysctlbyname("kern.uuid", nullptr, &len, nullptr, 0);
    if (len > 0) {
        std::vector<char> buf(len);
        if (sysctlbyname("kern.uuid", buf.data(), &len, nullptr, 0) == 0) {
            board_vendor = "Apple";
            board_serial = std::string(buf.data());
        }
    }
#endif

    uint8_t present = 0;
    std::vector<uint8_t> normalized;
    normalized.push_back(0x01); // 规范化版本标志
    if (!is_placeholder_serial(board_serial)) {
        present |= 0x01;
        append_field(normalized, 0x02, board_serial);
    }
    if (!is_placeholder_serial(chassis_serial)) {
        present |= 0x02;
        append_field(normalized, 0x03, chassis_serial);
    }
    if (!product_uuid.empty()) {
        present |= 0x08;
        append_field(normalized, 0x05, product_uuid);
    }
    // vendor 只是消歧字段：单序列号撞车时区分厂商；占位 vendor 也收——
    // 不影响存在标志（真实板子 vendor 缺失罕见，收进来退化行为=全同
    // 配置板同 ID，属已知边界）
    if (!board_vendor.empty()) {
        append_field(normalized, 0x04, board_vendor);
    }
    normalized[0] = static_cast<uint8_t>(0x01 | (present << 4));

    if (present != 0) {
        fp.source = HardwareSource::kDmiTuple;
        fp.description = "DMI/SMBIOS tuple";
    } else {
        // 无任何硬件序列号（VM/容器常见）：占位元组 + 调用方落盘兜底
        fp.source = HardwareSource::kNone;
        fp.description = "no hardware serials; disk fallback required";
    }
    fp.normalized = std::move(normalized);
    return fp;
}

std::optional<TpmEk> probe_tpm_ek_default()
{
#if defined(__linux__)
    return probe_tpm_ek_linux();
#else
    // Windows（NCrypt/PCP）与 macOS（无独立 TPM）EK 采集未接：
    // 如实 nullopt，上层走 DMI——不写无法本证伪的盲代码
    return std::nullopt;
#endif
}

HardwareFingerprint collect_hardware_fingerprint_with(
    const TpmEkProvider& tpm_ek)
{
    HardwareFingerprint fp = collect_dmi_tuple();
    if (!tpm_ek) {
        return fp;
    }
    // provider 抛异常按「EK 不可用」收口：采集永不向上抛
    std::optional<TpmEk> ek;
    try {
        ek = tpm_ek();
    } catch (...) {
        ek = std::nullopt;
    }
    if (!ek || ek->ek_public.empty()) {
        return fp;
    }
    // L1 命中：EK 公钥并入元组（tag 0x06 + 存在位 0x04），DMI 字段
    // 照常保留（同板同 TPM，锚定面更全）。source 翻 kTpmEk——含 EK
    // 字段的元组派生身份随 EK 走。
    append_blob(fp.normalized, 0x06, ek->ek_public);
    fp.normalized[0] = static_cast<uint8_t>(fp.normalized[0] | (0x04 << 4));
    const bool had_dmi = fp.source == HardwareSource::kDmiTuple;
    fp.source = HardwareSource::kTpmEk;
    fp.description = had_dmi ? std::string("TPM 2.0 EK + DMI fields")
                             : std::string("TPM 2.0 EK (no DMI serials)");
    if (!ek->description.empty()) {
        fp.description += ": ";
        fp.description += ek->description;
    }
    return fp;
}

HardwareFingerprint collect_hardware_fingerprint()
{
    return collect_hardware_fingerprint_with(probe_tpm_ek_default);
}

std::unique_ptr<DerivedKey> derive_seed(const HardwareFingerprint& fp)
{
    if (fp.normalized.empty() || fp.source == HardwareSource::kNone) {
        return nullptr;
    }
    auto out = std::make_unique<DerivedKey>();
    // salt/info 固定域分隔：falcon-device-id v1；换版本常量 = 换身份
    // 世代（升级须显式迁移，见设计文档 §3 边界）
    if (!hkdf_sha256(fp.normalized, "falcon-device-id-v1", "ed25519-seed",
                     out->seed.data(), out->seed.size())) {
        return nullptr;
    }
    return out;
}

bool ed25519_keypair_from_seed(const std::array<uint8_t, kDeviceSecretBytes>& seed,
                               DeviceIdentity& out)
{
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr,
                                                 seed.data(), seed.size());
    if (!key) {
        return false;
    }
    std::array<uint8_t, kDeviceIdBytes> pub{};
    std::size_t pub_len = pub.size();
    bool ok = EVP_PKEY_get_raw_public_key(key, pub.data(), &pub_len) > 0
        && pub_len == pub.size();
    EVP_PKEY_free(key);
    if (!ok) {
        return false;
    }
    out.public_key = pub;
    out.secret_key = seed;
    return true;
}

bool derive_device_identity(DeviceIdentity& out, HardwareFingerprint* fp_out)
{
    HardwareFingerprint fp = collect_hardware_fingerprint();
    if (fp_out) {
        *fp_out = fp;
    }
    return derive_device_identity_from(fp, out);
}

bool ed25519_sign(const std::array<uint8_t, kDeviceSecretBytes>& secret_key,
                  const std::vector<uint8_t>& message,
                  std::array<uint8_t, 64>& signature_out)
{
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr,
                                                 secret_key.data(), secret_key.size());
    if (!key) {
        return false;
    }
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    bool ok = false;
    if (ctx) {
        std::size_t sig_len = signature_out.size();
        ok = EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, key) > 0
            && EVP_DigestSign(ctx, signature_out.data(), &sig_len, message.data(),
                              message.size()) > 0
            && sig_len == signature_out.size();
        EVP_MD_CTX_free(ctx);
    }
    EVP_PKEY_free(key);
    return ok;
}

bool ed25519_verify(const std::array<uint8_t, kDeviceIdBytes>& public_key,
                    const std::vector<uint8_t>& message,
                    const std::array<uint8_t, 64>& signature)
{
    EVP_PKEY* key = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr,
                                                public_key.data(), public_key.size());
    if (!key) {
        return false;
    }
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    bool ok = false;
    if (ctx) {
        ok = EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, key) > 0
            && EVP_DigestVerify(ctx, signature.data(), signature.size(), message.data(),
                                message.size()) == 1;
        EVP_MD_CTX_free(ctx);
    }
    EVP_PKEY_free(key);
    return ok;
}

bool derive_device_identity_from(const HardwareFingerprint& fp, DeviceIdentity& out)
{
    auto seed = derive_seed(fp);
    if (!seed) {
        return false;
    }
    return ed25519_keypair_from_seed(seed->seed, out);
}

std::string device_display_code(const std::array<uint8_t, kDeviceIdBytes>& public_key)
{
    // 前 16 字节 = 128 bit 前缀 → 26 字符；取前 10 位作展示 + 2 位校验
    const std::string full = crockford_encode(public_key.data(), 16);
    const std::string body = full.substr(0, 10);
    const uint8_t check = display_checksum(body);
    const std::string check_s = std::string(1, kCrockfordAlphabet[check >> 3])
        + kCrockfordAlphabet[(check & 0x07) << 2];
    // 分组 FLCN-XXXXX-XXXXX-XX
    std::string out = "FLCN-";
    out += body.substr(0, 5);
    out += '-';
    out += body.substr(5, 5);
    out += '-';
    out += check_s;
    return out;
}

bool parse_display_code(const std::string& code, std::array<uint8_t, 16>& prefix_out)
{
    // 抄写容错：剥空白/连字符/FLCN 前缀，收 12 字符
    std::string clean;
    clean.reserve(12);
    for (char c : code) {
        if (c == '-' || c == ' ' || std::isspace(static_cast<unsigned char>(c))) {
            continue;
        }
        clean += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    if (clean.rfind("FLCN", 0) == 0) {
        clean = clean.substr(4);
    }
    if (clean.size() != 12) {
        return false;
    }
    const std::string body = clean.substr(0, 10);
    const std::string check = clean.substr(10, 2);
    if (display_checksum(body) != static_cast<uint8_t>(
            (crockford_decode(check[0]) << 3)
            | (crockford_decode(check[1]) >> 2))) {
        return false;
    }
    // 10 字符 = 50 bit → 不足 7 字节；前缀仅 80 bit 有效
    std::fill(prefix_out.begin(), prefix_out.end(), 0);
    uint64_t buffer = 0;
    int bits = 0;
    std::size_t byte_i = 0;
    for (char c : body) {
        buffer = (buffer << 5) | static_cast<uint64_t>(crockford_decode(c));
        bits += 5;
        while (bits >= 8 && byte_i < prefix_out.size()) {
            bits -= 8;
            prefix_out[byte_i++] = static_cast<uint8_t>((buffer >> bits) & 0xFF);
        }
    }
    return byte_i >= 6; // 10 字符 → 6 字节整 + 余 2 bit
}

} // namespace falcon::net
