// FALCON_USE_CURL is PUBLIC on the parent falcon_protocols target, so this
// TU carries the same definition as http_handler_helpers.hpp and the helper
// header below pulls <curl/curl.h> when it is set.
#include "http_handler_helpers.hpp"

#include <falcon/file_hash.hpp>
#include <falcon/output_committer.hpp>
#include <falcon/positioned_output.hpp>
#include <falcon/pull/transfer_planner.hpp>

#include <functional>
#include <iomanip>
#include <optional>
#include <atomic>
#include <thread>

namespace falcon {
namespace protocols {

namespace {

/// 终局清扫孤儿段文件（任务取消/删除路径）
/**
 * 暂停路径保留段断点（SegmentDownloader::cancel_preserve_segments），
 * 暂停后 download() 返回、map 条目被擦除——此时取消/删除任务没有任何
 * downloader 持有者，断点文件必须在这里补刀清扫，否则永久滞留。
 *
 * 只删 <output>.falcon.tmp.seg 前缀的普通文件：单连接续传文件
 * <output>.falcon.tmp 不匹配前缀（活跃单连接无 map 条目，误删即
 * 断点丢失）；目录绝不触碰——fs::remove 对空目录 = rmdir 语义，
 * 把占位目录当段文件删掉是 SegmentFileOccupied 教训的红线
 */
void sweep_orphan_segment_files(const std::string& output_path) {
    if (output_path.empty()) return;
    const std::filesystem::path out(output_path);
    const std::string prefix = out.filename().string() + ".falcon.tmp.seg";
    std::filesystem::path dir = out.parent_path();
    if (dir.empty()) dir = ".";

    std::error_code dir_ec;
    std::filesystem::directory_iterator it(dir, dir_ec);
    if (dir_ec) return;
    for (const auto& entry : it) {
        const std::string name = entry.path().filename().string();
        if (name.rfind(prefix, 0) != 0) continue;  // 非段文件前缀
        std::error_code type_ec;
        if (entry.is_regular_file(type_ec)) {
            std::error_code rm_ec;
            std::filesystem::remove(entry.path(), rm_ec);
        }
    }
}

// Cross-session partial bytes are reusable only when the representation has
// a stable identity. Last-Modified and filesystem mtime are not strong enough
// to prove that two same-sized responses contain the same bytes.
bool is_strong_etag(const std::string& etag) {
    return etag.size() >= 2 && etag.rfind("W/", 0) != 0 &&
           etag.front() == '"' && etag.back() == '"';
}

std::string strong_content_version(const FileInfo& info) {
    if (!info.expected_sha256.empty()) return "sha256:" + info.expected_sha256;
    if (is_strong_etag(info.etag)) return "etag:" + info.etag;
    return {};
}

std::string url_scope_fingerprint(const std::string& url) {
    // Keep signed URLs and query credentials out of the on-disk sidecar while
    // making an ETag comparison specific to the request URL.
    return FileHasher::calculate(url.data(), url.size(), HashAlgorithm::SHA256);
}

bool partial_version_matches(const std::string& temp_path,
                             const std::string& url,
                             const FileInfo& info) {
    const auto version = strong_content_version(info);
    const auto url_scope = url_scope_fingerprint(url);
    if (version.empty() || info.total_size == 0 || url_scope.empty()) return false;
    std::ifstream in(temp_path + ".version", std::ios::binary);
    std::string saved_scope, saved_version;
    std::uint64_t saved_size = 0;
    if (!(in >> saved_size >> std::quoted(saved_scope) >> std::quoted(saved_version)))
        return false;
    return saved_size == info.total_size &&
           saved_scope == url_scope &&
           saved_version == version;
}

void write_partial_version(const std::string& temp_path,
                           const std::string& url,
                           const FileInfo& info) {
    const auto version = strong_content_version(info);
    const auto sidecar = temp_path + ".version";
    const auto url_scope = url_scope_fingerprint(url);
    if (version.empty() || info.total_size == 0 || url_scope.empty()) {
        std::error_code ec;
        std::filesystem::remove(sidecar, ec);
        return;
    }
    std::ofstream out(sidecar, std::ios::binary | std::ios::trunc);
    if (out) out << info.total_size << ' ' << std::quoted(url_scope) << ' '
                << std::quoted(version) << '\n';
}

void clear_segment_artifacts(const std::string& output_path,
                             const std::string& temp_path) {
    std::error_code ec;
    std::filesystem::remove(temp_path, ec);
    std::filesystem::remove(temp_path + ".version", ec);
    std::filesystem::remove(temp_path + ".merge", ec);
    const std::filesystem::path out(output_path);
    const std::string prefix = out.filename().string() + ".falcon.tmp.seg";
    auto dir = out.parent_path();
    if (dir.empty()) dir = ".";
    std::filesystem::directory_iterator it(dir, ec);
    if (ec) return;
    for (const auto& entry : it) {
        if (entry.path().filename().string().rfind(prefix, 0) != 0) continue;
        std::error_code type_ec;
        if (!entry.is_regular_file(type_ec)) continue;
        std::error_code rm_ec;
        std::filesystem::remove(entry.path(), rm_ec);
    }
}

bool recover_pending_output(DownloadTask::Ptr task, const FileInfo& info)
{
    const auto intent = task->output_path() + ".falcon.commit";
    std::error_code ec;
    if (!std::filesystem::exists(intent, ec)) return false;
    if (ec) throw FileIOException("Cannot inspect output commit intent: " + ec.message());
    std::string error;
    if (!OutputCommitter::recover(task->output_path(), &error, true)) {
        throw FileIOException("Cannot recover pending output commit: " + error);
    }
    const auto size = std::filesystem::file_size(task->output_path(), ec);
    if (ec) throw FileIOException("Recovered output is unavailable: " + ec.message());
    const auto integrity = verify_download_integrity(
        task, task->output_path(), size, info.expected_sha256,
        HashAlgorithm::SHA256);
    if (!integrity.complete ||
        (integrity.digest_expected && !integrity.verified)) {
        throw DownloadFailedException(
            "Recovered output integrity check failed: " + integrity.error);
    }
    task->update_progress(size, size, 0);
    task->set_status(TaskStatus::Completed);
    (void)OutputCommitter::complete(task->output_path());
    return true;
}

}  // namespace

#ifdef FALCON_USE_CURL
namespace {

bool recover_http_output(const TransferSessionParameters& parameters,
                         TransferEventEmitter& events) {
    const auto intent = parameters.output_path + ".falcon.commit";
    std::error_code ec;
    if (!std::filesystem::exists(intent, ec)) return false;
    if (ec) throw FileIOException("Cannot inspect output commit intent: " + ec.message());
    std::string error;
    if (!OutputCommitter::recover(parameters.output_path, &error, true))
        throw FileIOException("Cannot recover pending HTTP output: " + error);
    const auto size = std::filesystem::file_size(parameters.output_path, ec);
    if (ec) throw FileIOException("Recovered HTTP output is unavailable: " + ec.message());
    if (parameters.file_info.total_size > 0 &&
        size != parameters.file_info.total_size)
        throw DownloadFailedException("Recovered HTTP output size does not match metadata");
    const auto& expected = parameters.file_info.expected_sha256;
    if (!expected.empty()) {
        VerificationInfo verification;
        verification.algorithm = "sha-256";
        verification.expected_hash = expected;
        verification.status = VerificationStatus::InProgress;
        events.emit(TransferEventKind::Verification, size, size, 0, {}, std::nullopt,
                    std::nullopt, std::nullopt, verification);
        const auto hash = FileHasher::verify_streaming(
            parameters.output_path, expected, HashAlgorithm::SHA256);
        verification.calculated_hash = hash.calculated;
        verification.status = hash.valid ? VerificationStatus::Passed
                                         : VerificationStatus::Failed;
        events.emit(TransferEventKind::Verification, size, size, 0, {}, std::nullopt,
                    std::nullopt, std::nullopt, verification);
        if (!hash.valid)
            throw DownloadFailedException("Recovered HTTP output SHA-256 verification failed");
    }
    events.emit(TransferEventKind::OutputReady, size, size, 0,
                parameters.output_path);
    events.emit(TransferEventKind::Progress, size, size, 0);
    if (events.emit(TransferEventKind::Completed, size, size))
        (void)OutputCommitter::complete(parameters.output_path);
    return true;
}

class RetryableHttpStreamError final : public NetworkException {
public:
    using NetworkException::NetworkException;
};

struct HttpStreamCheckpoint {
    Bytes prefix = 0;
    Bytes total = 0;
    std::string etag;
};

HttpStreamCheckpoint read_http_stream_checkpoint(
    const std::string& temp, const TransferSessionParameters& parameters) {
    if (!parameters.options.resume_enabled) return {};
    HttpStreamCheckpoint record;
    std::string scope;
    std::ifstream in(temp + ".stream-checkpoint", std::ios::binary);
    if (!(in >> record.prefix >> record.total >> std::quoted(scope) >>
          std::quoted(record.etag))) return {};
    in >> std::ws;
    std::error_code ec;
    const auto size = std::filesystem::file_size(temp, ec);
    if (!in.eof() || !is_strong_etag(record.etag) || record.prefix == 0 ||
        record.prefix >= record.total || ec || size < record.prefix ||
        scope != url_scope_fingerprint(parameters.url) ||
        (parameters.file_info.total_size != 0 &&
         parameters.file_info.total_size != record.total) ||
        (is_strong_etag(parameters.file_info.etag) &&
         parameters.file_info.etag != record.etag)) return {};
    return record;
}

struct HttpStreamContext {
    const TransferSessionParameters* parameters = nullptr;
    TransferEventEmitter* events = nullptr;
    TransferWriteBarrier* writes = nullptr;
    PositionedOutput* output = nullptr;
    HeaderData response_headers;
    std::string checkpoint_path;
    Bytes checkpointed = 0;
    HttpStreamCheckpoint resume;
    http::RangeReader* range_reader = nullptr;
    bool resume_version_changed = false;
    std::exception_ptr write_failure;
    const std::function<bool()>* cancelled = nullptr;
    Bytes downloaded = 0;
    Bytes last_reported = 0;
    std::chrono::steady_clock::time_point last_report =
        std::chrono::steady_clock::now();
    CURL* curl = nullptr;
    BytesPerSecond applied_rate = 0;
};

size_t http_stream_header_callback(char* data, size_t size, size_t count,
                                   void* opaque) {
    auto* context = static_cast<HttpStreamContext*>(opaque);
    const std::string line(data, size * count);
    if (line.rfind("HTTP/", 0) == 0) context->response_headers = {};
    const auto consumed = header_callback(data, size, count, &context->response_headers);
    if (context->range_reader && consumed == size * count)
        return context->range_reader->consume_header(data, consumed);
    return consumed;
}

// Record a prefix only after the data is durable. An interrupted metadata
// write is treated as an unusable checkpoint by the resume reader.
void checkpoint_http_stream(HttpStreamContext& context, Bytes prefix) {
    const auto& headers = context.response_headers;
    const auto total = context.resume.prefix ? context.resume.total : headers.content_length;
    if (context.checkpoint_path.empty() || !is_strong_etag(headers.etag) ||
        total == 0 || prefix > total) return;
    constexpr Bytes checkpoint_interval = 1024 * 1024;
    if (context.checkpointed != 0 &&
        prefix - context.checkpointed < checkpoint_interval &&
        prefix != total) return;
    long status = 0;
    curl_easy_getinfo(context.curl, CURLINFO_RESPONSE_CODE, &status);
    if (status != (context.resume.prefix ? 206 : 200)) return;
    context.output->flush_durable();
    std::ofstream record(context.checkpoint_path, std::ios::binary | std::ios::trunc);
    record << prefix << ' ' << total << ' '
           << std::quoted(url_scope_fingerprint(context.parameters->url)) << ' '
           << std::quoted(headers.etag) << '\n';
    record.flush();
    if (!record) throw FileIOException("Cannot persist HTTP stream checkpoint");
    context.checkpointed = prefix;
}

size_t http_stream_write_callback(char* data, size_t size, size_t count,
                                  void* opaque) {
    if (size != 0 && count > (std::numeric_limits<size_t>::max)() / size) return 0;
    const auto bytes = size * count;
    auto* context = static_cast<HttpStreamContext*>(opaque);
    if (!context || !context->parameters || !context->output ||
        !context->events || !context->writes || !context->cancelled) return 0;
    const auto& parameters = *context->parameters;
    std::size_t offset = 0;
    while (offset < bytes) {
        if ((*context->cancelled)()) return 0;
        auto chunk = bytes - offset;
        if (chunk > (std::numeric_limits<Bytes>::max)() - context->downloaded)
            return 0;
        if (parameters.write_buffer_budget)
            chunk = (std::min)(chunk, parameters.write_buffer_budget->limit_bytes());
        if (parameters.bandwidth_budget && parameters.bandwidth_budget->rate() > 0)
            chunk = (std::min)(chunk, static_cast<std::size_t>(
                parameters.bandwidth_budget->burst()));
        if (chunk == 0) return 0;
        std::optional<PendingWriteBudget::Reservation> reservation;
        if (parameters.write_buffer_budget) {
            reservation = parameters.write_buffer_budget->reserve(
                chunk, std::chrono::hours(24), *context->cancelled);
            if (!reservation) return 0;
        }
        if (parameters.bandwidth_budget &&
            !parameters.bandwidth_budget->consume(
                chunk, std::chrono::hours(24), *context->cancelled)) return 0;
        try {
            if (!context->writes->write([&] {
                    context->output->write_at(context->downloaded, data + offset, chunk);
                    checkpoint_http_stream(*context, context->downloaded + chunk);
                })) return 0;
        } catch (...) {
            context->write_failure = std::current_exception();
            return 0;
        }
        offset += chunk;
        context->downloaded += chunk;
        const auto now = std::chrono::steady_clock::now();
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - context->last_report).count();
        if (elapsed >= 200 || offset == bytes) {
            const auto speed = elapsed > 0
                ? (context->downloaded - context->last_reported) * 1000 /
                      static_cast<Bytes>(elapsed)
                : 0;
            context->events->emit(TransferEventKind::Progress,
                context->downloaded,
                parameters.file_info.total_size,
                speed);
            context->last_report = now;
            context->last_reported = context->downloaded;
        }
    }
    return bytes;
}

size_t http_stream_range_callback(char* data, size_t size, size_t count,
                                  void* opaque) {
    auto* context = static_cast<HttpStreamContext*>(opaque);
    if (size != 0 && count > (std::numeric_limits<size_t>::max)() / size) return 0;
    return context->range_reader->consume(data, size * count);
}

int http_stream_progress_callback(void* opaque, curl_off_t, curl_off_t,
                                  curl_off_t, curl_off_t) {
    auto* context = static_cast<HttpStreamContext*>(opaque);
    if (!context || !context->cancelled || (*context->cancelled)()) return 1;
    const auto rate = current_rate_limit(*context->parameters);
    if (rate != context->applied_rate) {
        curl_easy_setopt(context->curl, CURLOPT_MAX_RECV_SPEED_LARGE,
                         static_cast<curl_off_t>(rate));
        context->applied_rate = rate;
    }
    return 0;
}

class HttpStreamTransferSession final : public TransferSession {
public:
    explicit HttpStreamTransferSession(TransferSessionParameters parameters)
        : parameters_(std::move(parameters)) {}

