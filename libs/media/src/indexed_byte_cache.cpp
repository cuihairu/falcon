#include <falcon/media/indexed_byte_cache.hpp>

#include <falcon/media/chunk_verifier.hpp>

#include <array>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace falcon::media {

namespace {

std::string hex_encode(const std::string& input) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(input.size() * 2);
    for (unsigned char byte : input) {
        out.push_back(hex[byte >> 4]);
        out.push_back(hex[byte & 0x0f]);
    }
    return out;
}

} // namespace

IndexedByteCache::IndexedByteCache(std::string directory)
    : directory_(std::move(directory)) {}

std::string IndexedByteCache::encode_key(const CacheChunkKey& key) {
    return hex_encode(key.content_id) + "_" + std::to_string(key.version) + "_" +
           std::to_string(key.chunk_index);
}

std::string IndexedByteCache::checksum(const std::string& payload) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : payload) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    std::ostringstream oss;
    oss << std::hex << hash;
    return oss.str();
}

std::string IndexedByteCache::line_for(const char* op, const CacheChunkKey& key,
                                       const std::string& length,
                                       const std::string& sha256) {
    const std::string payload = std::string(op) + "|" + hex_encode(key.content_id) + "|" +
                                std::to_string(key.version) + "|" +
                                std::to_string(key.chunk_index) + "|" + length + "|" + sha256;
    return payload + "|" + checksum(payload) + "\n";
}

bool IndexedByteCache::parse_line(const std::string& line, std::string& op,
                                  CacheChunkKey& key, std::uint64_t& length,
                                  std::string& sha256) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (true) {
        const std::size_t pos = line.find('|', start);
        if (pos == std::string::npos) {
            fields.push_back(line.substr(start));
            break;
        }
        fields.push_back(line.substr(start, pos - start));
        start = pos + 1;
    }
    if (fields.size() != 7) return false;
    const std::string payload = fields[0] + "|" + fields[1] + "|" + fields[2] + "|" +
                                fields[3] + "|" + fields[4] + "|" + fields[5];
    if (checksum(payload) != fields[6]) return false;
    if (fields[0] != "V" && fields[0] != "P" && fields[0] != "U") return false;

    // Hex decode content_id (must be even length, hex digits only).
    if (fields[1].size() % 2 != 0) return false;
    std::string content_id;
    content_id.reserve(fields[1].size() / 2);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < fields[1].size(); i += 2) {
        const int hi = nibble(fields[1][i]);
        const int lo = nibble(fields[1][i + 1]);
        if (hi < 0 || lo < 0) return false;
        content_id.push_back(static_cast<char>((hi << 4) | lo));
    }
    if (content_id.empty()) return false;

    try {
        key.content_id = content_id;
        key.version = static_cast<ContentVersion>(std::stoull(fields[2]));
        key.chunk_index = static_cast<ChunkIndex>(std::stoul(fields[3]));
        length = std::stoull(fields[4]);
        sha256 = fields[5];
    } catch (...) {
        return false;
    }
    op = fields[0];
    return true;
}

std::string IndexedByteCache::staging_path(const CacheChunkKey& key) const {
    return (fs::path(directory_) / (encode_key(key) + ".part")).string();
}

std::string IndexedByteCache::final_path(const CacheChunkKey& key) const {
    return (fs::path(directory_) / (encode_key(key) + ".chunk")).string();
}

void IndexedByteCache::apply_line(const std::string& line) {
    std::string op;
    CacheChunkKey key;
    std::uint64_t length = 0;
    std::string sha256;
    if (!parse_line(line, op, key, length, sha256)) {
        ++rejected_records_;
        return;
    }
    const auto k = encode_key(key);
    if (op == "V") {
        auto& entry = entries_[k];
        entry.key = key;
        entry.length = length;
        entry.sha256 = sha256;
    } else if (op == "P") {
        auto it = entries_.find(k);
        if (it != entries_.end()) it->second.pinned = true;
        else ++rejected_records_;
    } else if (op == "U") {
        auto it = entries_.find(k);
        if (it != entries_.end()) it->second.pinned = false;
        else ++rejected_records_;
    }
}

bool IndexedByteCache::file_matches(const std::string& path, std::uint64_t length,
                                    const std::string& sha256) const {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec || size != static_cast<std::uintmax_t>(length)) return false;

    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::vector<unsigned char> data(static_cast<std::size_t>(length));
    if (!data.empty() && !in.read(reinterpret_cast<char*>(data.data()),
                                  static_cast<std::streamsize>(data.size()))) {
        return false;
    }
    return sha256_hex(data.data(), data.size()) == sha256;
}

