/**
 * @file indexed_byte_cache.hpp
 * @brief MED-005 Cache 存储层：内存+磁盘索引，崩溃重启不暴露半写块
 *
 * 写入先落到 `.part` 暂存文件，只有摘要/长度校验通过后才原子发布到最终路径
 * 并追加带校验的日志行；恢复时按行重放并截断撕裂尾行，逐块复核磁盘文件
 * 长度与 SHA-256，任何不完整/损坏块都不会进入已验证视图。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>

#include <falcon/media/cache_store.hpp>

namespace falcon::media {

class IndexedByteCache final : public IByteCacheStore {
public:
    explicit IndexedByteCache(std::string directory);

    /// 重放磁盘日志并复核块文件；返回是否成功打开/创建日志。
    bool recover();

    std::string staging_path(const CacheChunkKey& key) const;
    std::string final_path(const CacheChunkKey& key) const;

    /// 将暂存块（或已在最终路径的完整块）校验后原子发布并写入日志。
    bool commit_verified_chunk(const CacheChunkKey& key,
                               std::uint64_t length,
                               const std::string& sha256);
    bool abort_write(const CacheChunkKey& key);

    bool has_verified_chunk(const CacheChunkKey& key,
                            const std::string& expected_sha256) const override;
    bool store_verified_chunk(const CacheChunkRecord& record) override;
    bool pin_chunk(const CacheChunkKey& key) override;
    bool unpin_chunk(const CacheChunkKey& key) override;

    bool is_pinned(const CacheChunkKey& key) const;
    std::size_t verified_count() const;
    std::size_t rejected_records() const { return rejected_records_; }
    std::size_t truncated_tail_bytes() const { return truncated_tail_bytes_; }

private:
    struct Entry {
        CacheChunkKey key;
        std::uint64_t length = 0;
        std::string sha256;
        bool pinned = false;
    };
    static std::string encode_key(const CacheChunkKey& key);
    static std::string checksum(const std::string& payload);
    static std::string line_for(const char* op, const CacheChunkKey& key,
                                const std::string& length, const std::string& sha256);
    static bool parse_line(const std::string& line, std::string& op,
                           CacheChunkKey& key, std::uint64_t& length,
                           std::string& sha256);
    void apply_line(const std::string& line);
    bool file_matches(const std::string& path, std::uint64_t length,
                      const std::string& sha256) const;
    bool append_line(const std::string& line);

    mutable std::mutex mu_;
    std::string directory_;
    std::map<std::string, Entry> entries_;
    std::size_t rejected_records_ = 0;
    std::size_t truncated_tail_bytes_ = 0;
};

} // namespace falcon::media