    const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    Capabilities capabilities() const noexcept override {
        return {true, true, true};
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        if (cancelled()) return;
        FALCON_LOG_INFO_STREAM("HTTP execution task=" << parameters_.task.task_id
                              << " mode=stream");
        if (parameters_.output_path.empty())
            throw FileIOException("HTTP output path is empty");
        if (recover_http_output(parameters_, events)) return;
        if (parameters_.flow_budget) {
            const auto host = http_budget_host_key(parameters_.url);
            auto lease = parameters_.flow_budget->acquire(
                parameters_.task.node_id + ":" +
                    std::to_string(parameters_.task.task_id), host,
                std::chrono::hours(24), cancelled, parameters_.flow_weight);
            if (!lease) return;
            run_with_retries(events, writes, cancelled);
            return;
        }
        run_with_retries(events, writes, cancelled);
    }

private:
    void run_with_retries(TransferEventEmitter& events, TransferWriteBarrier& writes,
                          const std::function<bool()>& cancelled) {
        for (std::size_t attempt = 0; !cancelled(); ++attempt) {
            try {
                run_with_lease(events, writes, cancelled);
                return;
            } catch (const RetryableHttpStreamError&) {
                if (cancelled()) return;
                if (attempt >= parameters_.options.max_retries) throw;
                const auto delay = std::chrono::seconds(parameters_.options.retry_delay_seconds);
                const auto deadline = std::chrono::steady_clock::now() + delay;
                while (!cancelled() && std::chrono::steady_clock::now() < deadline)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
    }

    void run_with_lease(TransferEventEmitter& events, TransferWriteBarrier& writes,
                        const std::function<bool()>& cancelled) {
        const auto temp_path = parameters_.output_path + ".falcon.tmp";
        const auto checkpoint_path = temp_path + ".stream-checkpoint";
        std::error_code checkpoint_error;
        const auto resume = read_http_stream_checkpoint(temp_path, parameters_);
        if (!writes.write([&] {
                if (resume.prefix) {
                    std::filesystem::resize_file(temp_path, resume.prefix);
                    return;
                }
                std::filesystem::remove(checkpoint_path, checkpoint_error);
                if (checkpoint_error) throw FileIOException("Cannot retire HTTP stream checkpoint");
                std::ofstream reset(temp_path, std::ios::binary | std::ios::trunc);
                if (!reset) throw FileIOException("Cannot open HTTP temporary output: " + temp_path);
            })) return;
        auto output = std::make_unique<PositionedOutput>(temp_path);
        CURL* curl = curl_easy_init();
        if (!curl) throw NetworkException("Failed to initialize CURL");
        struct CurlCleanup { CURL* value; ~CurlCleanup() { curl_easy_cleanup(value); } } cleanup{curl};
        CurlHeaderList headers;
        CurlAuthStrings auth;
        apply_common_curl_options(curl, parameters_.options, true, headers, auth);
        HttpStreamContext context;
        context.parameters = &parameters_;
        context.events = &events;
        context.writes = &writes;
        context.output = output.get();
        if (parameters_.options.resume_enabled) context.checkpoint_path = checkpoint_path;
        context.cancelled = &cancelled;
        context.curl = curl;
        context.resume = resume;
        context.downloaded = resume.prefix;
        context.last_reported = resume.prefix;
        context.checkpointed = resume.prefix;
        std::optional<http::RangeReader> range_reader;
        std::string range_spec;
        if (resume.prefix) {
            const http::ByteRange requested{resume.prefix, resume.total};
            range_spec = requested.curl_spec();
            range_reader.emplace(requested, resume.total,
                [&](const std::uint8_t* data, std::size_t length) {
                    if (context.response_headers.etag != resume.etag) {
                        context.resume_version_changed = true;
                        return false;
                    }
                    return http_stream_write_callback(
                        reinterpret_cast<char*>(const_cast<std::uint8_t*>(data)),
                        1, length, &context) == length;
                });
            context.range_reader = &*range_reader;
            const auto if_range = "If-Range: " + resume.etag;
            auto* appended = curl_slist_append(headers.list, if_range.c_str());
            if (!appended) throw NetworkException("Cannot allocate HTTP If-Range header");
            headers.list = appended;
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers.list);
            curl_easy_setopt(curl, CURLOPT_RANGE, range_spec.c_str());
        }
        context.applied_rate = current_rate_limit(parameters_);
        curl_easy_setopt(curl, CURLOPT_URL, parameters_.url.c_str());
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, resume.prefix
                         ? http_stream_range_callback : http_stream_write_callback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &context);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, http_stream_header_callback);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &context);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, http_stream_progress_callback);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &context);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        if (parameters_.options.timeout_seconds > 0) {
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME,
                static_cast<long>(parameters_.options.timeout_seconds));
        }
        curl_easy_setopt(curl, CURLOPT_MAX_RECV_SPEED_LARGE,
                         static_cast<curl_off_t>(context.applied_rate));
        const auto result = curl_easy_perform(curl);
        if (cancelled()) {
            output.reset();
            return;
        }
        if (context.write_failure) std::rethrow_exception(context.write_failure);
        output->flush_durable();
        output.reset();
        long response_code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);
        if (range_reader && !range_reader->finish()) {
            const auto failure = range_reader->failure();
            const bool incompatible = context.resume_version_changed ||
                response_code == 200 || response_code == 416 ||
                failure == http::RangeReadFailure::MissingContentRange ||
                failure == http::RangeReadFailure::MalformedContentRange ||
                failure == http::RangeReadFailure::RangeMismatch ||
                failure == http::RangeReadFailure::TotalMismatch ||
                (result == CURLE_OK && failure == http::RangeReadFailure::BodyLengthMismatch);
            if (incompatible && !writes.write([&] {
                    std::filesystem::remove(checkpoint_path);
                    std::filesystem::resize_file(temp_path, 0);
                })) return;
            if (response_code >= 500)
                throw RetryableHttpStreamError("HTTP error: " + std::to_string(response_code));
            if (response_code >= 400 && response_code != 416)
                throw NetworkException("HTTP error: " + std::to_string(response_code));
            throw RetryableHttpStreamError("HTTP stream resume range rejected");
        }
        if (result == CURLE_PARTIAL_FILE || result == CURLE_RECV_ERROR ||
            result == CURLE_SEND_ERROR || result == CURLE_OPERATION_TIMEDOUT ||
            result == CURLE_COULDNT_CONNECT)
            throw RetryableHttpStreamError(std::string("CURL error: ") + curl_easy_strerror(result));
        if (result != CURLE_OK)
            throw NetworkException(std::string("CURL error: ") + curl_easy_strerror(result));
        if (!resume.prefix && response_code == 206)
            throw DownloadFailedException("Unexpected partial response to full HTTP stream");
        if (response_code >= 500)
            throw RetryableHttpStreamError("HTTP error: " + std::to_string(response_code));
        if (response_code < 200 || response_code >= 300)
            throw NetworkException("HTTP error: " + std::to_string(response_code));

        std::error_code ec;
        const auto actual_size = std::filesystem::file_size(temp_path, ec);
        if (ec) throw FileIOException("Cannot inspect HTTP temporary output: " + ec.message());
        curl_off_t response_size = -1;
        curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &response_size);
        if (response_size >= 0 && actual_size != resume.prefix + static_cast<std::uint64_t>(response_size))
            throw DownloadFailedException("HTTP body size does not match response Content-Length");
        const auto expected = parameters_.file_info.expected_sha256;
        if (!expected.empty()) {
            VerificationInfo verification;
            verification.algorithm = "sha-256";
            verification.expected_hash = expected;
            verification.status = VerificationStatus::InProgress;
            events.emit(TransferEventKind::Verification, context.downloaded,
                        parameters_.file_info.total_size, 0, {}, std::nullopt,
                        std::nullopt, std::nullopt, verification);
            const auto hash = FileHasher::verify_streaming(
                temp_path, expected, HashAlgorithm::SHA256);
            verification.calculated_hash = hash.calculated;
            verification.status = hash.valid
                ? VerificationStatus::Passed : VerificationStatus::Failed;
            events.emit(TransferEventKind::Verification, context.downloaded,
                        parameters_.file_info.total_size, 0, {}, std::nullopt,
                        std::nullopt, std::nullopt, verification);
            if (verification.status != VerificationStatus::Passed)
                throw DownloadFailedException("HTTP SHA-256 verification failed");
        }
        std::string error;
        falcon::detail::visit_publish_test_point(falcon::detail::PublishTestPoint::BeforeBarrier);
        if (cancelled()) return;
        if (!writes.write([&] {
                falcon::detail::visit_publish_test_point(falcon::detail::PublishTestPoint::InsideBarrier);
                if (!OutputCommitter::commit(temp_path, parameters_.output_path, &error))
                    throw FileIOException("Cannot publish HTTP output: " + error);
                std::filesystem::remove(checkpoint_path, checkpoint_error);
            })) return;
        if (cancelled()) return;
        events.emit(TransferEventKind::OutputReady, context.downloaded,
                    parameters_.file_info.total_size, 0, parameters_.output_path);
        events.emit(TransferEventKind::Progress, actual_size, actual_size, 0);
        if (events.emit(TransferEventKind::Completed, actual_size, actual_size))
            (void)OutputCommitter::complete(parameters_.output_path);
    }

    TransferSessionParameters parameters_;
};

