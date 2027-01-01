// Falcon Segment Downloader - Implementation
// Copyright (c) 2025 Falcon Project

#include <falcon/protocols/segment_downloader.hpp>
#include <falcon/resume_interval_contract.hpp>

#include <falcon/exceptions.hpp>
#include <falcon/protocols/fs_rename.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <system_error>

namespace falcon {

namespace {
// 段文件真实长度的唯一可信读法：打开句柄取尾偏移。std::filesystem::
// file_size 在 Windows 走目录元数据，刚关闭的段文件被杀毒/索引占用
// 时该值可滞后真实长度数个写块——按它算 Range 续传起点、按真实尾
// append 会把尾巴复制一遍（段超长被尺寸闸门拒绝，windows-cl
// RepeatedPauseResumeCyclesComplete 红面 seg2 +16384 即此形态）。
// start() 恢复检测与失败重试的 best-effort 块本来就是这种读法，三处
// 探测口径统一后 Range 起点 == append 落点在所有平台成立。目录占用
// 的段路径 ifstream 开目录同样成功、tellg 是目录 st_size——先
// is_regular_file 守卫（同 start() 恢复检测的既有教训）
Bytes segment_size_via_open_handle(const std::string& path) {
    std::error_code reg_ec;
    if (!std::filesystem::is_regular_file(path, reg_ec)) return 0;
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) return 0;
    const auto sz = file.tellg();
    if (sz <= 0) return 0;
    return static_cast<Bytes>(sz);
}

/// 段文件删除。Windows 扫描器对刚关闭段文件的瞬时句柄占用是
/// transient（sharing violation，fs_rename 重试 helper 同源教训），
/// 值得短重试而不是立刻放弃；静默失败会让「整段重来」退化成往
/// 残存超长文件里追加的谎言（尺寸闸门逐轮拒绝、梯子空转耗尽）
bool remove_segment_file_with_retry(const std::string& path) {
    std::error_code rm_ec;
    for (int tries = 0; tries < 3; ++tries) {
        if (tries > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        rm_ec.clear();
        std::filesystem::remove(path, rm_ec);
        if (!rm_ec) return true;
    }
    return false;
}
}  // namespace

SegmentDownloader::SegmentDownloader(DownloadTask::Ptr task,
                                     const std::string& url,
                                     const std::string& output_path,
                                     const SegmentConfig& config,
                                     const std::string& merge_output_path)
    : task_(std::move(task)),
      file_size_(task_ ? task_->file_info().total_size : 0),
      resume_enabled_(task_ ? task_->options().resume_enabled : false),
      create_directory_(task_ ? task_->options().create_directory : false),
      url_(url),
      output_path_(output_path),
      merge_output_path_(merge_output_path),
      config_(config) {
    stats_.start_time = std::chrono::steady_clock::now();
    stats_.last_update = stats_.start_time;
}

SegmentDownloader::SegmentDownloader(Bytes file_size, bool resume_enabled,
                                     bool create_directory,
                                     const std::string& url,
                                     const std::string& output_path,
                                     const SegmentConfig& config,
                                     ProgressCallback progress,
                                     const std::string& merge_output_path)
    : file_size_(file_size), resume_enabled_(resume_enabled),
      create_directory_(create_directory), progress_callback_(std::move(progress)),
      url_(url), output_path_(output_path),
      merge_output_path_(merge_output_path), config_(config) {
    stats_.start_time = std::chrono::steady_clock::now();
    stats_.last_update = stats_.start_time;
}

SegmentDownloader::~SegmentDownloader() {
    cancel();
    // 暂停路径（cancel_preserve_segments）保留段断点文件供 resume
    // 续传，析构跳过清理；终局清理由任务取消/删除路径负责。B11 根
    // 因：此前析构无条件清理——pause() 栈帧持有 downloader 的
    // shared_ptr 跨越 cancel() 的 worker join 窗口，resume 建新
    // downloader 复用同路径段文件后，旧 downloader 迟到的析构把新
    // 尝试正在写的段文件删掉（unlink-while-open），第二次尝试全线
    // 失败 →「暂停后点继续无法恢复下载」
    if (!preserve_segments_.load()) {
        cleanup_segment_files();
    }
}

std::size_t SegmentDownloader::calculate_optimal_segments(
    Bytes file_size,
    const SegmentConfig& config) {

    // Invalid limits cannot safely drive division or adaptive clamping.
    if (!config.min_segment_size || config.min_segment_size > config.max_segment_size ||
        file_size < config.min_segment_size ||
        (file_size < config.min_file_size && file_size <= config.max_segment_size)) {
        return 1;
    }

    const Bytes lower = 1 + (file_size - 1) / config.max_segment_size;
    const Bytes upper = file_size / config.min_segment_size;
    // No partition satisfies both limits. Prefer a single contiguous transfer.
    if (lower > upper || lower > (std::numeric_limits<std::size_t>::max)()) return 1;
    const Bytes desired = config.num_connections ? config.num_connections : 4;
    return static_cast<std::size_t>(std::clamp(desired, lower, upper));
}

void SegmentDownloader::initialize_segments(Bytes file_size) {
    std::lock_guard<std::mutex> lock(segments_mutex_);

    segments_.clear();
    next_segment_ = 0;

    std::size_t num_segments = calculate_optimal_segments(file_size, config_);
    if (config_.adaptive_sizing) {
        range_plan_ = std::make_unique<protocols::RangePlan>(
            file_size, calculate_adaptive_segment_lengths(file_size));
    } else {
        const Bytes range_size = file_size / num_segments +
                                 (file_size % num_segments == 0 ? 0 : 1);
        range_plan_ = std::make_unique<protocols::RangePlan>(file_size,
                                                            range_size);
    }

    for (const auto& range : range_plan_->ranges()) {
        segments_.push_back(std::make_shared<Segment>(range.index, range.begin,
                                                     range.end - 1));
    }
    stats_.total_size = file_size;
}

std::vector<Bytes> SegmentDownloader::calculate_adaptive_segment_lengths(
    Bytes file_size) {
    // Adaptive sizing strategy:
    // - Start segments small at the beginning for faster startup
    // - Gradually increase segment size
    // - Last segment may be larger

    std::size_t num_segments = calculate_optimal_segments(file_size, config_);

    if (num_segments <= 1) {
        return {file_size};
    }

    std::vector<Bytes> segment_sizes;
    segment_sizes.reserve(num_segments);

    // Base segment size (will be adjusted)
    Bytes base_size = file_size / num_segments;

    // Adaptive sizing: smaller segments at the start
    for (std::size_t i = 0; i < num_segments; ++i) {
        // Progressively increase segment size
        double multiplier = 0.5 + (1.5 * static_cast<double>(i) / static_cast<double>(num_segments - 1));
        Bytes seg_size = static_cast<Bytes>(static_cast<double>(base_size) * multiplier);

        // Clamp to min/max segment size
        seg_size = std::clamp(seg_size,
                              static_cast<Bytes>(config_.min_segment_size),
                              static_cast<Bytes>(config_.max_segment_size));

        segment_sizes.push_back(seg_size);
    }

    std::vector<Bytes> lengths;
    lengths.reserve(num_segments);
    Bytes current_pos = 0;
    for (std::size_t i = 0; i < num_segments; ++i) {
        Bytes remaining_bytes = file_size - current_pos;
        Bytes remaining_segments = static_cast<Bytes>(num_segments - i);
        Bytes segment_size = segment_sizes[i];

        // Last segment gets remaining bytes
        if (i == num_segments - 1) {
            segment_size = remaining_bytes;
        } else {
            // Keep room for the remaining segments and avoid invalid ranges.
            Bytes max_size_for_segment = remaining_bytes - (remaining_segments - 1);
            segment_size = std::min(segment_size, max_size_for_segment);
            segment_size = std::max<Bytes>(1, segment_size);
        }

        lengths.push_back(segment_size);
        current_pos += segment_size;
    }
    return lengths;
}

bool SegmentDownloader::start(SegmentDownloadFunc download_func) {
    if (running_.load()) {
        return false;  // Already running
    }
    if (cancelled_.load()) {
        return false;  // Cancelled before start
    }

    try {
    // Get file size from task info
    Bytes file_size = file_size_;
    if (file_size == 0) {
        throw FileIOException("Unknown file size, cannot perform segmented download");
    }

    // Initialize segments
    initialize_segments(file_size);

    if (segments_.empty()) {
        throw FileIOException("Failed to create download segments");
    }

    running_.store(true);
    paused_.store(false);
    failed_.store(false);

    // Reset stats
    stats_.total_size.store(file_size);
    stats_.active_connections.store(0);
    stats_.start_time = std::chrono::steady_clock::now();
    stats_.last_update = stats_.start_time;
    stats_.last_downloaded = 0;
    current_speed_.store(0);

    // Ensure output directory exists (for segment temp files and final output)
    if (create_directory_) {
        try {
            std::filesystem::path out_path(output_path_);
            auto parent = out_path.parent_path();
            if (!parent.empty()) {
                std::filesystem::create_directories(parent);
            }
        } catch (const std::exception& e) {
            running_.store(false);
            throw FileIOException(std::string("Failed to create output directory: ") + e.what());
        }
    }

    // An index is meaningful only in the exact plan that wrote it. Validate
    // half-open absolute intervals before workers inspect any existing bytes.
    const std::string manifest = output_path_ + ".falcon.tmp.segver";
    std::ifstream previous(manifest, std::ios::binary);
    std::string header, version;
    std::getline(previous, header);
    std::getline(previous, version);
    bool matches = resume_enabled_ && header == "Falcon-Ranges-1" &&
                   version == config_.resume_version_key;
    std::size_t recorded = 0;
    Bytes begin = 0, end = 0;
    if (header == "Falcon-Ranges-1") {
        std::string line;
        while (std::getline(previous, line)) {
            std::istringstream range(line);
            if (!(range >> begin >> end) || range.peek() != EOF || begin >= end) {
                matches = false;
                break;
            }
            if (recorded >= segments_.size() || begin != segments_[recorded]->start ||
                end != segments_[recorded]->end + 1) matches = false;
            ++recorded;
        }
    }
    matches = matches && previous.eof() && !previous.bad() && recorded == segments_.size();
    previous.close();

    if (!matches && config_.require_existing_layout)
        throw FileIOException("Saved range layout changed during URL refresh; original segments kept");
    if (!matches) {
        // Workers independently probe the file tail. Never proceed with an
        // incompatible segment left in place, even if unlink failed.
        for (std::size_t i = 0; i < (std::max)(recorded, segments_.size()); ++i) {
            const auto path = get_segment_path(i);
            for (const auto& file : {path, path + ".resume"}) {
                const auto status = std::filesystem::symlink_status(file);
                if (!std::filesystem::exists(status)) continue;
                if (!std::filesystem::is_regular_file(status) ||
                    !remove_segment_file_with_retry(file))
                    throw FileIOException("Cannot reset stale segment: " + file);
            }
        }
        std::ofstream out(manifest, std::ios::binary | std::ios::trunc);
        out << "Falcon-Ranges-1\n" << config_.resume_version_key << '\n';
        for (const auto& segment : segments_)
            out << segment->start << ' ' << segment->end + 1 << '\n';
        out.close();
        if (!out) throw FileIOException("Cannot save segment layout");
    } else {
        // DLC-105b: aggregate written intervals under shared resume interval contract (by real segment file lengths),
        // version-mismatched or corrupt segments do not inherit progress; written and verified semantics separated.
        std::vector<ByteInterval> written;
        for (auto& segment : segments_) {
            const std::string segment_path = get_segment_path(segment->index);
            const auto status = std::filesystem::symlink_status(segment_path);
            if (!std::filesystem::exists(status)) continue;
            if (!std::filesystem::is_regular_file(status))
                throw FileIOException("Invalid segment file: " + segment_path);
            std::ifstream file(segment_path, std::ios::binary | std::ios::ate);
            if (!file.is_open()) continue;
            auto sz = file.tellg();
            if (sz <= 0) continue;
            Bytes downloaded = static_cast<Bytes>(sz);
            if (downloaded > segment->size()) {
                if (config_.require_existing_layout)
                    throw FileIOException("Saved segment exceeds the validated range");
                file.close();
                remove_segment_file_with_retry(segment_path);
                continue;
            }
            written.push_back({segment->start,
                               segment->start + std::min<Bytes>(downloaded, segment->size())});
        }

        auto plan = reconcile_resume_intervals(
            file_size_, file_size_, config_.resume_version_key, version, written, {});
        auto valid_ranges = plan.written_only;
        valid_ranges.insert(valid_ranges.end(), plan.verified.begin(), plan.verified.end());
        for (auto& segment : segments_) {
            const Bytes b0 = segment->start;
            const Bytes e0 = segment->start + segment->size();
            Bytes covered = 0;
            for (const auto& iv : valid_ranges) {
                const Bytes l = (std::max)(b0, iv.begin);
                const Bytes r = (std::min)(e0, iv.end);
                if (r > l) covered += (r - l);
            }
            segment->downloaded.store(covered);
            if (covered >= segment->size()) {
                segment->completed.store(true);
            }
        }
    }

    update_progress();

    // If everything is already downloaded, just merge.
    if (all_segments_completed()) {
        running_.store(false);
        return merge_segments();
    }

    // Start connection monitor thread (store under lock to avoid races with cancel())
    {
        std::thread monitor([this]() { monitor_connections(); });
        std::lock_guard<std::mutex> lock(workers_mutex_);
        monitor_thread_ = std::move(monitor);
    }

    // Start worker threads
    std::size_t desired_workers = config_.num_connections > 0 ? config_.num_connections : segments_.size();
    std::size_t num_workers = std::max<std::size_t>(1, std::min(desired_workers, segments_.size()));
    active_workers_.store(num_workers);

    {
        std::lock_guard<std::mutex> lock(workers_mutex_);
        workers_.clear();
        workers_.reserve(num_workers);

        for (std::size_t i = 0; i < num_workers; ++i) {
            workers_.emplace_back([this, download_func]() {
                while (!cancelled_.load() && !failed_.load()) {
                    if (paused_.load()) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                        continue;
                    }

                    auto segment = allocate_segment();
                    if (!segment) {
                        break;
                    }

                    download_segment(std::move(segment), download_func);
                }

                // 递减必须在 workers_mutex_ 下完成（丢失唤醒收口）：主
                // 等待线程从谓词检查到 cv 内部原子「释锁+阻塞」全程持有
                // 该锁；若此处无锁递减+notify，最后一个 worker 的通知可
                // 能恰好落在「谓词已查过（active>0）、尚未入睡」的间隙
                // 被丢弃 → 主线程 sleeps forever（下方无限期等待移除 30s
                // 兜底后，该竞速从 30s 有界失败变成挂死，CI Coverage
                // ResumeMarksFullSegmentComplete 120s Timeout 即此形态）。
                // 取锁后递减要么先于主线程谓词检查（谓词直接为真），要
                // 么等主线程阻塞释锁后才拿到锁、notify 必然唤醒。
                {
                    std::lock_guard<std::mutex> lock(workers_mutex_);
                    active_workers_.fetch_sub(1);
                }
                cv_.notify_all();
            });
        }
    }

    // Wait for all workers to complete or cancellation/failure
    //
    // 无限期等待（不加 30s 硬帽）：worker 必然有界终止——每次段尝试受
    // curl 停滞看门狗约束（LOW_SPEED，timeout_seconds 默认 30 = 低于
    // 1 B/s 持续 30s 才中止）+ CONNECTTIMEOUT 10s + 重试次数有界；
    // pause/cancel 经 cancelled_ 原子 + cv_.notify_all() 唤醒此处。
    // 旧的 30s wait_for 超时兜底会把一切总时长超过 30s 的健康分段
    // 下载强制取消（cancelled_+failed_ 置位 = 任务 Failed）——慢网络
    // /大文件批量下载「完成后不在已完成列表」的根因：它比 curl 层
    // 的超时语义深一层，P0 修完 CURLOPT_TIMEOUT 后这一层成为新的
    // 绑定约束。真死锁由上述有界性排除，不再需要牺牲正确性的兜底
    {
        std::unique_lock<std::mutex> lock(workers_mutex_);
        cv_.wait(lock, [this]() {
            return active_workers_.load() == 0 || cancelled_.load() || failed_.load();
        });
    }

    running_.store(false);

    // Join workers (don't hold workers_mutex_ while joining)
    std::vector<std::thread> workers_to_join;
    {
        std::lock_guard<std::mutex> lock(workers_mutex_);
        workers_to_join.swap(workers_);
    }
    for (auto& worker : workers_to_join) {
        if (worker.joinable()) {
            worker.join();
        }
    }

    // Stop monitor thread
    {
        std::thread monitor_to_join;
        {
            std::lock_guard<std::mutex> lock(workers_mutex_);
            monitor_to_join = std::move(monitor_thread_);
        }
        if (monitor_to_join.joinable()) {
            monitor_to_join.join();
        }
    }

    if (failed_.load()) {
        return false;
    }

    // Check if cancelled
    if (cancelled_.load()) {
        return false;
    }

    if (!all_segments_completed()) {
        return false;
    }

    // Merge segments into final file
    return merge_segments();
    } catch (const std::exception& e) {
        {
            std::lock_guard<std::mutex> lock(failure_.mutex);
            if (!failure_.message.has_value()) {
                failure_.message = e.what();
            }
        }
        failed_.store(true);
        cancelled_.store(true);
        cancel();
        return false;
    }
}

