/**
 * @file metalink_handler.cpp
 * @brief Metalink 协议处理器实现
 * @author Falcon Team
 * @date 2026-09-18
 */

#include "metalink_handler.hpp"

#include "metalink_xml_error.hpp"

#include <metalink/metalink.h>
#include <expat.h>

#include <falcon/exceptions.hpp>
#include <falcon/logger.hpp>
#include <falcon/protocol_registry.hpp>
#include <falcon/protocols/fs_rename.hpp>
#include <falcon/output_committer.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <set>
#include <sstream>
#include <thread>
#include <utility>
#include <atomic>

#if defined(FALCON_USE_OPENSSL) || defined(FALCON_HAS_OPENSSL)
#define FALCON_METALINK_HAS_HASH 1
#endif

namespace fs = std::filesystem;

namespace falcon::protocols::metalink {

namespace {

/// Child session event bridge: swallows all child terminal/commit events and always returns true (lets child finish
/// cleanup on its own), forwarding progress/file info to listener or parent session events only as needed.
class ChildSessionBridge final : public TransferEventSink {
public:
    ChildSessionBridge(IEventListener* listener, TaskId listener_task_id,
                       TransferEventEmitter* parent_events,
                       std::uint64_t progress_total_hint = 0)
        : listener_(listener), listener_task_id_(listener_task_id),
          parent_events_(parent_events),
          progress_total_hint_(progress_total_hint) {}

    bool publish(const TransferEvent& event) override {
        switch (event.kind) {
            case TransferEventKind::Completed:
                completed_ = true;
                break;
            case TransferEventKind::Failed:
                error_ = event.value;
                break;
            case TransferEventKind::Progress: {
                const std::uint64_t total =
                    progress_total_hint_ > 0 ? progress_total_hint_ : event.total;
                if (listener_) {
                    ProgressInfo info;
                    info.task_id = listener_task_id_;
                    info.downloaded_bytes = event.downloaded;
                    info.total_bytes = total;
                    info.speed = event.speed;
                    info.progress = total > 0
                        ? static_cast<float>(event.downloaded) / total
                        : 0.0f;
                    listener_->on_progress(info);
                }
                if (parent_events_) {
                    parent_events_->emit(TransferEventKind::Progress,
                                         event.downloaded, total, event.speed);
                }
                break;
            }
            case TransferEventKind::FileInfo:
                if (listener_ && event.file_info) {
                    listener_->on_file_info(listener_task_id_, *event.file_info);
                }
                break;
            default:
                // OutputReady/Verification/Telemetry/Preparing/Paused/Cancelled
                // child-session-local semantics, never propagate to parent task
                break;
        }
        return true;
    }

    bool completed() const noexcept { return completed_; }
    const std::string& error() const noexcept { return error_; }

private:
    IEventListener* listener_ = nullptr;
    TaskId listener_task_id_ = 0;
    TransferEventEmitter* parent_events_ = nullptr;
    std::uint64_t progress_total_hint_ = 0;
    bool completed_ = false;
    std::string error_;
};

const char* hash_algo_label(HashAlgorithm algorithm) {
    switch (algorithm) {
        case HashAlgorithm::MD5: return "md5";
        case HashAlgorithm::SHA1: return "sha-1";
        case HashAlgorithm::SHA256: return "sha-256";
        case HashAlgorithm::SHA512: return "sha-512";
    }
    return "sha-256";
}

void clear_stage_files(const std::string& path) {
    std::error_code ec;
    fs::remove(path, ec);
    fs::remove(path + ".falcon.tmp", ec);
    fs::remove(path + ".falcon.commit", ec);
}

class MetalinkTransferSession final : public TransferSession {
public:
    MetalinkTransferSession(MetalinkHandler& handler,
                            TransferSessionParameters parameters)
        : handler_(handler), parameters_(std::move(parameters)) {}