class HttpRangeTransferSession final : public TransferSession {
public:
    explicit HttpRangeTransferSession(TransferSessionParameters parameters)
        : parameters_(std::move(parameters)) {}

    const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    Capabilities capabilities() const noexcept override {
        return {true, true, true};
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        if (cancelled()) return;
        FALCON_LOG_INFO_STREAM("HTTP execution task=" << parameters_.task.task_id
                              << " mode=ranges");
        if (recover_http_output(parameters_, events)) return;
        if (parameters_.file_info.total_size == 0)
            throw DownloadFailedException("HTTP Range requires a known resource size");

        const auto segmented_temp = parameters_.output_path + ".falcon.tmp";
        if (!partial_version_matches(segmented_temp, parameters_.url,
                                     parameters_.file_info)) {
            clear_segment_artifacts(parameters_.output_path, segmented_temp);
        }
        write_partial_version(segmented_temp, parameters_.url,
                              parameters_.file_info);

        SegmentConfig config;
        config.num_connections = parameters_.options.max_connections;
        config.min_segment_size = parameters_.options.min_segment_size;
        config.min_file_size = parameters_.options.min_segment_size;
        config.timeout_seconds = parameters_.options.timeout_seconds;
        config.max_retries = parameters_.options.max_retries;
        config.retry_delay_ms = parameters_.options.retry_delay_seconds * 1000;
        config.adaptive_sizing = parameters_.options.adaptive_segment_sizing;
        SegmentDownloader downloader(
            parameters_.file_info.total_size,
            parameters_.options.resume_enabled,
            parameters_.options.create_directory,
            parameters_.url, parameters_.output_path, config,
            [&](Bytes downloaded, Bytes total, BytesPerSecond speed) {
                events.emit(TransferEventKind::Progress, downloaded, total, speed);
            }, segmented_temp);

        TransferBudgetContext budgets;
        budgets.task_key = parameters_.task.node_id + ":" +
                           std::to_string(parameters_.task.task_id);
        budgets.flow_weight = parameters_.flow_weight;
        budgets.flow_budget = parameters_.flow_budget;
        budgets.pending_write_budget = parameters_.write_buffer_budget;
        budgets.bandwidth_budget = parameters_.bandwidth_budget;

        DownloadOptions segment_options = parameters_.options;
        const auto connections = (std::max<std::size_t>)(
            1, parameters_.options.max_connections);
        const auto rate_limit = current_rate_limit(parameters_);
        segment_options.speed_limit = rate_limit == 0 ? 0 :
            (std::max<BytesPerSecond>)(1, rate_limit / connections);
        const auto validator = is_strong_etag(parameters_.file_info.etag)
            ? parameters_.file_info.etag
            : parameters_.file_info.last_modified_header;

        std::atomic<bool> stopping{false};
        std::thread cancellation_watch([&] {
            while (!stopping.load(std::memory_order_acquire)) {
                if (cancelled()) {
                    downloader.cancel_preserve_segments();
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        });

        bool succeeded = false;
        try {
            succeeded = downloader.start(
                [&](const std::string& url, Bytes start, Bytes end,
                    const std::string& segment_path,
                    std::atomic<bool>& segment_cancelled,
                    std::atomic<Bytes>& live_progress) {
                    return download_segment_curl(
                        url, start, end, parameters_.file_info.total_size,
                        segment_path, segment_options, validator,
                        segment_cancelled, live_progress, &budgets, &writes,
                        [this] { return current_rate_limit(parameters_); },
                        connections);
                });
        } catch (...) {
            stopping.store(true, std::memory_order_release);
            cancellation_watch.join();
            throw;
        }
        stopping.store(true, std::memory_order_release);
        cancellation_watch.join();

        if (cancelled()) return;
        if (!succeeded) {
            const auto message = downloader.failure_message();
            throw DownloadFailedException(message.empty()
                ? "HTTP Range download failed" : message);
        }

        std::error_code ec;
        const auto actual_size = std::filesystem::file_size(segmented_temp, ec);
        if (ec) throw FileIOException("Cannot inspect merged HTTP Range output: " + ec.message());
        if (actual_size != parameters_.file_info.total_size)
            throw DownloadFailedException("HTTP Range output size does not match metadata");

        const auto& expected = parameters_.file_info.expected_sha256;
        if (!expected.empty()) {
            VerificationInfo verification;
            verification.algorithm = "sha-256";
            verification.expected_hash = expected;
            verification.status = VerificationStatus::InProgress;
            events.emit(TransferEventKind::Verification, actual_size, actual_size, 0,
                        {}, std::nullopt, std::nullopt, std::nullopt, verification);
            const auto hash = FileHasher::verify_streaming(
                segmented_temp, expected, HashAlgorithm::SHA256);
            verification.calculated_hash = hash.calculated;
            verification.status = hash.valid ? VerificationStatus::Passed
                                             : VerificationStatus::Failed;
            events.emit(TransferEventKind::Verification, actual_size, actual_size, 0,
                        {}, std::nullopt, std::nullopt, std::nullopt, verification);
            if (!hash.valid) {
                clear_segment_artifacts(parameters_.output_path, segmented_temp);
                throw DownloadFailedException("HTTP Range SHA-256 verification failed");
            }
        }

        std::string publish_error;
        bool committed = false;
        falcon::detail::visit_publish_test_point(falcon::detail::PublishTestPoint::BeforeBarrier);
        if (!writes.write([&] {
                falcon::detail::visit_publish_test_point(falcon::detail::PublishTestPoint::InsideBarrier);
                committed = OutputCommitter::commit(
                    segmented_temp, parameters_.output_path, &publish_error);
            })) return;
        if (cancelled()) return;
        if (!committed)
            throw FileIOException("Cannot publish HTTP Range output: " + publish_error);
        std::filesystem::remove(segmented_temp + ".version", ec);
        events.emit(TransferEventKind::OutputReady, actual_size, actual_size, 0,
                    parameters_.output_path);
        events.emit(TransferEventKind::Progress, actual_size, actual_size, 0);
        if (events.emit(TransferEventKind::Completed, actual_size, actual_size))
            (void)OutputCommitter::complete(parameters_.output_path);
    }

private:
    TransferSessionParameters parameters_;
};

class HttpP2spTransferSession final : public TransferSession {
public:
    HttpP2spTransferSession(TransferSessionParameters parameters,
                           std::vector<PullSource> sources)
        : parameters_(std::move(parameters)), sources_(std::move(sources)) {}

    const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    Capabilities capabilities() const noexcept override {
        return {true, true, true};
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        if (cancelled()) return;
        if (recover_http_output(parameters_, events)) return;
        SegmentedPuller::Config config;
        if (parameters_.options.pull_probe_timeout_ms > 0) {
            config.probe_timeout = std::chrono::milliseconds(
                static_cast<std::int64_t>(
                    parameters_.options.pull_probe_timeout_ms));
        }
        SegmentedPuller puller(config);
        puller.download_session(parameters_, events, writes, cancelled, sources_);
    }

private:
    TransferSessionParameters parameters_;
    std::vector<PullSource> sources_;
};

class HttpMetadataPlanningTransferSession final : public TransferSession {
public:
    using MetadataProbe =
        std::function<FileInfo(const TransferSessionParameters&)>;
    using SessionPlanner =
        std::function<std::unique_ptr<TransferSession>(
            const TransferSessionParameters&)>;

    HttpMetadataPlanningTransferSession(TransferSessionParameters parameters,
                                        MetadataProbe probe,
                                        SessionPlanner planner)
        : parameters_(std::move(parameters)), probe_(std::move(probe)),
          planner_(std::move(planner)) {}

    const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    Capabilities capabilities() const noexcept override { return {true, true, true}; }

    void run(TransferEventEmitter& events, TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        if (cancelled()) return;
        auto info = probe_(parameters_);
        if (info.expected_sha256.empty())
            info.expected_sha256 = parameters_.file_info.expected_sha256.empty()
                ? parameters_.options.expected_sha256
                : parameters_.file_info.expected_sha256;
        parameters_.file_info = std::move(info);
        if (!events.emit(TransferEventKind::FileInfo, 0,
                         parameters_.file_info.total_size, 0, {},
                         parameters_.file_info) || cancelled()) return;

        auto session = planner_(parameters_);
        if (!session)
            throw NetworkException("HTTP metadata planning produced no session");
        if (session->parameters().task != parameters_.task ||
            session->parameters().generation != parameters_.generation)
            throw NetworkException("HTTP planned session identity mismatch");
        session->run(events, writes, cancelled);
    }

private:
    TransferSessionParameters parameters_;
    MetadataProbe probe_;
    SessionPlanner planner_;
};

/// Compatibility session for HTTP modes whose existing implementation still
/// owns checkpoint and retry details. TaskManager nevertheless sees one
/// session provider and one event stream.
class HttpLegacyTransferSession final : public TransferSession {
public:
    HttpLegacyTransferSession(HttpHandler& handler,
                              TransferSessionParameters parameters)
        : handler_(handler), parameters_(std::move(parameters)) {}

    const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier&,
             const std::function<bool()>& cancelled) override {
        if (cancelled()) return;
        FALCON_LOG_INFO_STREAM("HTTP execution task=" << parameters_.task.task_id
                              << " mode=legacy");
        auto task = std::make_shared<DownloadTask>(
            parameters_.task.task_id, parameters_.url, parameters_.options);
        task->set_output_path(parameters_.output_path);
        task->set_status(TaskStatus::Downloading);

        class Listener final : public IEventListener {
        public:
            Listener(TransferEventEmitter& events, DownloadTask::Ptr task,
                     const TransferSessionParameters& parameters)
                : events_(events), task_(std::move(task)),
                  parameters_(parameters) {}

            // The legacy download path reads limits/budgets through the
            // listener. Without these overrides it would see the default
            // zero limit and lose engine-global/task speed limits plus the
            // shared transfer budgets entirely.
            [[nodiscard]] BytesPerSecond query_speed_limit(TaskId) override {
                return current_rate_limit(parameters_);
            }

            [[nodiscard]] TransferBudgetContext query_transfer_budgets(
                TaskId) override {
                TransferBudgetContext context;
                context.task_key = parameters_.task.node_id + ":" +
                                   std::to_string(parameters_.task.task_id);
                context.flow_weight = parameters_.flow_weight;
                context.flow_budget = parameters_.flow_budget;
                context.pending_write_budget = parameters_.write_buffer_budget;
                context.bandwidth_budget = parameters_.bandwidth_budget;
                return context;
            }

            void on_status_changed(TaskId, TaskStatus, TaskStatus next) override {
                switch (next) {
                case TaskStatus::Preparing:
                    events_.emit(TransferEventKind::Preparing);
                    break;
                case TaskStatus::Paused:
                    events_.emit(TransferEventKind::Paused, task_->downloaded_bytes(),
                                 task_->total_bytes());
                    break;
                case TaskStatus::Cancelled:
                    events_.emit(TransferEventKind::Cancelled,
                                 task_->downloaded_bytes(), task_->total_bytes());
                    break;
                case TaskStatus::Failed:
                    events_.emit(TransferEventKind::Failed, task_->downloaded_bytes(),
                                 task_->total_bytes(), 0, task_->error_message());
                    break;
                case TaskStatus::Completed:
                    events_.emit(TransferEventKind::OutputReady,
                                 task_->downloaded_bytes(), task_->total_bytes(), 0,
                                 parameters_.output_path.empty()
                                     ? task_->output_path()
                                     : parameters_.output_path);
                    events_.emit(TransferEventKind::Completed,
                                 task_->downloaded_bytes(), task_->total_bytes());
                    break;
                case TaskStatus::Downloading:
                case TaskStatus::Pending:
                    break;
                }
            }

            void on_progress(const ProgressInfo& info) override {
                events_.emit(TransferEventKind::Progress, info.downloaded_bytes,
                             info.total_bytes, info.speed);
            }

            void on_error(TaskId, const std::string& message) override {
                events_.emit(TransferEventKind::Failed, task_->downloaded_bytes(),
                             task_->total_bytes(), 0, message);
            }

            void on_file_info(TaskId, const FileInfo& info) override {
                events_.emit(TransferEventKind::FileInfo, task_->downloaded_bytes(),
                             info.total_size, 0, {}, info);
            }

        private:
            TransferEventEmitter& events_;
            DownloadTask::Ptr task_;
            const TransferSessionParameters& parameters_;
        } listener(events, task, parameters_);
        task->set_listener(&listener);

        std::atomic<bool> finished{false};
        std::atomic<bool> cancel_sent{false};
        std::atomic<bool> pause_sent{false};
        std::thread controller([&] {
            while (!finished.load(std::memory_order_acquire)) {
                // The combined stop predicate includes pause_requested, so
                // pause MUST be checked before cancellation — otherwise a
                // pause is misread as a cancel and the shadow task emits a
                // Cancelled event that overwrites the real task's Paused
                // status (resume then fails).
                if (parameters_.pause_requested_provider &&
                    parameters_.pause_requested_provider()) {
                    if (!pause_sent.exchange(true)) handler_.pause(task);
                } else if (cancelled() && !cancel_sent.exchange(true)) {
                    handler_.cancel(task);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        });

        try {
            handler_.download(task, &listener);
        } catch (...) {
            finished.store(true, std::memory_order_release);
            controller.join();
            task->set_listener(nullptr);
            throw;
        }
        finished.store(true, std::memory_order_release);
        controller.join();
        task->set_listener(nullptr);

        if (cancelled() || task->status() == TaskStatus::Cancelled ||
            task->status() == TaskStatus::Paused) return;
        if (task->status() == TaskStatus::Failed) {
            throw NetworkException(task->error_message().empty()
                                       ? "HTTP legacy transfer failed"
                                       : task->error_message());
        }
        if (task->status() != TaskStatus::Completed)
            throw NetworkException("HTTP legacy transfer ended without a terminal status");
    }

private:
    HttpHandler& handler_;
    TransferSessionParameters parameters_;
};

std::unique_ptr<TransferSession> make_http_transfer_session(
    const TransferSessionParameters& parameters, HttpHandler* legacy_handler,
    bool metadata_probed = false) {
    auto planned = parameters;
    if (planned.file_info.expected_sha256.empty())
        planned.file_info.expected_sha256 = planned.options.expected_sha256;
    const auto& options = planned.options;
    const auto& info = planned.file_info;
    const bool has_digest =
        SegmentedPuller::is_sha256_hex(info.expected_sha256);

    std::vector<PullSource> sources;
    if (options.pull_multi_source && info.total_size > 0 &&
        info.supports_resume && has_digest) {
        std::vector<std::string> urls;
        if (auto provider = pull_source_provider_snapshot()) {
            try { urls = provider(info.expected_sha256); }
            catch (...) { urls.clear(); }
        }
        sources = SegmentedPuller::aggregate_sources(parameters.url, urls);
    }

    const auto plan = TransferPlanner::plan({
        options.pull_multi_source, info.total_size > 0,
        info.supports_resume, has_digest,
        sources.empty() ? 1U : sources.size(), options.resume_enabled,
        static_cast<std::uint64_t>(info.total_size),
        static_cast<std::uint64_t>(options.min_segment_size),
        options.max_connections, 8U * 1024U * 1024U});

    const char* planned_mode = "stream";
    switch (plan.execution) {
    case TransferExecution::SingleStream: break;
    case TransferExecution::SingleSourceRanges: planned_mode = "ranges"; break;
    case TransferExecution::MultiSourcePickOne: planned_mode = "pick-one"; break;
    case TransferExecution::MultiSourceShards: planned_mode = "shards"; break;
    }
    FALCON_LOG_INFO_STREAM("HTTP plan task=" << planned.task.task_id
                          << " mode=" << planned_mode
                          << " reason=" << static_cast<int>(plan.reason));

    if (plan.execution == TransferExecution::MultiSourcePickOne ||
        plan.execution == TransferExecution::MultiSourceShards)
        return std::make_unique<HttpP2spTransferSession>(
            std::move(planned), std::move(sources));
    if (plan.execution == TransferExecution::SingleSourceRanges)
        return std::make_unique<HttpRangeTransferSession>(std::move(planned));
    // A multi-source request may safely degrade to the original URL as a
    // native stream when discovery, digest, size, or Range support is missing.
    if (options.pull_multi_source || (metadata_probed &&
        (info.total_size == 0 || !info.supports_resume)))
        return std::make_unique<HttpStreamTransferSession>(std::move(planned));
    // Keep the existing checkpoint implementation behind the session
    // boundary until its internals are migrated to TransferWriteBarrier.
    // Only fall back to the legacy session when the request actually needs
    // checkpoint/resume or multi-connection behaviour the native stream
    // does not yet provide.  Single-stream requests with resume disabled
    // must stay on the native path so they emit Verification and
    // OutputReady/Completed events directly.
    if (options.max_connections > 1 || options.resume_enabled) {
        if (legacy_handler)
            return std::make_unique<HttpLegacyTransferSession>(*legacy_handler,
                                                                std::move(planned));
        return {};
    }
    return std::make_unique<HttpStreamTransferSession>(std::move(planned));
}

}  // namespace
#endif

class HttpHandler::Impl {
public:
    Impl() {
#ifdef FALCON_USE_CURL
        curl_global_init(CURL_GLOBAL_DEFAULT);
#endif
    }

    ~Impl() {
#ifdef FALCON_USE_CURL
        curl_global_cleanup();
#endif
    }

    [[nodiscard]] bool can_handle(const std::string& url) const {
        std::string scheme = get_scheme(url);
        return scheme == "http" || scheme == "https";
    }

    [[nodiscard]] FileInfo get_file_info(const std::string& url,
                                          const DownloadOptions& options,
                                          bool allow_unsupported_head = false) {
        if (!can_handle(url)) {
            throw NetworkException("Invalid URL: " + url);
        }

        FileInfo info;
        info.url = url;

#ifdef FALCON_USE_CURL
        // 注入命中时短路真实调用，避免已创建句柄在 throw 路径泄漏
        CURL* curl = falcon::detail::inject_failure(
                         falcon::detail::InjectPoint::CurlEasyInit)
                         ? nullptr
                         : curl_easy_init();
        if (!curl) {
            throw NetworkException("Failed to initialize CURL");
        }

        HeaderData header_data;

        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);  // HEAD request
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_callback);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &header_data);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(options.timeout_seconds));
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
        CurlHeaderList header_list;
        CurlAuthStrings auth_strings;
        apply_common_curl_options(curl, options, /*enable_cookie_jar=*/true, header_list, auth_strings);

        CURLcode res = curl_easy_perform(curl);

        if (res != CURLE_OK) {
            curl_easy_cleanup(curl);
            throw NetworkException(std::string("CURL error: ") +
                                   curl_easy_strerror(res));
        }

        long response_code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);

        curl_easy_cleanup(curl);

        if (allow_unsupported_head && (response_code == 405 || response_code == 501)) {
            return info;
        }
        if (response_code >= 400) {
            throw NetworkException("HTTP error: " + std::to_string(response_code));
        }

        info.total_size = header_data.content_length;
        info.content_type = header_data.content_type;
        info.supports_resume = header_data.accept_ranges;
        info.filename = header_data.filename;
        info.etag = header_data.etag;
        info.last_modified_header = header_data.last_modified;

        // Extract filename from URL if not in headers
        if (info.filename.empty()) {
            auto pos = url.rfind('/');
            if (pos != std::string::npos && pos < url.length() - 1) {
                info.filename = url.substr(pos + 1);
                // Remove query string
                auto query_pos = info.filename.find('?');
                if (query_pos != std::string::npos) {
                    info.filename = info.filename.substr(0, query_pos);
                }
            }
            if (info.filename.empty()) {
                info.filename = "download";
            }
        }
