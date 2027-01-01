// FALCON_USE_CURL is PUBLIC on the parent falcon_protocols target, so this
// TU carries the same definition as http_handler_helpers.hpp and the helper
// header below pulls <curl/curl.h> when it is set.
#include "http_handler_helpers.hpp"

#include <falcon/file_hash.hpp>
#include <falcon/output_committer.hpp>
#include <falcon/download_output.hpp>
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
                             const FileInfo& info, std::string& layout_scope) {
    const auto version = strong_content_version(info);
    const auto url_scope = url_scope_fingerprint(url);
    if (version.empty() || info.total_size == 0 || url_scope.empty()) return false;
    std::ifstream in(temp_path + ".version", std::ios::binary);
    std::string saved_scope, saved_version;
    std::uint64_t saved_size = 0;
    if (!(in >> saved_size >> std::quoted(saved_scope) >> std::quoted(saved_version)))
        return false;
    if (saved_size != info.total_size || saved_version != version ||
        (saved_scope != url_scope && (info.resume_scope.empty() || saved_scope != info.resume_scope)))
        return false;
    std::string original;
    if (in >> std::quoted(original)) {
        if (!SegmentedPuller::is_sha256_hex(original)) return false;
        layout_scope = original;
    } else {
        layout_scope = saved_scope;
    }
    return true;
}

void write_partial_version(const std::string& temp_path,
                           const std::string& url,
                           const FileInfo& info, const std::string& layout_scope) {
    const auto version = strong_content_version(info);
    const auto sidecar = temp_path + ".version";
    const auto url_scope = url_scope_fingerprint(url);
    if (version.empty() || info.total_size == 0 || url_scope.empty()) {
        std::error_code ec;
        std::filesystem::remove(sidecar, ec);
        return;
    }
    std::ofstream out(sidecar, std::ios::binary | std::ios::trunc);
    if (out) {
        out << info.total_size << ' ' << std::quoted(url_scope) << ' ' << std::quoted(version);
        if (!layout_scope.empty() && layout_scope != url_scope)
            out << ' ' << std::quoted(layout_scope);
        out << '\n';
    }
}

void clear_segment_artifacts(const std::string& temp_path) {
    std::error_code ec;
    for (const auto& file : {temp_path, temp_path + ".version", temp_path + ".merge"}) {
        if (std::filesystem::is_regular_file(std::filesystem::symlink_status(file, ec)))
            std::filesystem::remove(file, ec);
    }
}

// Legacy sibling .seg* files cannot be attributed to this transfer. Never
// enumerate or unlink them. Only reuse a directory bearing our range manifest.
struct RangeWorkspace {
    std::filesystem::path directory;
    std::string base;

    RangeWorkspace(const std::string& temp, bool create_parent)
        : directory(temp + ".parts"), base((directory / "data").string()) {
        namespace fs = std::filesystem;
        if (create_parent && !directory.parent_path().empty())
            fs::create_directories(directory.parent_path());
        if (fs::create_directory(directory)) return;
        if (!fs::is_directory(fs::symlink_status(directory)))
            throw DownloadFailedException("Invalid HTTP segment directory");
        const auto manifest = base + ".falcon.tmp.segver";
        std::string header;
        if (fs::is_regular_file(fs::symlink_status(manifest))) {
            std::ifstream in(manifest, std::ios::binary);
            std::getline(in, header);
        }
        if (header != "Falcon-Ranges-1")
            throw DownloadFailedException("HTTP segment directory already in use");
    }

    ~RangeWorkspace() {
        std::error_code ec;
        std::filesystem::remove(directory, ec);  // only succeeds when empty
    }
};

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
    std::string scope;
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
        (scope != url_scope_fingerprint(parameters.url) &&
         (parameters.file_info.resume_scope.empty() || scope != parameters.file_info.resume_scope)) ||
        (parameters.file_info.total_size != 0 &&
         parameters.file_info.total_size != record.total) ||
        (is_strong_etag(parameters.file_info.etag) &&
         parameters.file_info.etag != record.etag)) return {};
    record.scope = std::move(scope);
    return record;
}