    [[nodiscard]] const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    [[nodiscard]] Capabilities capabilities() const noexcept override {
        return {false, false, false};
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        handler_.run_transfer_session(parameters_, events, writes, cancelled);
    }

private:
    MetalinkHandler& handler_;
    TransferSessionParameters parameters_;
};

//------------------------------------------------------------------------------
// 小工具
//------------------------------------------------------------------------------

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string trim(const std::string& s) {
    auto begin = s.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return "";
    const auto end = s.find_last_not_of(" \t\r\n");
    return s.substr(begin, end - begin + 1);
}

bool ends_with_ci(const std::string& s, const char* suffix) {
    const std::size_t len = std::strlen(suffix);
    if (s.size() < len) return false;
    return std::equal(s.end() - static_cast<std::ptrdiff_t>(len), s.end(),
                      suffix, [](char a, char b) {
                          return std::tolower(static_cast<unsigned char>(a)) ==
                                 std::tolower(static_cast<unsigned char>(b));
                      });
}

/// 剥掉 query/fragment,返回纯路径部分
std::string strip_query(const std::string& url) {
    return url.substr(0, url.find_first_of("?#"));
}

/// 提取小写 scheme;无 "://" 返回空串
std::string scheme_of(const std::string& url) {
    const auto pos = url.find("://");
    if (pos == std::string::npos) return "";
    return to_lower(url.substr(0, pos));
}

bool is_http_ftp_scheme(const std::string& scheme) {
    return scheme == "http" || scheme == "https" || scheme == "ftp" ||
           scheme == "ftps";
}

/// file:// 或裸本地路径统一转成可打开的路径
bool local_path_from_url(const std::string& url, std::string& out) {
    const std::string scheme = scheme_of(url);
    if (scheme == "file") {
        // file:///path/x.meta4 → /path/x.meta4(file://localhost/ 少见,宽容处理)
        std::string path = url.substr(7);
        if (path.rfind("localhost/", 0) == 0) path = path.substr(10);
        out = path;
        return true;
    }
    if (scheme.empty()) {
        out = url;
        return true;
    }
    return false;
}

/// 拒绝路径穿越与路径分隔符(name 是文件名,不是路径)
bool is_safe_filename(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    if (name.find('/') != std::string::npos) return false;
    if (name.find('\\') != std::string::npos) return false;
    if (name.find('\0') != std::string::npos) return false;
    return true;
}

/// 镜像排序键:meta4 priority 升序优先,metalink3 preference 降序换算
int mirror_rank(const MetalinkUrl& u) {
    if (u.priority != kNoPriority) return u.priority;
    if (u.preference >= 0) return 1000000 - u.preference;
    return kNoPriority;
}

void sort_urls(std::vector<MetalinkUrl>& urls) {
    std::stable_sort(urls.begin(), urls.end(),
                     [](const MetalinkUrl& a, const MetalinkUrl& b) {
                         return mirror_rank(a) < mirror_rank(b);
                     });
}

std::string join_errors(const std::vector<std::string>& errors) {
    std::ostringstream oss;
    for (std::size_t i = 0; i < errors.size(); ++i) {
        if (i) oss << "; ";
        oss << errors[i];
    }
    return oss.str();
}

} // namespace

//==============================================================================
// MetalinkFileParser
//==============================================================================

bool MetalinkFileParser::hash_type_to_algorithm(const std::string& type,
                                                HashAlgorithm& out) {
    const std::string t = to_lower(trim(type));
    if (t == "md5") { out = HashAlgorithm::MD5; return true; }
    if (t == "sha-1" || t == "sha1") { out = HashAlgorithm::SHA1; return true; }
    if (t == "sha-256" || t == "sha256") { out = HashAlgorithm::SHA256; return true; }
    if (t == "sha-512" || t == "sha512") { out = HashAlgorithm::SHA512; return true; }
    return false;
}

namespace {

/// XML 文档格式预检:仅验证 well-formedness,错误带行列号。
/// 语义解析交给 libmetalink,但它对格式错误只回笼统的
/// METALINK_ERR_PARSER_ERROR(无位置);预检先行保住诊断契约。
void validate_xml_well_formed(const std::string& xml_text) {
    XML_Parser parser = XML_ParserCreate(nullptr);
    if (!parser) throw std::runtime_error("metalink 解析内存分配失败");
    // 手写守卫:成功路径与异常路径都要释放 parser
    struct ParserGuard {
        XML_Parser p;
        ~ParserGuard() { XML_ParserFree(p); }
    } guard{parser};

    if (XML_Parse(parser, xml_text.data(),
                  static_cast<int>(xml_text.size()), 1) == XML_STATUS_ERROR) {
        throw XmlParseError(
            XML_ErrorString(XML_GetErrorCode(parser)),
            static_cast<std::size_t>(XML_GetCurrentLineNumber(parser)),
            static_cast<std::size_t>(XML_GetCurrentColumnNumber(parser)));
    }
}

/// libmetalink 错误码 → 中文错误消息(runtime_error)
[[noreturn]] void throw_metalink_error(int error_code) {
    switch (error_code) {
    case METALINK_ERR_BAD_ALLOC:
        throw std::runtime_error("metalink 解析内存分配失败");
    case METALINK_ERR_MISSING_REQUIRED_ATTR:
        throw std::runtime_error("file 元素缺少 name 属性");
    case METALINK_ERR_PARSER_ERROR:
        // 格式错误已被预检拦截,理论上到不了;仍映射为解析异常
        throw XmlParseError("metalink XML 解析失败", 0, 0);
    default:
        throw std::runtime_error(std::string("metalink 解析失败: ") +
                                 metalink_strerror(error_code));
    }
}

/// RAII 持有 libmetalink 解析结果
struct MetalinkResultGuard {
    metalink_t* doc = nullptr;
    ~MetalinkResultGuard() {
        if (doc) metalink_delete(doc);
    }
};

} // namespace

std::vector<MetalinkFile> MetalinkFileParser::parse(
    const std::string& xml_text) {
    // ① 格式层:well-formed 预检(行列号诊断契约)
    validate_xml_well_formed(xml_text);

    // ② 语义层:libmetalink(RFC 5854 与 Metalink3 双版本,aria2 同款)
    MetalinkResultGuard result;
    const int rc = metalink_parse_memory(
        xml_text.data(), xml_text.size(), &result.doc);
    if (rc != 0) throw_metalink_error(rc);

    const bool known_version = result.doc->version == METALINK_VERSION_3 ||
                               result.doc->version == METALINK_VERSION_4;

    // ③ 字段映射:库结构 → MetalinkFile DTO
    std::vector<MetalinkFile> files;
    for (metalink_file_t** fp = result.doc->files; fp && *fp; ++fp) {
        metalink_file_t* f = *fp;
        MetalinkFile mf;
        mf.name = f->name ? f->name : "";
        // 库已把不安全文件名(穿越/控制字符/盘符)的 file 整个跳过;
        // 二次检查兜住库放行但我们契约更严的形态(嵌入 '/' 与反斜杠)
        if (!is_safe_filename(mf.name)) {
            throw std::runtime_error("file name 含路径穿越或分隔符: " +
                                     mf.name);
        }
        // 库对 size 已做垃圾值/负数/溢出回落 0
        mf.size = f->size > 0 ? static_cast<std::uint64_t>(f->size) : 0;

        for (metalink_checksum_t** cp = f->checksums; cp && *cp; ++cp) {
            HashAlgorithm algo;
            const char* type = (*cp)->type;
            if (!type || !hash_type_to_algorithm(type, algo)) continue;
            std::string hex = trim((*cp)->hash ? (*cp)->hash : "");
            if (hex.empty()) continue;
            mf.hashes.emplace_back(std::move(hex), algo);
        }

        for (metalink_resource_t** rp = f->resources; rp && *rp; ++rp) {
            metalink_resource_t* r = *rp;
            MetalinkUrl mu;
            mu.url = trim(r->url ? r->url : "");
            if (mu.url.empty()) continue;
            if (r->location) mu.location = r->location;
            if (r->type) mu.type = r->type;
            // v4 缺省 priority 的库内哨兵 999999 → kNoPriority;
            // v3 由库换算 priority = 1000000 - preference(值域
            // 999901..1000000,不会撞哨兵)
            mu.priority = (r->priority == 999999)
                              ? kNoPriority
                              : static_cast<int>(r->priority);
            mu.preference = r->preference;

            // 只保留委托模式下可下载的镜像:http/ftp;type 显式标注为
            // 其他协议(bittorrent 等)的条目跳过。注意 v4 文档的
            // type 属性 libmetalink 不解析,过滤按 scheme 兜底
            const std::string scheme = scheme_of(mu.url);
            if (!is_http_ftp_scheme(scheme)) continue;
            if (!mu.type.empty() && !is_http_ftp_scheme(to_lower(mu.type))) {
                continue;
            }
            mf.urls.push_back(std::move(mu));
        }

        sort_urls(mf.urls);
        // Repeated URLs can appear with multiple locations or accidental
        // duplicate entries. Keep the best-ranked occurrence so one resource
        // plan cannot launch the same mirror task more than once.
        std::set<std::string> seen_urls;
        mf.urls.erase(std::remove_if(mf.urls.begin(), mf.urls.end(),
            [&seen_urls](const MetalinkUrl& url) {
                return !seen_urls.insert(url.url).second;
            }), mf.urls.end());

        if (mf.urls.empty()) {
            throw std::runtime_error("metalink 无可用 HTTP/FTP 镜像: " +
                                     mf.name);
        }
        files.push_back(std::move(mf));
    }

    if (files.empty()) {
        if (!known_version) {
            // 库对无命名空间/未知命名空间的文档整体静默跳过
            throw std::runtime_error(
                "不是有效的 metalink 文档(根元素缺失或不是 metalink)");
        }
        throw std::runtime_error("metalink 文档不含 file 元素");
    }
    return files;
}

//==============================================================================
// MetalinkHandler
//==============================================================================

MetalinkHandler::MetalinkHandler() = default;
MetalinkHandler::~MetalinkHandler() = default;

std::vector<std::string> MetalinkHandler::supported_schemes() const {
    return {"meta4", "metalink"};
}

bool MetalinkHandler::can_handle(const std::string& url) const {
    const std::string path = strip_query(url);
    return ends_with_ci(path, ".meta4") || ends_with_ci(path, ".metalink");
}

// metalink document fetch (local file read / remote via native HTTP child session)
//------------------------------------------------------------------------------

namespace {

/// 读整个文件为字符串;失败抛 runtime_error
std::string read_file_content(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("无法打开 metalink 文件: " + path);
    std::ostringstream oss;
    oss << file.rdbuf();
    if (oss.fail()) {
        throw std::runtime_error("读取 metalink 文件失败: " + path);
    }
    return oss.str();
}

struct ManifestTempGuard {
    fs::path path;
    ~ManifestTempGuard() { clear_stage_files(path.string()); }
};

} // namespace

std::string MetalinkHandler::fetch_metalink_document_session(
    const std::string& url,
    const TransferSessionParameters& base_parameters,
    TransferWriteBarrier& writes,
    const std::function<bool()>& cancelled,
    IEventListener* listener,
    TaskId listener_task_id) {
    std::string local_path;
    if (local_path_from_url(url, local_path)) {
        if (cancelled()) return {};
        return read_file_content(local_path);
    }

    const std::string scheme = scheme_of(url);
    if (scheme != "http" && scheme != "https") {
        throw std::runtime_error("不支持的 metalink 获取方式: " + url);
    }
    IProtocolHandler* http =
        registry_ ? registry_->get_handler("http") : nullptr;
    auto* provider = http
        ? dynamic_cast<ITransferSessionProvider*>(http)
        : nullptr;
    if (!http || !provider) {
        throw std::runtime_error(
            "HTTP handler 未注册或缺少 TransferSession,无法抓取远程 metalink");
    }

    static std::atomic<std::uint64_t> fetch_counter{0};
    const std::size_t url_hash =
        static_cast<std::size_t>(std::hash<std::string>{}(url));
    const fs::path tmp = fs::temp_directory_path() /
        (".falcon-meta4-" + std::to_string(base_parameters.task.task_id) +
         "-" + std::to_string(url_hash) + "-" +
         std::to_string(fetch_counter.fetch_add(1)) + ".tmp");
    ManifestTempGuard guard{tmp};
    clear_stage_files(tmp.string());

    TransferSessionParameters child_params = base_parameters;
    child_params.url = url;
    child_params.output_path = tmp.string();
    child_params.options.output_directory = tmp.parent_path().string();
    child_params.options.output_filename = tmp.filename().string();
    child_params.options.resume_enabled = false;
    child_params.options.pull_multi_source = false;
    child_params.options.max_connections = 1;
    child_params.max_connections = 1;
    child_params.file_info = FileInfo{};
    child_params.file_info.url = url;

    auto session = provider->create_session(child_params);
    if (!session) {
        throw UnsupportedProtocolException(
            "HTTP handler 拒绝为远程 metalink 创建原生会话");
    }

    ChildSessionBridge bridge(listener, listener_task_id, nullptr, 0);
    TransferEventEmitter child_events(child_params.task,
                                      child_params.generation, bridge);
    session->run(child_events, writes, cancelled);
    if (cancelled()) return {};
    if (!bridge.completed()) {
        throw DownloadFailedException("抓取远程 metalink 失败: " +
            (bridge.error().empty() ? std::string("子会话未完成")
                                    : bridge.error()));
    }
    return read_file_content(tmp.string());
}

//------------------------------------------------------------------------------

FileInfo MetalinkHandler::get_file_info(const std::string& url,
                                        const DownloadOptions& options) {
    TransferSessionParameters base;
    base.url = url;
    base.options = options;
    base.task = TaskKey{"metalink-info", 0};
    TransferWriteBarrier writes;
    const std::string xml = fetch_metalink_document_session(
        url, base, writes, [] { return false; });
    const auto files = MetalinkFileParser::parse(xml);

    FileInfo info;
    info.url = url;
    info.filename = files.front().name;
    info.total_size = files.front().size;
    info.supports_resume = true;
    return info;
}

//------------------------------------------------------------------------------
// 委托数据面
//------------------------------------------------------------------------------

namespace {

/// HashAlgorithm → canonical 算法名（todo UI-DL-005 校验结果快照用）
/// 把 part 文件按 mf.hashes 逐一校验;通过返回 true,失败写 errors 并删
/// 文件。每次尝试的结果（算法/期望/实际/结论）都发布到任务快照
/// （todo UI-DL-005），多哈希逐个失败时任务最终携带最后一次尝试。
bool verify_or_discard(DownloadTask::Ptr task, const MetalinkFile& mf,
                       const std::string& part_path,
                       std::vector<std::string>& errors) {
    const auto expected_size = mf.size > 0
        ? std::optional<std::uint64_t>(mf.size)
        : std::nullopt;
    if (mf.hashes.empty()) {
        const auto integrity = verify_download_integrity(
            task, part_path, expected_size, "");
        if (!integrity.complete) {
            errors.push_back(integrity.error);
            std::error_code ec;
            fs::remove(part_path, ec);
            return false;
        }
        FALCON_LOG_WARN_STREAM(
            "[metalink] " << mf.name << " 无整文件哈希,跳过校验");
        return true;
    }

#ifdef FALCON_METALINK_HAS_HASH
    for (const auto& [expected, algo] : mf.hashes) {
        const auto result = verify_download_integrity(
            task, part_path, expected_size, expected, algo);
        if (result.complete && result.verified) return true;
    }
    errors.push_back("哈希校验失败(期望 " + mf.hashes.front().first + ")");
    std::error_code ec;
    fs::remove(part_path, ec);
    return false;
#else
    // 无 OpenSSL 构建:哈希能力缺失,降级为跳过校验(可用性优先);
    // 无计算结果可发布,任务校验快照保持缺失(UI 显示空值)
    const auto integrity = verify_download_integrity(
        task, part_path, expected_size, "");
    if (!integrity.complete) {
        errors.push_back(integrity.error);
        std::error_code ec;
        fs::remove(part_path, ec);
        return false;
    }
    FALCON_LOG_WARN_STREAM(
        "[metalink] OpenSSL 不可用,跳过哈希校验: " << mf.name);
    return true;
#endif
}

} // namespace

void MetalinkHandler::download(DownloadTask::Ptr task,
                               IEventListener* listener) {
    // legacy IProtocolHandler::download virtual compatibility entry (production TaskManager only uses
    // create_session; this function also builds no shadow tasks internally and runs only through native child sessions).
    const std::function<bool()> cancelled = [task] {
        const auto s = task->status();
        return s == TaskStatus::Cancelled || s == TaskStatus::Paused;
    };

    TransferSessionParameters base;
    base.url = task->url();
    base.options = task->options();
    base.task = TaskKey{"", task->id()};
    base.output_path = task->output_path();

    std::string part_path;
    try {
        TransferWriteBarrier fetch_writes;
        const std::string xml = fetch_metalink_document_session(
            task->url(), base, fetch_writes, cancelled,
            listener, task->id());
        if (cancelled()) return;
        const auto files = MetalinkFileParser::parse(xml);
        if (files.size() > 1) {
            FALCON_LOG_WARN_STREAM("[metalink] 文档含 " << files.size()
                                  << " 个 file,仅取第一个");
        }
        const MetalinkFile& mf = files.front();

        const std::string final_name =
            task->options().output_filename.empty()
                ? mf.name
                : task->options().output_filename;
        const fs::path dir =
            task->options().output_directory.empty()
                ? fs::current_path()
                : fs::path(task->options().output_directory);
        std::error_code ec;
        fs::create_directories(dir, ec);
        const fs::path final_path = dir / final_name;
        part_path = final_path.string() + ".metalink-part";
        task->set_output_path(final_path.string());

        std::vector<std::string> errors;
        bool published = false;
        for (const auto& mirror : mf.urls) {
            if (cancelled()) return;
            IProtocolHandler* target =
                registry_ ? registry_->get_handler_for_url(mirror.url)
                          : nullptr;
            if (!target ||
                target == static_cast<IProtocolHandler*>(this)) {
                errors.push_back(mirror.url + ": 无可用协议处理器");
                continue;
            }

            try {
                if (!run_mirror_session(target, base, mirror.url, part_path,
                                        listener,
                                        task->id(), fetch_writes, cancelled)) {
                    if (cancelled()) return;
                }
            } catch (const std::exception& e) {
                errors.push_back(mirror.url + ": " + e.what());
                FALCON_LOG_WARN_STREAM(
                    "[metalink] 镜像失败,尝试下一个: " << e.what());
                clear_stage_files(part_path);
                continue;
            }
            if (cancelled()) return;

            if (verify_or_discard(task, mf, part_path, errors)) {
                std::string commit_error;
                bool committed = false;
                committed = OutputCommitter::commit(
                    part_path, final_path.string(), &commit_error);
                if (!committed) {
                    throw FileIOException("[metalink] 发布失败: " +
                                          final_path.string() + " (" +
                                          commit_error + ")");
                }
                task->set_status(TaskStatus::Completed);
                (void)OutputCommitter::complete(final_path.string());
                published = true;
                break;
            }
            clear_stage_files(part_path);
        }

        if (!published) {
            throw DownloadFailedException(
                errors.empty()
                    ? std::string("所有镜像均失败")
                    : "所有镜像均失败: " + join_errors(errors));
        }
    } catch (const std::exception&) {
        if (!part_path.empty()) clear_stage_files(part_path);
        if (cancelled()) return;
        throw;
    }
}

bool MetalinkHandler::run_mirror_session(
    IProtocolHandler* target,
    const TransferSessionParameters& parent_parameters,
    const std::string& mirror_url, const std::string& part_path,
    IEventListener* listener, TaskId listener_task_id,
    TransferWriteBarrier& writes,
    const std::function<bool()>& cancelled) {
    if (cancelled()) return false;
    auto* provider =
        target ? dynamic_cast<ITransferSessionProvider*>(target) : nullptr;
    if (!provider) {
        throw UnsupportedProtocolException(
            "Metalink mirror target has no TransferSession provider");
    }

    clear_stage_files(part_path);
    TransferSessionParameters child_params = parent_parameters;
    child_params.url = mirror_url;
    child_params.output_path = part_path;
    child_params.options.output_directory = fs::path(part_path).parent_path().string();
    child_params.options.output_filename = fs::path(part_path).filename().string();
    child_params.options.expected_sha256.clear();
    child_params.options.pull_multi_source = false;
    child_params.file_info = FileInfo{};
    child_params.file_info.url = mirror_url;

    auto session = provider->create_session(child_params);
    if (!session) {
        throw UnsupportedProtocolException(
            "Metalink mirror target declined TransferSession execution");
    }

    ChildSessionBridge bridge(listener, listener_task_id, nullptr, 0);
    TransferEventEmitter child_events(child_params.task,
                                      child_params.generation, bridge);
    session->run(child_events, writes, cancelled);
    if (bridge.completed()) return true;
    if (cancelled()) return false;
    throw DownloadFailedException(
        bridge.error().empty() ? "镜像下载未完成" : bridge.error());
}

void MetalinkHandler::pause(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Paused);
}