#else
        // Fallback without libcurl - just extract filename from URL
        auto pos = url.rfind('/');
        if (pos != std::string::npos && pos < url.length() - 1) {
            info.filename = url.substr(pos + 1);
            auto query_pos = info.filename.find('?');
            if (query_pos != std::string::npos) {
                info.filename = info.filename.substr(0, query_pos);
            }
        }
        if (info.filename.empty()) {
            info.filename = "download";
        }
        info.supports_resume = false;
#endif

        return info;
    }

    void download(DownloadTask::Ptr task, IEventListener* listener) {
#ifdef FALCON_USE_CURL
        const auto& options = task->options();

        // First, get file info to determine if we should use segmented download
        FileInfo info = get_file_info(task->url(), options);

        // Preserve the pre-download hash across the HEAD refresh: hosts that
        // know the whole-file sha256 before download (§6.4 metalink document
        // / sidecar probe tracks) set it on the task's FileInfo before the
        // handler runs; get_file_info builds a fresh HEAD-derived FileInfo
        // and must not lose it (single-source tasks never set the field, so
        // this copy is a no-op for every legacy path).
        if (info.expected_sha256.empty()) {
            const auto& prior = task->file_info();
            if (!prior.expected_sha256.empty()) {
                info.expected_sha256 = prior.expected_sha256;
            }
        }
        task->set_file_info(info);
        if (recover_pending_output(task, info)) return;

        // Multi-source gate (P2SP S3-1, design p2sp-segmented-pull.md §1.1):
        // engage only when the config flag is on AND the task carries a
        // whole-file sha256 known before download (§6.4 tracks: metalink
        // document / sidecar probe — completion-derived is never "known
        // during download") AND the provider seam aggregates the task URL
        // with >= 1 injected source AND the size is known (terminal
        // verification needs it). Anything else — no flag, no hash, empty
        // or failed provider query, single source — falls through to the
        // existing single-source paths byte-identical (§7 zero-regression
        // iron rule).
        std::vector<PullSource> source_pool;
        if (options.pull_multi_source && info.total_size > 0 &&
            info.supports_resume &&
            SegmentedPuller::is_sha256_hex(info.expected_sha256)) {
            std::vector<std::string> provider_urls;
            if (auto provider = pull_source_provider_snapshot()) {
                try {
                    provider_urls = provider(info.expected_sha256);
                } catch (...) {
                    // Discovery is an optimization. A timed-out or failed
                    // provider must leave the task URL available as the
                    // ordinary single-source fallback.
                    provider_urls.clear();
                }
            }
            // Provider failures are swallowed host-side (empty vector, §11
            // degradation); a task URL-only pool (pool.size() < 2) must not
            // enter the multi-source path.
            source_pool = SegmentedPuller::aggregate_sources(task->url(), provider_urls);
        }

        const auto plan = TransferPlanner::plan({
            options.pull_multi_source,
            info.total_size > 0,
            info.supports_resume,
            SegmentedPuller::is_sha256_hex(info.expected_sha256),
            source_pool.empty() ? 1U : source_pool.size(),
            options.resume_enabled,
            static_cast<std::uint64_t>(info.total_size),
            static_cast<std::uint64_t>(options.min_segment_size),
            static_cast<std::size_t>(options.max_connections),
            8U * 1024U * 1024U,
        });

        if (plan.execution == TransferExecution::MultiSourcePickOne ||
            plan.execution == TransferExecution::MultiSourceShards) {
            protocols::SegmentedPuller::Config puller_config;
            if (options.pull_probe_timeout_ms > 0) {
                puller_config.probe_timeout =
                    std::chrono::milliseconds(
                        static_cast<std::int64_t>(options.pull_probe_timeout_ms));
            }
            protocols::SegmentedPuller puller(puller_config);
            puller.download(task, listener, std::move(source_pool));
            return;
        }

        if (plan.execution == TransferExecution::SingleSourceRanges) {
            // Use multi-threaded segmented download
            download_segmented(task, listener, info);
        } else {
            // Use single connection download
            download_single(task, listener, info);
        }

#else
        // Without libcurl, we cannot download
        throw UnsupportedProtocolException(
            "HTTP downloads require libcurl. Please compile with FALCON_USE_CURL=ON");
#endif
    }

    // The whole data-plane region shares one guard: per-method guards let
    // curl-only declarations leak into a no-libcurl build (run 48560954741).