struct HttpStreamContext {
    const TransferSessionParameters* parameters = nullptr;
    TransferEventEmitter* events = nullptr;
    TransferWriteBarrier* writes = nullptr;
    IDownloadOutput* output = nullptr;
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
        const bool renewed = !parameters_.file_info.resume_scope.empty();
        if (renewed && !resume.prefix)
            throw DownloadFailedException("Renewed URL no longer matches the saved HTTP checkpoint");
        if (!writes.write([&] {
                if (resume.prefix) {
                    if (!renewed) std::filesystem::resize_file(temp_path, resume.prefix);
                    return;
                }
                std::filesystem::remove(checkpoint_path, checkpoint_error);
                if (checkpoint_error) throw FileIOException("Cannot retire HTTP stream checkpoint");
                std::ofstream reset(temp_path, std::ios::binary | std::ios::trunc);
                if (!reset) throw FileIOException("Cannot open HTTP temporary output: " + temp_path);
            })) return;
        // DLC-106d: honour an injected output factory; the default is the
        // on-disk positioned output with resume support.
        auto output = parameters_.output_factory
            ? parameters_.output_factory(temp_path)
            : make_file_output(temp_path);
        // 注入命中时短路真实调用，避免已创建句柄在 throw 路径泄漏
        // （与 get_file_info / download_single 的 CurlEasyInit 注入点同款）
        CURL* curl = falcon::detail::inject_failure(
                         falcon::detail::InjectPoint::CurlEasyInit)
                         ? nullptr
                         : curl_easy_init();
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
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, renewed ? 0L : 1L);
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
            if (incompatible && renewed)
                throw DownloadFailedException("Renewed URL rejected the saved HTTP range; partial data kept");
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
                falcon::detail::visit_publish_test_point(
                    falcon::detail::PublishTestPoint::AfterCommitBeforeTerminalEvent);
                events.emit(TransferEventKind::OutputReady, context.downloaded,
                            parameters_.file_info.total_size, 0, parameters_.output_path);
                events.emit(TransferEventKind::Progress, actual_size, actual_size, 0);
                if (events.emit(TransferEventKind::Completed, actual_size, actual_size))
                    (void)OutputCommitter::complete(parameters_.output_path);
            })) return;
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
        RangeWorkspace workspace(segmented_temp, parameters_.options.create_directory);
        std::string layout_scope;
        const bool renewed = !parameters_.file_info.resume_scope.empty();
        const bool resume = parameters_.options.resume_enabled &&
            partial_version_matches(segmented_temp, parameters_.url, parameters_.file_info, layout_scope);
        if (!resume && renewed)
            throw DownloadFailedException("Renewed URL no longer matches the segment checkpoint");
        if (!resume) {
            clear_segment_artifacts(segmented_temp);
        }
        write_partial_version(segmented_temp, parameters_.url,
                              parameters_.file_info, layout_scope);

        SegmentConfig config;
        config.num_connections = parameters_.options.max_connections;
        config.min_segment_size = parameters_.options.min_segment_size;
        config.min_file_size = parameters_.options.min_segment_size;
        config.timeout_seconds = parameters_.options.timeout_seconds;
        config.max_retries = parameters_.options.max_retries;
        config.retry_delay_ms = parameters_.options.retry_delay_seconds * 1000;
        config.adaptive_sizing = parameters_.options.adaptive_segment_sizing;
        config.require_existing_layout = renewed;
        if (layout_scope.empty()) layout_scope = url_scope_fingerprint(parameters_.url);
        config.resume_version_key = layout_scope + ":" +
                                    strong_content_version(parameters_.file_info);
        SegmentDownloader downloader(
            parameters_.file_info.total_size, resume,
            parameters_.options.create_directory,
            parameters_.url, workspace.base, config,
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
                clear_segment_artifacts(segmented_temp);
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
                if (committed) {
                    falcon::detail::visit_publish_test_point(
                        falcon::detail::PublishTestPoint::AfterCommitBeforeTerminalEvent);
                    std::filesystem::remove(segmented_temp + ".version", ec);
                    events.emit(TransferEventKind::OutputReady, actual_size,
                                actual_size, 0, parameters_.output_path);
                    events.emit(TransferEventKind::Progress, actual_size, actual_size, 0);
                    if (events.emit(TransferEventKind::Completed, actual_size, actual_size))
                        (void)OutputCommitter::complete(parameters_.output_path);
                }
            })) return;
        if (!committed)
            throw FileIOException("Cannot publish HTTP Range output: " + publish_error);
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