bool IndexedByteCache::append_line(const std::string& line) {
    std::ofstream out(fs::path(directory_) / "cache-index.journal",
                      std::ios::binary | std::ios::app);
    if (!out) return false;
    out.write(line.data(), static_cast<std::streamsize>(line.size()));
    out.flush();
    return static_cast<bool>(out);
}

bool IndexedByteCache::recover() {
    std::error_code ec;
    fs::create_directories(directory_, ec);
    if (ec) return false;

    entries_.clear();
    rejected_records_ = 0;
    truncated_tail_bytes_ = 0;

    const auto journal = fs::path(directory_) / "cache-index.journal";
    std::string content;
    {
        std::ifstream in(journal, std::ios::binary);
        if (in) {
            std::ostringstream ss;
            ss << in.rdbuf();
            content = ss.str();
        }
    }
    if (!content.empty() && content.back() != '\n') {
        const std::size_t last_newline = content.rfind('\n');
        const std::size_t keep = last_newline == std::string::npos ? 0 : last_newline + 1;
        truncated_tail_bytes_ = content.size() - keep;
        std::ofstream trunc(journal, std::ios::binary | std::ios::trunc);
        if (!trunc) return false;
        trunc.write(content.data(), static_cast<std::streamsize>(keep));
        if (!trunc) return false;
        content.resize(keep);
    }

    std::size_t pos = 0;
    while (pos < content.size()) {
        const std::size_t end = content.find('\n', pos);
        const std::string line = content.substr(pos, end == std::string::npos
                                                         ? std::string::npos
                                                         : end - pos);
        apply_line(line);
        if (end == std::string::npos) break;
        pos = end + 1;
    }

    // Only fully written, digest-matching files remain in the verified view.
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (!file_matches(final_path(it->second.key), it->second.length,
                          it->second.sha256)) {
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
    return true;
}

bool IndexedByteCache::commit_verified_chunk(const CacheChunkKey& key,
                                             std::uint64_t length,
                                             const std::string& sha256) {
    const std::string staging = staging_path(key);
    const std::string final = final_path(key);
    std::error_code ec;

    if (fs::exists(staging, ec)) {
        if (!file_matches(staging, length, sha256)) {
            fs::remove(staging, ec);
            return false;
        }
        if (fs::exists(final, ec)) fs::remove(final, ec);
        fs::rename(staging, final, ec);
        if (ec) return false;
    } else if (!file_matches(final, length, sha256)) {
        fs::remove(final, ec);
        return false;
    }

    std::lock_guard<std::mutex> lock(mu_);
    const auto k = encode_key(key);
    const bool was_pinned = entries_.count(k) && entries_[k].pinned;
    if (!append_line(line_for("V", key, std::to_string(length), sha256))) return false;
    entries_[k] = Entry{key, length, sha256, was_pinned};
    return true;
}

bool IndexedByteCache::abort_write(const CacheChunkKey& key) {
    std::error_code ec;
    return fs::remove(staging_path(key), ec);
}

bool IndexedByteCache::has_verified_chunk(const CacheChunkKey& key,
                                          const std::string& expected_sha256) const {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = entries_.find(encode_key(key));
    if (it == entries_.end() || it->second.sha256 != expected_sha256) return false;
    return file_matches(final_path(key), it->second.length, it->second.sha256);
}

bool IndexedByteCache::store_verified_chunk(const CacheChunkRecord& record) {
    return commit_verified_chunk(record.key, record.length, record.sha256);
}

bool IndexedByteCache::pin_chunk(const CacheChunkKey& key) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto k = encode_key(key);
    if (!entries_.count(k)) return false;
    if (!append_line(line_for("P", key, "0", ""))) return false;
    entries_[k].pinned = true;
    return true;
}

bool IndexedByteCache::unpin_chunk(const CacheChunkKey& key) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto k = encode_key(key);
    if (!entries_.count(k)) return false;
    if (!append_line(line_for("U", key, "0", ""))) return false;
    entries_[k].pinned = false;
    return true;
}

bool IndexedByteCache::is_pinned(const CacheChunkKey& key) const {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = entries_.find(encode_key(key));
    return it != entries_.end() && it->second.pinned;
}

std::size_t IndexedByteCache::verified_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    return entries_.size();
}

} // namespace falcon::media