#ifdef FALCON_USE_CURL
    void download_single(DownloadTask::Ptr task, IEventListener* listener, const FileInfo& info) {
        const auto& options = task->options();
        std::string temp_path = task->output_path() + ".falcon.tmp";

        std::string last_error;
        for (std::size_t attempt = 0; attempt <= options.max_retries; ++attempt) {
            // Paused/Cancelled：既有静默收口语义（resume 不复位状态，
            // Paused 下直调 download 静默返回——恢复前置位 Downloading
            // 是 TaskManager 职责）。Completed/Failed：孤儿 attempt
            // 守卫——快速 pause→resume 会排队多个 worker，首个完成的
            // attempt 出成品后其余迟到 worker 若继续跑会整文件重下并
            // 把终态改写。TaskManager::start_task 对终态任务入口拒绝，
            // 故终态下到达这里只可能是孤儿（与分段路径同形状收口）
            const auto attempt_status = task->status();
            if (attempt_status == TaskStatus::Paused ||
                attempt_status == TaskStatus::Cancelled ||
                attempt_status == TaskStatus::Completed ||
                attempt_status == TaskStatus::Failed) {
                return;
            }

            // Check for existing partial download
            Bytes start_offset = 0;
            if (options.resume_enabled) {
                std::ifstream test(temp_path, std::ios::binary | std::ios::ate);
                if (test.is_open()) {
                    start_offset = static_cast<Bytes>(test.tellg());
                    test.close();
                }
            }

            if (start_offset > 0 &&
                !partial_version_matches(temp_path, task->url(), info)) {
                std::error_code reset_ec;
                std::filesystem::resize_file(temp_path, 0, reset_ec);
                if (reset_ec) {
                    throw FileIOException("Failed to reset unverified partial file: " +
                                          temp_path);
                }
                start_offset = 0;
            }
            write_partial_version(temp_path, task->url(), info);

            // A partial file at or beyond the current representation length
            // cannot form a non-empty Range request. Revalidate from byte 0.
            if (start_offset > 0 && info.total_size > 0 &&
                start_offset >= info.total_size) {
                std::error_code reset_ec;
                std::filesystem::resize_file(temp_path, 0, reset_ec);
                if (reset_ec) {
                    throw FileIOException("Failed to reset oversized partial file: " +
                                          temp_path);
                }
                start_offset = 0;
            }

            // Open file for writing
            std::ofstream file;
            if (start_offset > 0) {
                file.open(temp_path, std::ios::binary | std::ios::app);
            } else {
                file.open(temp_path, std::ios::binary | std::ios::trunc);
            }

            if (!file.is_open()) {
                throw FileIOException("Failed to open file: " + temp_path);
            }

            // 注入命中时短路真实调用，避免已创建句柄在 throw 路径泄漏
            CURL* curl =
                falcon::detail::inject_failure(
                    falcon::detail::InjectPoint::CurlEasyInit)
                    ? nullptr
                    : curl_easy_init();
            if (!curl) {
                throw NetworkException("Failed to initialize CURL");
            }

            std::atomic<bool> cancelled{false};
            ProgressData progress_data;
            progress_data.task = task;
            progress_data.listener = listener;
            progress_data.cancelled = &cancelled;
            progress_data.start_offset = start_offset;
            progress_data.last_update = std::chrono::steady_clock::now();
            progress_data.last_bytes = start_offset;

            const auto write_to_file = [&file](const std::uint8_t* data,
                                               std::size_t size) {
                file.write(reinterpret_cast<const char*>(data),
                           static_cast<std::streamsize>(size));
                return file.good();
            };
            http::StreamReader stream_reader(write_to_file);
            std::optional<http::RangeReader> range_reader;
            if (start_offset > 0 && info.total_size > start_offset) {
                range_reader.emplace(
                    http::ByteRange{static_cast<std::uint64_t>(start_offset),
                                    static_cast<std::uint64_t>(info.total_size)},
                    static_cast<std::uint64_t>(info.total_size), write_to_file);
            }

            curl_easy_setopt(curl, CURLOPT_URL, task->url().c_str());
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
                             range_reader ? range_reader_callback
                                          : stream_reader_callback);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA,
                             range_reader ? static_cast<void*>(&*range_reader)
                                          : static_cast<void*>(&stream_reader));
            if (range_reader) {
                curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION,
                                 range_reader_header_callback);
                curl_easy_setopt(curl, CURLOPT_HEADERDATA, &*range_reader);
            }
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
            // 停滞超时（同上）：慢而健康的传输不受总时长惩罚
            if (options.timeout_seconds > 0) {
                curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
                curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME,
                                 static_cast<long>(options.timeout_seconds));
            }
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
            curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_callback);
            curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &progress_data);
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

            CurlHeaderList header_list;
            CurlAuthStrings auth_strings;
            apply_common_curl_options(curl, options, /*enable_cookie_jar=*/true, header_list, auth_strings);

            // Resume support
            bool sent_if_range = false;
            if (start_offset > 0) {
                curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE,
                                 static_cast<curl_off_t>(start_offset));
                // If-Range（RFC 7233 §3.2）：带断点续传时附加强验证器，
                // 资源在传输间隙被变更时服务器应回 200 全量而非 206——
                // 客户端据此重启而非把新内容拼接在旧前缀上（静默污染）。
                // 断点已先通过 sidecar 的内容版本比较，因此当前强 ETag
                // 与旧字节一致，可用 If-Range 同时保护 HEAD 到 GET 间的
                // 版本变化。缺失强验证器时再用 Last-Modified / 文件时间。
                std::string validator;
                if (is_strong_etag(info.etag)) {
                    validator = info.etag;
                } else if (!info.last_modified_header.empty()) {
                    validator = info.last_modified_header;
                } else {
                    validator = http_date_from_last_write_time(temp_path);
                }
                if (!validator.empty()) {
                    const std::string if_range = "If-Range: " + validator;
                    header_list.list = curl_slist_append(header_list.list,
                                                         if_range.c_str());
                    if (header_list.list) {
                        curl_easy_setopt(curl, CURLOPT_HTTPHEADER,
                                         header_list.list);
                        sent_if_range = true;
                    }
                }
            }

            // Speed limit：listener 查询优先（综合引擎全局/任务限速），
            // handler 独立使用（无 listener）时回落任务自身限制
            BytesPerSecond effective_limit = options.speed_limit;
            if (listener) {
                effective_limit = listener->query_speed_limit(task->id());
            }
            progress_data.curl = curl;
            progress_data.applied_limit = effective_limit;
            if (effective_limit > 0) {
                curl_easy_setopt(curl, CURLOPT_MAX_RECV_SPEED_LARGE,
                                 static_cast<curl_off_t>(effective_limit));
            }

            CURLcode res = curl_easy_perform(curl);

            file.close();
            const bool file_close_failed = !file;

            const bool transfer_cancelled =
                task->status() == TaskStatus::Paused ||
                task->status() == TaskStatus::Cancelled ||
                res == CURLE_ABORTED_BY_CALLBACK;
            const bool stream_finished = !range_reader && res == CURLE_OK
                ? stream_reader.finish() : false;
            const bool range_finished = range_reader && !transfer_cancelled
                ? range_reader->finish() : false;
            const auto status_after_transfer = task->status();
            if (stream_reader.cancelled() || transfer_cancelled ||
                status_after_transfer == TaskStatus::Paused ||
                status_after_transfer == TaskStatus::Cancelled ||
                res == CURLE_ABORTED_BY_CALLBACK) {
                curl_easy_cleanup(curl);
                return;
            }
            if (stream_reader.failed() ||
                (range_reader && range_reader->failure() ==
                                     http::RangeReadFailure::SinkFailure)) {
                curl_easy_cleanup(curl);
                throw FileIOException("Failed to write HTTP response stream: " +
                                      temp_path);
            }
            if (file_close_failed) {
                curl_easy_cleanup(curl);
                throw FileIOException("Failed to flush HTTP response stream: " +
                                      temp_path);
            }
            if (!range_reader && res == CURLE_OK && !stream_finished) {
                curl_easy_cleanup(curl);
                throw NetworkException("HTTP response stream did not reach EOF");
            }

            if (res != CURLE_OK) {
                last_error = curl_easy_strerror(res);
                // If-Range 已附带且 curl 报 RANGE_ERROR：续传被拒的
                // 典型形态是资源已变更（If-Range 不匹配 → 200 全量 +
                // RESUME_FROM 冲突）。断点数据属于旧内容，绝不接续
                // ——清空临时文件，下次尝试走全新下载（成品 = 新资源）
                if (res == CURLE_RANGE_ERROR && sent_if_range) {
                    std::error_code resize_ec;
                    std::filesystem::resize_file(temp_path, 0, resize_ec);
                }
                curl_easy_cleanup(curl);
            } else {
                long response_code = 0;
                curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);
                curl_off_t response_size = -1;
                curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T,
                                  &response_size);
                curl_easy_cleanup(curl);

                if (response_code >= 400) {
                    last_error = "HTTP error: " + std::to_string(response_code);
                    if (response_code < 500) {
                        throw NetworkException(last_error);
                    }
                } else if (range_reader && !range_finished) {
                    last_error = "Server returned an invalid or incomplete Range response";
                    if (range_reader->failure() !=
                        http::RangeReadFailure::BodyLengthMismatch) {
                        std::error_code resize_ec;
                        std::filesystem::resize_file(temp_path, 0, resize_ec);
                        if (resize_ec) {
                            throw FileIOException(
                                "Failed to reset temp file after invalid Range response: " +
                                temp_path);
                        }
                    }
                } else if (start_offset > 0 && response_code != 206) {
                    // 续传请求被以 200 应答（Range 被忽略，服务器把整个
                    // 文件传回）：追加进临时文件即静默损坏——清空临时
                    // 文件从头重下（下次尝试自然走完整下载路径），一次
                    // 有界的浪费尝试优于损坏的成品
                    last_error =
                        "Server ignored Range request (200 instead of 206)";
                    std::error_code resize_ec;
                    std::filesystem::resize_file(temp_path, 0, resize_ec);
                    if (resize_ec) {
                        throw FileIOException(
                            "Failed to reset temp file after ignored Range: " +
                            temp_path);
                    }
                } else {
                    // The HEAD probe can become stale before GET (including
                    // an If-Range restart after the representation changes).
                    // For a clean full 200 response, trust that response's
                    // Content-Length when present.
                    const auto transferred_size = task->total_bytes();
                    const auto expected_size = start_offset == 0 &&
                            response_code == 200 && response_size >= 0
                        ? std::optional<std::uint64_t>(
                              static_cast<std::uint64_t>(response_size))
                        : transferred_size > 0
                        ? std::optional<std::uint64_t>(transferred_size)
                        : (info.total_size > 0
                            ? std::optional<std::uint64_t>(info.total_size)
                            : std::nullopt);
                    const auto integrity = verify_download_integrity(
                        task, temp_path, expected_size, info.expected_sha256,
                        HashAlgorithm::SHA256);
                    if (!integrity.complete ||
                        (integrity.digest_expected && !integrity.verified)) {
                        std::error_code integrity_ec;
                        std::filesystem::remove(temp_path, integrity_ec);
                        std::filesystem::remove(temp_path + ".version", integrity_ec);
                        throw DownloadFailedException(
                            "Download integrity check failed: " + integrity.error);
                    }

                    // Move temp file to final destination。Windows 杀毒/
                    // 索引对刚写完文件的瞬时句柄占用值得重试而不是直接
                    // 判失败（数据已完整落盘）
                    std::string publish_error;
                    if (!OutputCommitter::commit(temp_path, task->output_path(),
                                                 &publish_error)) {
                        throw FileIOException(
                            "Failed to move downloaded file to destination: " +
                            publish_error);
                    }
                    std::error_code version_ec;
                    std::filesystem::remove(temp_path + ".version", version_ec);
                    // 终态进度记账：快速下载全程落在进度回调 200ms 节流
                    // 窗外时 update_progress 一次都没触发过——按成品尺寸
                    // 补记，避免"已完成 0%"的假进度（终态更新穿透节流）。
                    // 未知总长（EOF/chunked 定界）跳过：total 未报告过就
                    // 不发明一个（downloaded 由写回调即时记账，本就准确）
                    std::error_code size_ec;
                    const auto final_size =
                        std::filesystem::file_size(task->output_path(), size_ec);
                    if (!size_ec && task->total_bytes() > 0) {
                        task->update_progress(final_size, task->total_bytes(), 0);
                    }
                    task->set_status(TaskStatus::Completed);
                    (void)OutputCommitter::complete(task->output_path());
                    return;
                }
            }

            if (attempt >= options.max_retries) {
                throw NetworkException(last_error.empty() ? "Download failed" : last_error);
            }

            if (task->status() == TaskStatus::Paused || task->status() == TaskStatus::Cancelled) {
                return;
            }

            if (options.retry_delay_seconds > 0) {
                std::size_t backoff = options.retry_delay_seconds;
                backoff *= (std::size_t{1} << attempt);
                std::this_thread::sleep_for(std::chrono::seconds(backoff));
            }
        }