std::unique_ptr<TransferSession> make_http_transfer_session(
    const TransferSessionParameters& parameters,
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
        auto provider = parameters.pull_source_provider
            ? parameters.pull_source_provider
            : pull_source_provider_snapshot();
        if (provider) {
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
    // All ordinary single-source transfers use the native stream session.
    // Range and multi-source plans have already returned above.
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
                                          bool allow_unsupported_head = false,
                                          bool follow_redirects = true) {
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
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, follow_redirects ? 1L : 0L);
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

        if (!follow_redirects && (response_code < 200 || response_code >= 300))
            throw NetworkException("HTTP metadata probe failed");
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

};

RefreshPlan HttpHandler::validate_replacement(
    const std::string& previous_url, const std::string& replacement_url,
    const std::string& output_path, const DownloadOptions& options,
    const std::string& confirmed_sha256, const std::string& previous_scope) {
    RefreshPlan plan;
#ifdef FALCON_USE_CURL
    auto reject = [&](RefreshStatus status) {
        plan.status = status;
        return plan;
    };
    // Identical validators on unrelated hosts are not proof of identical
    // content. An ETag alone can only renew a signed query on the same path.
    const auto bare_path = [](const std::string& url) {
        return url.substr(0, url.find_first_of("?#"));
    };
    const auto valid_url = [](const std::string& url) {
        const auto first = url.find("://");
        if (first == std::string::npos || url.size() > 16384 ||
            std::any_of(url.begin(), url.end(), [](unsigned char c) {
                return c <= 32 || c == 127 || c == '\\';
            })) return false;
        const auto authority = url.substr(first + 3, url.find_first_of("/?#", first + 3) - first - 3);
        return !authority.empty() && authority.find('@') == std::string::npos;
    };
    if (!can_handle(replacement_url) || !valid_url(replacement_url))
        return reject(RefreshStatus::InvalidUrl);
    const auto& expected = options.expected_sha256;
    if (!confirmed_sha256.empty() && !expected.empty() && confirmed_sha256 != expected)
        return reject(RefreshStatus::ContentChanged);
    const bool digest = SegmentedPuller::is_sha256_hex(expected) && confirmed_sha256 == expected;
    if (!digest && bare_path(previous_url) != bare_path(replacement_url))
        return reject(RefreshStatus::IdentityUnknown);

    const auto temp = output_path + ".falcon.tmp";
    const auto regular = [](const std::string& path) {
        std::error_code ec;
        return std::filesystem::is_regular_file(std::filesystem::symlink_status(path, ec));
    };
    const auto old_key = url_scope_fingerprint(previous_url);
    if (old_key.empty()) return reject(RefreshStatus::IdentityUnknown);
    Bytes saved_length = 0;
    std::string saved_etag;
    std::string scope;
    if (regular(temp) && regular(temp + ".stream-checkpoint")) {
        TransferSessionParameters original;
        original.url = previous_url;
        original.file_info.resume_scope = previous_scope;
        original.options = options;
        const auto checkpoint = read_http_stream_checkpoint(temp, original);
        if (!checkpoint.prefix) return reject(RefreshStatus::NoCheckpoint);
        saved_length = checkpoint.total;
        saved_etag = checkpoint.etag;
        scope = checkpoint.scope;
        plan.stream = true;
    } else if (regular(temp + ".version") && options.max_connections > 1) {
        const auto directory = temp + ".parts";
        std::error_code ec;
        if (!std::filesystem::is_directory(std::filesystem::symlink_status(directory, ec)))
            return reject(RefreshStatus::NoCheckpoint);
        const auto base = (std::filesystem::path(directory) / "data.falcon.tmp").string();
        if (!regular(base + ".segver")) return reject(RefreshStatus::NoCheckpoint);
        std::ifstream sidecar(temp + ".version", std::ios::binary);
        std::string version, manifest_scope;
        if (!(sidecar >> saved_length >> std::quoted(scope) >> std::quoted(version))
            || !saved_length || scope != old_key) return reject(RefreshStatus::NoCheckpoint);
        if (sidecar >> std::quoted(manifest_scope)) {
            if (!SegmentedPuller::is_sha256_hex(manifest_scope)) return reject(RefreshStatus::NoCheckpoint);
            scope = manifest_scope;
        }
        if (version.rfind("etag:", 0) == 0 && is_strong_etag(version.substr(5))) {
            saved_etag = version.substr(5);
        } else if (!digest || version != "sha256:" + expected) {
            return reject(RefreshStatus::IdentityUnknown);
        }
        std::ifstream manifest(base + ".segver", std::ios::binary);
        std::string header, key;
        if (!std::getline(manifest, header) || !std::getline(manifest, key)
            || header != "Falcon-Ranges-1" || key != scope + ":" + version)
            return reject(RefreshStatus::NoCheckpoint);
    } else {
        return reject(RefreshStatus::NoCheckpoint);
    }

    try {
        plan.info = impl_->get_file_info(replacement_url, options, false, false);
    } catch (const std::exception&) {
        return reject(RefreshStatus::ProbeFailed);
    }
    if (!plan.info.supports_resume) return reject(RefreshStatus::RangeUnavailable);
    if (!plan.info.total_size) return reject(RefreshStatus::IdentityUnknown);
    if (plan.info.total_size != saved_length) return reject(RefreshStatus::ContentChanged);
    if (!saved_etag.empty()) {
        if (!is_strong_etag(plan.info.etag)) return reject(RefreshStatus::IdentityUnknown);
        if (plan.info.etag != saved_etag) return reject(RefreshStatus::ContentChanged);
    }
    plan.info.expected_sha256 = expected;
    plan.info.resume_scope = plan.stream ? scope : old_key;
    plan.status = RefreshStatus::Validated;
#else
    (void)previous_url;
    (void)replacement_url;
    (void)output_path;
    (void)options;
    (void)confirmed_sha256;
    (void)previous_scope;
#endif
    return plan;
}