void MetalinkHandler::resume(DownloadTask::Ptr task, IEventListener* listener) {
    download(std::move(task), listener);
}

void MetalinkHandler::cancel(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Cancelled);
}

std::unique_ptr<TransferSession> MetalinkHandler::create_session(
    const TransferSessionParameters& parameters) {
    return std::make_unique<MetalinkTransferSession>(*this, parameters);
}

void MetalinkHandler::run_transfer_session(
    const TransferSessionParameters& parameters,
    TransferEventEmitter& events, TransferWriteBarrier& writes,
    const std::function<bool()>& cancelled) {
    if (cancelled()) return;

    // remote manifest fetched by native HTTP child session; child terminal goes only to local bridge, never touches parent events.
    std::string xml;
    try {
        xml = fetch_metalink_document_session(parameters.url, parameters,
                                              writes, cancelled);
    } catch (...) {
        if (cancelled()) return;
        throw;
    }
    if (cancelled()) return;

    const auto files = MetalinkFileParser::parse(xml);
    if (files.empty()) {
        throw DownloadFailedException("metalink 文档不含 file 元素");
    }
    if (files.size() > 1) {
        FALCON_LOG_WARN_STREAM("[metalink] 文档含 " << files.size()
                              << " 个 file,仅取第一个");
    }
    const MetalinkFile& mf = files.front();

    const std::string final_path =
        parameters.output_path.empty()
            ? (fs::path(parameters.options.output_directory.empty()
                    ? fs::current_path().string()
                    : parameters.options.output_directory) /
               (parameters.options.output_filename.empty()
                    ? mf.name
                    : parameters.options.output_filename)).string()
            : parameters.output_path;
    const std::string part_path = final_path + ".metalink-part";
    std::error_code ec;
    const auto parent_dir = fs::path(final_path).parent_path();
    if (!parent_dir.empty()) fs::create_directories(parent_dir, ec);

    try {
        std::vector<std::string> errors;
        bool published = false;
        for (const auto& mirror : mf.urls) {
            if (cancelled() || writes.closed()) return;

            IProtocolHandler* target =
                registry_ ? registry_->get_handler_for_url(mirror.url)
                          : nullptr;
            if (!target ||
                target == static_cast<IProtocolHandler*>(this)) {
                errors.push_back(mirror.url + ": 无可用协议处理器");
                continue;
            }

            bool mirror_done = false;
            try {
                clear_stage_files(part_path);
                auto* provider = dynamic_cast<ITransferSessionProvider*>(target);
                if (!provider) {
                    throw UnsupportedProtocolException(
                        "Metalink mirror target has no TransferSession provider");
                }

                TransferSessionParameters child_params = parameters;
                child_params.url = mirror.url;
                child_params.output_path = part_path;
                child_params.options.output_directory = parent_dir.string();
                child_params.options.output_filename =
                    fs::path(part_path).filename().string();
                child_params.options.expected_sha256.clear();
                child_params.options.pull_multi_source = false;
                child_params.file_info = FileInfo{};
                child_params.file_info.url = mirror.url;

                auto child = provider->create_session(child_params);
                if (!child) {
                    throw UnsupportedProtocolException(
                        "Metalink mirror target declined TransferSession execution");
                }

                // clamp progress monotonically above completed prefix to avoid event-gate rejection on source switch reset
                struct ProgressForwarder final : TransferEventSink {
                    TransferEventEmitter& out;
                    std::uint64_t hint;
                    std::uint64_t last_dl = 0;
                    bool has_last = false;
                    bool done = false;
                    std::string err;
                    ProgressForwarder(TransferEventEmitter& o, std::uint64_t h)
                        : out(o), hint(h) {}
                    bool publish(const TransferEvent& ev) override {
                        switch (ev.kind) {
                            case TransferEventKind::Completed: done = true; break;
                            case TransferEventKind::Failed: err = ev.value; break;
                            case TransferEventKind::Progress: {
                                if (!has_last || ev.downloaded >= last_dl) {
                                    last_dl = ev.downloaded;
                                    has_last = true;
                                    out.emit(TransferEventKind::Progress,
                                             ev.downloaded, hint > 0 ? hint : ev.total,
                                             ev.speed);
                                }
                                break;
                            }
                            default: break;
                        }
                        return true;
                    }
                } fwd(events, mf.size);
                (void)mirror_done;

                TransferEventEmitter child_events(child_params.task,
                                                  child_params.generation, fwd);
                child->run(child_events, writes, cancelled);
                if (cancelled() || writes.closed()) return;
                if (fwd.done) {
                    mirror_done = true;
                } else {
                    errors.push_back(mirror.url + ": " +
                                     (fwd.err.empty() ? "镜像下载未完成" : fwd.err));
                    clear_stage_files(part_path);
                    continue;
                }
            } catch (const std::exception& e) {
                if (cancelled() || writes.closed()) return;
                errors.push_back(mirror.url + ": " + e.what());
                clear_stage_files(part_path);
                continue;
            }
            if (!mirror_done || cancelled() || writes.closed()) {
                if (cancelled() || writes.closed()) return;
                clear_stage_files(part_path);
                continue;
            }

            // mirror content verification (native session path: published via Verification value events, never touches DownloadTask)
            const auto expected_size = mf.size > 0
                ? std::optional<std::uint64_t>(mf.size)
                : std::nullopt;
            bool verified_ok = false;
            if (mf.hashes.empty()) {
                const auto integrity = verify_download_integrity(
                    nullptr, part_path, expected_size, "");
                verified_ok = integrity.complete;
                if (!verified_ok) errors.push_back(integrity.error);
            } else {
#ifdef FALCON_METALINK_HAS_HASH
                for (const auto& [expected, algo] : mf.hashes) {
                    const auto integrity = verify_download_integrity(
                        nullptr, part_path, expected_size, expected, algo);
                    VerificationInfo vi;
                    vi.algorithm = hash_algo_label(algo);
                    vi.expected_hash = expected;
                    vi.calculated_hash = integrity.calculated_digest;
                    vi.status = integrity.verified
                        ? VerificationStatus::Passed
                        : VerificationStatus::Failed;
                    events.emit(TransferEventKind::Verification,
                                integrity.actual_size,
                                mf.size > 0 ? mf.size : integrity.actual_size,
                                0, {}, std::nullopt, std::nullopt, std::nullopt, vi);
                    if (integrity.verified) {
                        verified_ok = true;
                        break;
                    }
                    errors.push_back("哈希校验失败(期望 " + expected + ")");
                }
#else
                const auto integrity = verify_download_integrity(
                    nullptr, part_path, expected_size, "");
                verified_ok = integrity.complete;
                if (!verified_ok) errors.push_back(integrity.error);
#endif
            }
            if (!verified_ok) {
                clear_stage_files(part_path);
                continue;
            }

            // publish only after verification passes, and only once in entire lifetime
            std::string commit_error;
            bool committed = false;
            if (!writes.write([&] {
                    committed = OutputCommitter::commit(
                        part_path, final_path, &commit_error);
                })) {
                clear_stage_files(part_path);
                return;
            }
            if (!committed) {
                throw FileIOException("[metalink] 发布失败: " + final_path +
                                      " (" + commit_error + ")");
            }
            const auto final_bytes = fs::is_regular_file(final_path, ec)
                ? fs::file_size(final_path, ec) : 0;
            events.emit(TransferEventKind::OutputReady, final_bytes,
                        mf.size > 0 ? mf.size : final_bytes, 0, final_path);
            if (events.emit(TransferEventKind::Completed, final_bytes,
                            mf.size > 0 ? mf.size : final_bytes, 0)) {
                (void)OutputCommitter::complete(final_path);
            }
            published = true;
            break;
        }

        if (!published) {
            throw DownloadFailedException(
                errors.empty()
                    ? std::string("所有镜像均失败")
                    : "所有镜像均失败: " + join_errors(errors));
        }
    } catch (...) {
        clear_stage_files(part_path);
        if (cancelled() || writes.closed()) return;
        throw;
    }
}

std::unique_ptr<IProtocolHandler> create_metalink_handler() {
    return std::make_unique<MetalinkHandler>();
}

} // namespace falcon::protocols::metalink