#endif  // FALCON_USE_CURL
    }

    void download_segmented(DownloadTask::Ptr task, IEventListener* listener, const FileInfo& info) {
#ifdef FALCON_USE_CURL
        const auto& options = task->options();
        TransferBudgetContext transfer_budgets;
        if (listener) transfer_budgets = listener->query_transfer_budgets(task->id());
        const TransferBudgetContext* budget_context =
            (transfer_budgets.flow_budget || transfer_budgets.pending_write_budget ||
             transfer_budgets.bandwidth_budget) ? &transfer_budgets : nullptr;

        // Configure segment downloader
        SegmentConfig seg_config;
        seg_config.num_connections = options.max_connections;
        seg_config.min_segment_size = options.min_segment_size;
        seg_config.min_file_size = options.min_segment_size;
        seg_config.timeout_seconds = options.timeout_seconds;
        seg_config.max_retries = options.max_retries;
        seg_config.retry_delay_ms = options.retry_delay_seconds * 1000;
        seg_config.adaptive_sizing = options.adaptive_segment_sizing;

        // 段下载限速：把任务限速（综合引擎全局/任务限制）均摊到各连接。
        // 段是短生命周期连接，启动时静态分摊即可（download_segment_curl
        // 消费 options.speed_limit）
        DownloadOptions seg_options = options;
        if (listener) {
            const BytesPerSecond task_limit =
                listener->query_speed_limit(task->id());
            if (task_limit > 0) {
                const std::size_t conns =
                    std::max<std::size_t>(1, options.max_connections);
                seg_options.speed_limit = task_limit / conns;
            }
        }

        const std::string segmented_temp = task->output_path() + ".falcon.tmp";

        // Keep the merged output in the reserved temp path until the common
        // integrity gate succeeds; invalid content must never appear at the
        // user-visible destination.
        auto downloader = std::make_shared<SegmentDownloader>(
            task,
            task->url(),
            task->output_path(),
            seg_config,
            segmented_temp
        );

        downloader->set_event_listener(listener);

        if (!partial_version_matches(segmented_temp, task->url(), info)) {
            clear_segment_artifacts(task->output_path(), segmented_temp);
        }
        write_partial_version(segmented_temp, task->url(), info);

        // Register for external cancellation (pause/cancel)
        //
        // 注册前有界等待同 id 旧实例退出：pause→resume 抢跑竞态下，
        // 旧 attempt 的 worker 尚未 join 完成时新 attempt 已启动——
        // 两者会并行写同一段文件（同 offset 同内容，损坏风险低但
        // 并存）。以表内条目消失为旧实例收口信号，5s 上限（旧实例
        // 的 abort 汇合是亚秒级，超限放行——宁可少量并存也不阻塞）
        {
            int stale_wait_ms = 0;
            for (;;) {
                std::shared_ptr<SegmentDownloader> stale;
                {
                    std::lock_guard<std::mutex> lock(downloads_mutex_);
                    auto it = active_segmented_downloads_.find(task->id());
                    if (it == active_segmented_downloads_.end()) {
                        active_segmented_downloads_[task->id()] = downloader;
                        break;
                    }
                    stale = it->second;
                }
                if (++stale_wait_ms > 500) {  // 500 × 10ms = 5s 上限
                    std::lock_guard<std::mutex> lock(downloads_mutex_);
                    active_segmented_downloads_[task->id()] = downloader;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                (void)stale;
            }
        }
        // 只擦自己注册的条目（指针比较）：pause 后本尝试返回、resume
        // 建立的新 attempt 已按同 id 重登记，迟到的旧 attempt 无条件
        // erase(id) 会把新条目抹掉——之后的 pause/cancel 找不到
        // downloader，段连接失去中止通道。owned 引用同时把 downloader
        // 析构推迟到 guard 成员析构（erase 的锁已释放）
        struct EraseGuard {
            std::mutex* m;
            std::unordered_map<TaskId, std::shared_ptr<SegmentDownloader>>* map;
            TaskId id;
            std::shared_ptr<SegmentDownloader> owned;
            ~EraseGuard() {
                if (!m || !map) return;
                std::lock_guard<std::mutex> lock(*m);
                auto it = map->find(id);
                if (it != map->end() && it->second == owned) {
                    map->erase(it);
                }
            }
        } erase_guard{&downloads_mutex_, &active_segmented_downloads_, task->id(), downloader};

        // 等待旧实例退出期间任务可能已被再次暂停/取消（彼时表内无本
        // 实例条目，pause/cancel 转发不到），也可能已由其他 attempt
        // 完成——快速 pause→resume 会排队多个 worker，首个完成的
        // attempt 出成品后其余 attempt 是孤儿，继续跑会整文件重下并
        // 把已完成任务改写成 Failed。start 前复查终态：孤儿 attempt
        // 见到的任务必然已终态（TaskManager::start_task 对活动/终态
        // 任务拒绝入队，Pending/Preparing/Downloading 均不可能是孤
        // 儿形态；直调 handler 的测试路径任务恒 Pending，同放行）
        {
            const auto st = task->status();
            if (st == TaskStatus::Paused || st == TaskStatus::Cancelled ||
                st == TaskStatus::Completed || st == TaskStatus::Failed) {
                return;
            }
        }

        // Start segmented download
        // If-Range 验证器捕获（强 ETag 优先，缺失回落 Last-Modified）：
        // 段下载的多条连接可能跨越传输间隙，全部段请求绑定同一内容
        // 代际（见 download_segment_curl 的 206-required 门禁）；旧段在
        // 启动前已按 sidecar 版本核对，因此同一验证器可用于续传段。
        const std::string if_range_validator =
            is_strong_etag(info.etag) ? info.etag : info.last_modified_header;
        bool success = downloader->start([&](const std::string& url,
                                             Bytes start,
                                             Bytes end,
                                             const std::string& output_path,
                                             std::atomic<bool>& cancelled,
                                             std::atomic<Bytes>& live_progress) -> bool {
            return download_segment_curl(url, start, end, info.total_size,
                                         output_path, seg_options,
                                         if_range_validator, cancelled,
                                         live_progress, budget_context);
        });

        // 退出归类以 SegmentDownloader 自身的 failed_ 标志为失败权
        // 威——任务状态不可作归类依据：resume 抢跑竞态下旧实例退出
        // 时任务已被并发置回 Downloading（B11「点继续后任务立即
        // Failed」根因：按任务状态归类把正常暂停退出误判为失败）
        if (success) {
            const auto expected_size = info.total_size > 0
                ? std::optional<std::uint64_t>(info.total_size)
                : std::nullopt;
            const auto integrity = verify_download_integrity(
                task, segmented_temp, expected_size, info.expected_sha256,
                HashAlgorithm::SHA256);
            if (!integrity.complete ||
                (integrity.digest_expected && !integrity.verified)) {
                clear_segment_artifacts(task->output_path(), segmented_temp);
                throw DownloadFailedException(
                    "Segmented download integrity check failed: " + integrity.error);
            }
            std::string publish_error;
            if (!OutputCommitter::commit(segmented_temp, task->output_path(),
                                         &publish_error)) {
                throw FileIOException(
                    "Failed to publish segmented download: " + publish_error);
            }
            std::error_code version_ec;
            std::filesystem::remove(segmented_temp + ".version", version_ec);

            // 终态进度记账（同 download_single：传输中的段级进度经
            // live_progress 汇入监控线程的周期 update_progress，但 1s
            // tick 粒度下最后一窗可能落在终态分支——成品尺寸补记消
            // 除尾差；未知总长跳过——total 未报告过就不发明一个）
            std::error_code size_ec;
            const auto final_size =
                std::filesystem::file_size(task->output_path(), size_ec);
            if (!size_ec && task->total_bytes() > 0) {
                task->update_progress(final_size, task->total_bytes(), 0);
            }
            task->set_status(TaskStatus::Completed);
            (void)OutputCommitter::complete(task->output_path());
        } else if (downloader->was_failed()) {
            // 陈旧失败收口守卫（B11 的镜像）：download() 实际运行在
            // TaskManager 的 download_pool_ 线程（worker 仅出队置
            // Downloading 后 submit），pause→resume 可在旧 attempt
            // 尚未收尾时把同 id 任务重新派发——旧 attempt 的失败抛
            // 出会被 worker catch 改写成 Failed，覆盖已被新 attempt
            // 接管（或已回 Pending/终态）的任务；新 attempt 的 start
            // 前终态复查见 Failed 静默返回 → 任务永久 Failed 且无
            // 成品（Windows CI 红面：循环内断言全绿、终态 Failed、
            // 成品缺失）。preserve 标志只在用户暂停路径置位，是本
            // 实例「经历过暂停接管」的机制级信号；段断点已保留，
            // 真正的永久失败由续跑方再次失败并如实上报
            if (downloader->cancel_preserved() || task->is_finished() ||
                task->status() == TaskStatus::Paused) {
                return;
            }
            const auto reason = downloader->failure_message();
            throw FileIOException(reason.empty()
                                      ? "Segmented download failed"
                                      : reason);
        } else {
            // 用户停止（pause/cancel）的正常收口，非失败语义——任务
            // 状态归 pause/resume 调用方所有，此处不触碰
            return;
        }
#endif  // FALCON_USE_CURL
    }

    void pause(DownloadTask::Ptr task) {
        task->set_status(TaskStatus::Paused);

        std::shared_ptr<SegmentDownloader> downloader;
        {
            std::lock_guard<std::mutex> lock(downloads_mutex_);
            auto it = active_segmented_downloads_.find(task->id());
            if (it != active_segmented_downloads_.end()) {
                downloader = it->second;
            }
        }
        if (downloader) {
            // 暂停 = 中止在途连接但保留段断点：preserve 标志先置位，
            // 析构跳过段文件清理，resume 的恢复检测从断点续传（进度
            // 从暂停点接着走）。此前走 cancel()（析构清段文件），
            // resume 只能从 0 重下，且旧 attempt 迟到析构会删掉新
            // attempt 正在写的段文件 → 后续尝试全线失败
            downloader->cancel_preserve_segments();
        }
    }

    void resume(DownloadTask::Ptr task, IEventListener* listener) {
        // Resume is handled by download() checking for existing partial file
        download(task, listener);
    }

    void cancel(DownloadTask::Ptr task) {
        task->set_status(TaskStatus::Cancelled);

        std::shared_ptr<SegmentDownloader> downloader;
        {
            std::lock_guard<std::mutex> lock(downloads_mutex_);
            auto it = active_segmented_downloads_.find(task->id());
            if (it != active_segmented_downloads_.end()) {
                downloader = it->second;
            }
        }
        if (downloader) {
            // 先停在途写（join 返回后段文件不再被写），再清扫
            downloader->cancel();
        }
        // 终局清扫孤儿段文件：暂停后 download() 已返回、EraseGuard
        // 擦掉了 map 条目（preserve=true 的析构又跳过清理）——取消/
        // 删除暂停态任务必须在这里补刀，否则断点文件永久滞留。
        // 条目不存在 ⇒ 该任务没有活跃段下载者，扫描无误删风险
        // （单连接 <output>.falcon.tmp 不匹配段前缀，不在此列）
        sweep_orphan_segment_files(task->output_path());
    }

private:
    std::mutex downloads_mutex_;
    std::unordered_map<TaskId, std::shared_ptr<SegmentDownloader>> active_segmented_downloads_;
};