HttpHandler::HttpHandler() : impl_(std::make_unique<Impl>()) {}

HttpHandler::~HttpHandler() = default;

bool HttpHandler::can_handle(const std::string& url) const {
    return impl_->can_handle(url);
}

FileInfo HttpHandler::get_file_info(const std::string& url,
                                     const DownloadOptions& options) {
    return impl_->get_file_info(url, options);
}

// DLC-102c：旧执行体已删除（见头文件注释）。状态置位语义保留（与旧
// Impl::pause/cancel 相同）——TaskManager::pause_task → task->pause() 会
// 走到这里，原生会话的 cancelled 谓词观察状态后自行收口在途连接/段；
// 段清扫与断点保留由原生会话执行期的 partial_version 校验把关。
// download 入口无任何生产调用方（metalink/wrapper 均经 provider 委托），
// 残留调用立即显式失败，绝不静默走旧路径。
void HttpHandler::download(DownloadTask::Ptr, IEventListener*) {
    throw UnsupportedProtocolException(
        "HTTP legacy download entry removed; use create_session");
}

void HttpHandler::pause(DownloadTask::Ptr task) {
    if (!task) return;  // 与旧入口同款防御：空任务无操作
    task->set_status(TaskStatus::Paused);
}

void HttpHandler::resume(DownloadTask::Ptr, IEventListener*) {
    // 会话是 attempt 作用域：恢复由 TaskManager::resume_task →
    // start_task 重新调度新代次（DownloadTask::resume 对 provider 也
    // 返回 false），本覆盖不再有转发目标
}

void HttpHandler::cancel(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Cancelled);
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
                return make_http_transfer_session(prepared, true);
            });
    }
    return make_http_transfer_session(session_parameters);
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