std::shared_ptr<Segment> SegmentDownloader::allocate_segment() {
    std::lock_guard<std::mutex> lock(segments_mutex_);

    while (next_segment_ < segments_.size()) {
        auto& segment = segments_[next_segment_];
        next_segment_++;

        if (!segment->completed.load() && !segment->active.load()) {
            segment->active.store(true);
            stats_.active_connections++;
            return segment;
        }
    }

    return nullptr;  // No more segments to allocate
}

void SegmentDownloader::download_segment(
    std::shared_ptr<Segment> segment,
    SegmentDownloadFunc download_func) {

    // Ensure segment is marked inactive and active connection count is decremented on all exits.
    struct ConnectionGuard {
        std::shared_ptr<Segment> segment;
        SegmentStats* stats;
        explicit ConnectionGuard(std::shared_ptr<Segment> s, SegmentStats* st)
            : segment(std::move(s)), stats(st) {}
        ~ConnectionGuard() {
            if (segment) {
                segment->active.store(false);
            }
            if (stats) {
                stats->active_connections--;
            }
        }
    } guard(segment, &stats_);

    std::size_t attempt = 0;
    std::string last_error;

    // 段失败记账（重试耗尽与不可恢复失败共用）：failure_.message 只收
    // 首个原因；failed_/cancelled_ 与 worker 退出路径同一丢失唤醒纪律
    // （谓词相关状态变更持 workers_mutex_）
    auto record_failure = [&](const std::string& message) {
        {
            std::lock_guard<std::mutex> lock(failure_.mutex);
            if (!failure_.message.has_value()) {
                failure_.message = message;
            }
        }
        {
            std::lock_guard<std::mutex> lock(workers_mutex_);
            failed_.store(true);
            cancelled_.store(true);
        }
        cv_.notify_all();
    };

    while (!cancelled_.load() && !segment->completed.load() &&
           attempt <= config_.max_retries) {

        if (paused_.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        const std::string segment_path = get_segment_path(segment->index);
        const Bytes segment_size = segment->size();
        // 段文件的真实长度才是续传基线：传输被 abort（如 pause 打断）
        // 后磁盘比 downloaded 原子值长，且 Windows 目录元数据可能仍滞
        // 后真实长度——续传起点必须读真实尾（见 segment_size_via_
        // open_handle），Range 起点才能与 curl 侧 append 落点一致
        Bytes existing_downloaded = segment_size_via_open_handle(segment_path);
        if (existing_downloaded > segment_size) {
            // 超长段（外部篡改/历史半成品）不可续传，整段重来。
            // 删除失败（Windows 扫描器占用窗口）时「从头重下」是谎言：
            // Range 0 照发、写侧 app 进残存超长文件，尺寸闸门必然再次
            // 拒绝并空转耗尽重试梯子——带诚实错误信息立即收口
            if (!remove_segment_file_with_retry(segment_path)) {
                record_failure(
                    "Segment file oversized and cannot be removed: seg" +
                    std::to_string(segment->index) + " (" +
                    std::to_string(existing_downloaded) + " > " +
                    std::to_string(segment_size) + ")");
                break;
            }
            existing_downloaded = 0;
        }
        segment->downloaded.store(existing_downloaded);
        if (existing_downloaded >= segment_size) {
            complete_segment(segment);
            break;
        }
        const std::string& download_path = segment_path;

        try {
            // Call the download function（live_progress = 段级 downloaded
            // 原子：实现方传输过程中实时上报，监控线程据此算速度/进度）
            bool success = download_func(
                url_,
                segment->start + existing_downloaded,  // Resume position
                segment->end,
                download_path,
                cancelled_,
                segment->downloaded
            );

            if (success && !cancelled_.load()) {
                // 精确尺寸校验（取代 validate_pieces 开关的宽松校验）：
                // 段文件完成时必须恰好等于段长——短传（无 Content-Length
                // 时提前断连 curl 也可报 OK）与超发（Range 被忽略回传
                // 整个文件）都在这里拦下，损坏段不进 merge；尺寸不符按
                // 失败走下方 best-effort 更新与重试。读真实尾（目录元
                // 数据在 Windows 可滞后，误报会把完整段再重传一轮）
                const Bytes actual_size =
                    segment_size_via_open_handle(download_path);
                if (actual_size == segment_size) {
                    segment->downloaded.store(segment_size);
                    complete_segment(segment);
                    break;
                }
                last_error = "Segment size mismatch: seg" +
                             std::to_string(segment->index) +
                             " (expected " + std::to_string(segment_size) +
                             ", got " + std::to_string(actual_size) + ")";
            } else if (cancelled_.load()) {
                break;
            } else if (!success) {
                // download_func 返回 false（curl 传输失败/HTTP 状态拒绝/
                // Range 被忽略）——异常路径已在上方 catch 记账，此处兜底
                // 非异常失败，免得重试耗尽时只能回落常量文案
                last_error = "Segment download attempt failed: seg" +
                             std::to_string(segment->index);
            }

        } catch (const std::exception& e) {
            std::cerr << "Segment " << segment->index
                     << " error: " << e.what() << std::endl;
            last_error = e.what();
        }

        // Update downloaded bytes from partial segment file (best-effort)
        {
            // 同 start() 恢复检测：目录占用的段路径 ifstream 打开成功、
            // tellg() 是目录 st_size——超尺寸删除分支不得作用于目录，
            // 占位目录必须保留到段下载打开失败收口
            std::error_code reg_ec;
            const bool is_regular =
                std::filesystem::is_regular_file(segment_path, reg_ec);
            std::ifstream file(segment_path, std::ios::binary | std::ios::ate);
            if (is_regular && file.is_open()) {
                Bytes downloaded = static_cast<Bytes>(file.tellg());
                if (downloaded > segment_size) {
                    // 超尺寸段不可信（本次尝试已确认数据损坏）：删除，
                    // 下次尝试从段头重来；删除失败则不动 downloaded，
                    // 下一轮尝试的恢复检测会发现超长并诚实收口
                    file.close();
                    if (remove_segment_file_with_retry(segment_path)) {
                        segment->downloaded.store(0);
                    }
                } else {
                    segment->downloaded.store(downloaded);
                    if (downloaded >= segment_size) {
                        complete_segment(segment);
                        break;
                    }
                }
            }
        }

        if (cancelled_.load()) {
            break;
        }

        if (attempt >= config_.max_retries) {
            record_failure(last_error.empty()
                               ? "Segment failed: seg" + std::to_string(segment->index)
                               : last_error);
            break;
        }

        ++attempt;
        std::this_thread::sleep_for(
            std::chrono::milliseconds(config_.retry_delay_ms * attempt)
        );
    }
}

void SegmentDownloader::complete_segment(std::shared_ptr<Segment> segment) {
    segment->completed.store(true);
    segment->active.store(false);

    update_progress();
}

bool SegmentDownloader::merge_segments() {
    const std::string publish_output = merge_output_path_.empty()
        ? output_path_ : merge_output_path_;
    const std::string temp_output = merge_output_path_.empty()
        ? output_path_ + ".falcon.tmp.merge" : publish_output + ".merge";
    std::ofstream output_file(temp_output, std::ios::binary | std::ios::trunc);
    if (!output_file.is_open()) {
        throw FileIOException("Failed to create output file: " + temp_output);
    }

    // Merge segments in order
    for (const auto& segment : segments_) {
        std::string segment_path = get_segment_path(segment->index);

        // 最终闸门：merge 前逐段校验尺寸，任何漂移（短传/超发/外部
        // 篡改）都拒绝出成品——错误的 COMPLETED 比失败的下载更糟。
        // 读真实尾：刚写完的段在 Windows 上目录元数据可滞后，误报会
        // 把已完成的全量下载在最后一步炸掉
        const Bytes actual_size = segment_size_via_open_handle(segment_path);
        if (actual_size != segment->size()) {
            std::remove(temp_output.c_str());
            throw FileIOException("Segment size mismatch before merge: seg" +
                                  std::to_string(segment->index) +
                                  " (expected " +
                                  std::to_string(segment->size()) + ", got " +
                                  std::to_string(actual_size) + ")");
        }

        std::ifstream input_file(segment_path, std::ios::binary);
        if (!input_file.is_open()) {
            throw FileIOException("Failed to open segment file: " + segment_path);
        }

        output_file << input_file.rdbuf();
        input_file.close();
    }

    output_file.close();
    if (!output_file) {
        // A failed copy (disk full / I/O error) leaves a truncated temp file;
        // never publish it as the finished output or delete the good segments.
        std::remove(temp_output.c_str());
        throw FileIOException("Failed to write merged output file: " + temp_output);
    }

    // Atomically move into place. 这里是 V1 分段路径的发布点：合并产物
    // 已完整落盘，Windows 杀毒/索引对刚写完文件的瞬时句柄占用值得重试
    // 而不是把几 GB 的合并产物直接删掉（旧实现任何 rename 失败都删除
    // temp_output）；重试耗尽或永久性错误才清理并抛出
    const auto rr =
        protocols::detail::rename_with_retry(temp_output, publish_output);
    if (!rr.ok) {
        std::remove(temp_output.c_str());
        throw FileIOException("Failed to move merged file to destination: " + rr.error);
    }

    // Clean up segment files
    cleanup_segment_files();

    return true;
}

void SegmentDownloader::pause() {
    paused_.store(true);
}

void SegmentDownloader::resume() {
    paused_.store(false);
}

void SegmentDownloader::cancel() {
    // 谓词相关状态变更持锁（同 worker 退出路径的丢失唤醒纪律）
    {
        std::lock_guard<std::mutex> lock(workers_mutex_);
        cancelled_.store(true);
    }
    running_.store(false);
    cv_.notify_all();

    // Wait for workers to finish
    std::vector<std::thread> workers_to_join;
    {
        std::lock_guard<std::mutex> lock(workers_mutex_);
        workers_to_join.swap(workers_);
    }
    for (auto& worker : workers_to_join) {
        if (worker.joinable()) {
            worker.join();
        }
    }

    {
        std::thread monitor_to_join;
        {
            std::lock_guard<std::mutex> lock(workers_mutex_);
            monitor_to_join = std::move(monitor_thread_);
        }
        if (monitor_to_join.joinable()) {
            monitor_to_join.join();
        }
    }
}

void SegmentDownloader::cancel_preserve_segments() {
    // 标志必须先于 cancel() 置位：析构可能紧随 join 返回发生，
    // preserve 读到旧值 false 会把断点文件当失败残渣清掉
    preserve_segments_.store(true);
    cancel();
}

void SegmentDownloader::monitor_connections() {
    while (running_.load() && !cancelled_.load()) {
        if (paused_.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        std::this_thread::sleep_for(std::chrono::seconds(1));

        // Update speed calculation
        auto now = std::chrono::steady_clock::now();
        Bytes downloaded = stats_.total_downloaded.load();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - stats_.last_update).count();

        if (elapsed > 0) {
            // 回落保护：live 进度非严格单调——失败路径可能把段 downloaded
            // 重置回磁盘真相（200 截回、超尺寸段删除归零），瞬间低于上一
            // 次采样时按 0 增量计（无符号下溢会把巨大值算成速度）
            const Bytes diff =
                downloaded > stats_.last_downloaded
                    ? downloaded - stats_.last_downloaded
                    : 0;
            BytesPerSecond speed = (diff * 1000) / static_cast<Bytes>(elapsed);
            current_speed_.store(speed);
            stats_.last_downloaded = downloaded;
            stats_.last_update = now;
        }

        // Update task progress
        update_progress();

        // Check for slow connections
        if (config_.slow_speed_threshold > 0 && active_workers_.load() > 0) {
            BytesPerSecond speed = current_speed_.load();
            if (speed < config_.slow_speed_threshold) {
                // Could restart slow connections here
                // For now, just log
                // std::cerr << "Slow connection detected: "
                //          << format_bytes(speed) << "/s" << std::endl;
            }
        }
    }
}

void SegmentDownloader::update_progress() {
    Bytes total_downloaded = 0;
    std::size_t completed = 0;
    {
        std::lock_guard<std::mutex> lock(segments_mutex_);
        for (const auto& segment : segments_) {
            if (range_plan_) {
                range_plan_->set_progress(
                    segment->index,
                    std::min(segment->downloaded.load(), segment->size()));
            }
            if (segment->completed.load()) {
                ++completed;
            }
        }
        if (range_plan_) total_downloaded = range_plan_->effective_progress();
    }

    stats_.total_downloaded.store(total_downloaded);
    stats_.completed_segments.store(completed);

    const auto total = stats_.total_size.load();
    const auto speed = current_speed_.load();
    if (task_) task_->update_progress(total_downloaded, total, speed);
    if (progress_callback_) {
        try { progress_callback_(total_downloaded, total, speed); }
        catch (...) { /* progress observation must not terminate scheduler threads */ }
    }
}

bool SegmentDownloader::is_active() const noexcept {
    return running_.load() && !paused_.load();
}

std::string SegmentDownloader::failure_message() const {
    std::lock_guard<std::mutex> lock(failure_.mutex);
    return failure_.message.value_or("");
}

float SegmentDownloader::progress() const noexcept {
    return stats_.progress();
}

BytesPerSecond SegmentDownloader::speed() const noexcept {
    return current_speed_.load();
}

Bytes SegmentDownloader::downloaded_bytes() const noexcept {
    return stats_.total_downloaded.load();
}

Bytes SegmentDownloader::total_bytes() const noexcept {
    return stats_.total_size.load();
}

std::size_t SegmentDownloader::completed_segments() const noexcept {
    return stats_.completed_segments.load();
}

std::size_t SegmentDownloader::total_segments() const noexcept {
    // segments_mutex_ is mutable, so we can lock it in a const method
    std::lock_guard<std::mutex> lock(const_cast<SegmentDownloader*>(this)->segments_mutex_);
    return segments_.size();
}

std::size_t SegmentDownloader::active_connections() const noexcept {
    return stats_.active_connections.load();
}

void SegmentDownloader::set_event_listener(IEventListener* listener) {
    event_listener_ = listener;
}

bool SegmentDownloader::all_segments_completed() const noexcept {
    std::lock_guard<std::mutex> lock(const_cast<SegmentDownloader*>(this)->segments_mutex_);
    for (const auto& segment : segments_) {
        if (!segment->completed.load()) {
            return false;
        }
    }
    return true;
}

std::string SegmentDownloader::get_segment_path(std::size_t segment_index) const {
    // Create temp file path for segment
    // Format: output_path.falcon.tmp.segN
    return output_path_ + ".falcon.tmp.seg" + std::to_string(segment_index);
}

void SegmentDownloader::cleanup_segment_files() {
    std::lock_guard<std::mutex> lock(segments_mutex_);
    for (const auto& segment : segments_) {
        std::string segment_path = get_segment_path(segment->index);
        // 只清理普通文件：std::remove 对空目录等价 rmdir，段路径被目录
        // 占用时不得清掉不属于下载器的目录
        std::error_code reg_ec;
        if (std::filesystem::is_regular_file(segment_path, reg_ec)) {
            std::remove(segment_path.c_str());
        }
        std::string resume_path = segment_path + ".resume";
        std::error_code res_ec;
        if (std::filesystem::is_regular_file(resume_path, res_ec)) {
            std::remove(resume_path.c_str());
        }
    }
    const std::string ver_path = output_path_ + ".falcon.tmp.segver";
    std::error_code ver_ec;
    if (std::filesystem::is_regular_file(ver_path, ver_ec)) {
        std::remove(ver_path.c_str());
    }
}

}  // namespace falcon