HttpHandler::HttpHandler() : impl_(std::make_unique<Impl>()) {}

HttpHandler::~HttpHandler() = default;

bool HttpHandler::can_handle(const std::string& url) const {
    return impl_->can_handle(url);
}

FileInfo HttpHandler::get_file_info(const std::string& url,
                                     const DownloadOptions& options) {
    return impl_->get_file_info(url, options);
}

void HttpHandler::download(DownloadTask::Ptr task, IEventListener* listener) {
    impl_->download(task, listener);
}

void HttpHandler::pause(DownloadTask::Ptr task) {
    if (!task) return;  // 与 FtpHandler 同款防御：空任务无操作
    impl_->pause(task);
}

void HttpHandler::resume(DownloadTask::Ptr task, IEventListener* listener) {
    if (!task) return;
    impl_->resume(task, listener);
}

void HttpHandler::cancel(DownloadTask::Ptr task) {
    if (!task) return;
    impl_->cancel(task);
}

std::unique_ptr<TransferSession> HttpHandler::create_session(
    const TransferSessionParameters& parameters) {
#ifdef FALCON_USE_CURL
    auto session_parameters = parameters;
    if (session_parameters.file_info.expected_sha256.empty()) {
        session_parameters.file_info.expected_sha256 =
            session_parameters.options.expected_sha256;
    }
    const auto& options = session_parameters.options;
    const bool needs_range_plan = options.pull_multi_source ||
        (options.resume_enabled && options.max_connections > 1);
    if (needs_range_plan &&
        (session_parameters.file_info.total_size == 0 ||
         !session_parameters.file_info.supports_resume)) {
        return std::make_unique<HttpMetadataPlanningTransferSession>(
            session_parameters,
            [this](const TransferSessionParameters& requested) {
                return impl_->get_file_info(requested.url, requested.options, true);
            },
            [this](const TransferSessionParameters& prepared) {
                return make_http_transfer_session(prepared, this, true);
            });
    }
    return make_http_transfer_session(session_parameters, this);
#else
    (void)parameters;
    return {};
#endif
}

std::unique_ptr<IProtocolHandler> create_http_handler() {
    return std::make_unique<HttpHandler>();
}

} // namespace protocols
} // namespace falcon
