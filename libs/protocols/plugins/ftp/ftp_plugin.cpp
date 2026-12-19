/**
 * @file ftp_plugin.cpp
 * @brief FTP/FTPS protocol handler (libcurl)
 * @author Falcon Team
 * @date 2025-12-26
 */

#include "ftp_handler.hpp"
#include <falcon/detail/injection.hpp>

#include <falcon/protocols/fs_rename.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/logger.hpp>
#include <falcon/output_committer.hpp>

// Without libcurl the handler still exists as a stub that refuses to
// download, so create_ftp_handler() stays defined: the object library
// falcon_builtin_protocol_handlers always calls it when FALCON_ENABLE_FTP_PLUGIN
// is set, whatever the curl outcome.
#ifdef FALCON_USE_CURL
#include <curl/curl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

namespace falcon::protocols {
namespace {

struct ProgressData {
    DownloadTask::Ptr task;
    IEventListener* listener = nullptr;
    Bytes start_offset = 0;
    std::chrono::steady_clock::time_point last_update = std::chrono::steady_clock::now();
    Bytes last_bytes = 0;
};

static size_t write_callback(void* contents, size_t size, size_t nmemb, void* userp) {
    auto* file = static_cast<std::ofstream*>(userp);
    if (!file || !file->is_open()) {
        return 0;
    }
    const size_t total = size * nmemb;
    file->write(static_cast<const char*>(contents), static_cast<std::streamsize>(total));
    return total;
}

static int progress_callback(void* clientp,
                             curl_off_t dltotal,
                             curl_off_t dlnow,
                             curl_off_t /*ultotal*/,
                             curl_off_t /*ulnow*/) {
    auto* data = static_cast<ProgressData*>(clientp);
    if (!data || !data->task) return 0;

    TaskStatus status = data->task->status();
    if (status == TaskStatus::Paused || status == TaskStatus::Cancelled) {
        return 1;
    }

    auto now = std::chrono::steady_clock::now();
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - data->last_update);
    if (elapsed.count() < 200) {
        return 0;
    }

    Bytes downloaded = data->start_offset + static_cast<Bytes>(dlnow);
    Bytes total = dltotal > 0 ? (data->start_offset + static_cast<Bytes>(dltotal)) : 0;
    Bytes diff = downloaded - data->last_bytes;

    BytesPerSecond speed = 0;
    if (elapsed.count() > 0) {
        speed = static_cast<BytesPerSecond>(diff * 1000 / static_cast<Bytes>(elapsed.count()));
    }

    data->task->update_progress(downloaded, total, speed);
    data->last_update = now;
    data->last_bytes = downloaded;

    return 0;
}

// transfer = true: download data plane uses stall watchdog semantics (aria2 --timeout):
// only aborts when speed stays below 1 B/s for timeout_seconds, slow-but-healthy downloads
// are not killed by total-duration cap; ==0 means no watchdog pair is set (watchdog off).
// transfer = false: probe (SIZE query) keeps total cap semantics (probe should complete within seconds).
static void apply_common_curl_options(CURL* curl, const DownloadOptions& options, bool transfer) {
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    if (transfer) {
        if (options.timeout_seconds > 0) {
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME,
                             static_cast<long>(options.timeout_seconds));
        }
    } else {
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(options.timeout_seconds));
    }

    if (!options.proxy.empty()) {
        curl_easy_setopt(curl, CURLOPT_PROXY, options.proxy.c_str());
    }

    if (!options.proxy_username.empty()) {
        std::string proxy_userpwd = options.proxy_username + ":" + options.proxy_password;
        curl_easy_setopt(curl, CURLOPT_PROXYUSERPWD, proxy_userpwd.c_str());
        curl_easy_setopt(curl, CURLOPT_PROXYAUTH, CURLAUTH_ANY);
    }

    if (!options.verify_ssl) {
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    }

    if (options.speed_limit > 0) {
        curl_easy_setopt(curl, CURLOPT_MAX_RECV_SPEED_LARGE,
                         static_cast<curl_off_t>(options.speed_limit));
    }
}

} // namespace

namespace {

struct FtpSessionContext {
    const TransferSessionParameters* parameters = nullptr;
    BandwidthBudget* task_bandwidth_budget = nullptr;
    TransferEventEmitter* events = nullptr;
    TransferWriteBarrier* writes = nullptr;
    const std::function<bool()>* cancelled = nullptr;
    std::ofstream* file = nullptr;
    Bytes start_offset = 0;
    Bytes received = 0;
    Bytes last_reported = 0;
    std::chrono::steady_clock::time_point last_update =
        std::chrono::steady_clock::now();
    std::string error;
};

std::string ftp_origin(const std::string& url) {
    const auto scheme_end = url.find("://");
    if (scheme_end == std::string::npos) return url;
    const auto authority_end = url.find_first_of("/?#", scheme_end + 3);
    return url.substr(0, authority_end == std::string::npos
                           ? std::string::npos
                           : authority_end);
}

BytesPerSecond ftp_effective_rate_limit(
    const TransferSessionParameters& parameters) {
    const auto task_limit = current_rate_limit(parameters);
    const BytesPerSecond option_limit = parameters.options.speed_limit;
    return task_limit == 0 ? option_limit
        : option_limit == 0 ? task_limit : (std::min)(task_limit, option_limit);
}

bool charge_task_rate(FtpSessionContext& context, Bytes bytes) {
    if (!context.task_bandwidth_budget || bytes == 0) return true;
    auto remaining = bytes;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    const auto charge_cap = (std::min)(context.task_bandwidth_budget->burst(),
                                       Bytes{64 * 1024});
    while (remaining > 0) {
        const auto amount = charge_cap == 0 ? remaining
                                            : (std::min)(remaining, charge_cap);
        for (;;) {
            if ((*context.cancelled)()) return false;
            context.task_bandwidth_budget->set_rate(
                ftp_effective_rate_limit(*context.parameters));
            if (context.task_bandwidth_budget->try_consume(amount)) break;
            if (std::chrono::steady_clock::now() >= deadline) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        remaining -= amount;
    }
    return true;
}

size_t ftp_session_write(char* data, size_t size, size_t count, void* opaque) {
    auto& context = *static_cast<FtpSessionContext*>(opaque);
    const auto total = size * count;
    if (!context.parameters || !context.file || !context.writes ||
        !context.cancelled || (*context.cancelled)()) return 0;

    try {
        std::size_t offset = 0;
        while (offset < total) {
            if ((*context.cancelled)()) return 0;
            auto amount = total - offset;
            std::optional<PendingWriteBudget::Reservation> reservation;
            if (context.parameters->write_buffer_budget) {
                const auto cap = context.parameters->write_buffer_budget->limit_bytes();
                amount = (std::min)(amount, (std::max<std::size_t>)(1, cap));
                reservation = context.parameters->write_buffer_budget->reserve(
                    amount, std::chrono::seconds(30), *context.cancelled);
                if (!reservation) {
                    if (!(*context.cancelled)()) {
                        context.error = "Timed out waiting for FTP write-buffer capacity";
                    }
                    return 0;
                }
            }
            if (!charge_task_rate(context, static_cast<Bytes>(amount))) {
                if (!(*context.cancelled)()) {
                    context.error = "Timed out waiting for FTP task rate limit";
                }
                return 0;
            }
            if (context.parameters->bandwidth_budget &&
                !context.parameters->bandwidth_budget->consume(
                    static_cast<Bytes>(amount), std::chrono::seconds(30),
                    *context.cancelled)) {
                if (!(*context.cancelled)()) {
                    context.error = "Timed out waiting for FTP bandwidth budget";
                }
                return 0;
            }

            bool written = false;
            const bool accepted = context.writes->write([&] {
                context.file->write(data + offset,
                                    static_cast<std::streamsize>(amount));
                written = static_cast<bool>(*context.file);
            });
            if (!accepted) return 0;
            if (!written) {
                context.error = "Unable to write FTP transfer data";
                return 0;
            }
            offset += amount;
            context.received += static_cast<Bytes>(amount);
        }
    } catch (const std::exception& exception) {
        context.error = exception.what();
        return 0;
    }
    return total;
}

int ftp_session_progress(void* opaque, curl_off_t total, curl_off_t now,
                         curl_off_t, curl_off_t) {
    auto& context = *static_cast<FtpSessionContext*>(opaque);
    if (!context.cancelled || (*context.cancelled)()) return 1;

    const auto current = context.start_offset +
                         static_cast<Bytes>(std::max<curl_off_t>(0, now));
    const auto current_time = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        current_time - context.last_update);
    if (elapsed.count() >= 100) {
        const auto speed = elapsed.count() > 0 && current >= context.last_reported
            ? static_cast<BytesPerSecond>(
                  (current - context.last_reported) * 1000 /
                  static_cast<Bytes>(elapsed.count()))
            : 0;
        context.events->emit(TransferEventKind::Progress, current,
            total > 0 ? context.start_offset + static_cast<Bytes>(total) : 0,
            speed);
        context.last_update = current_time;
        context.last_reported = current;
    }
    return 0;
}

class FtpTransferSession final : public TransferSession {
public:
    explicit FtpTransferSession(TransferSessionParameters parameters)
        : parameters_(std::move(parameters)) {}

    const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    Capabilities capabilities() const noexcept override {
        return {static_cast<bool>(parameters_.flow_budget), true,
                static_cast<bool>(parameters_.write_buffer_budget)};
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        if (cancelled()) return;
        const auto task_key = parameters_.task.node_id + ":" +
                              std::to_string(parameters_.task.task_id);
        std::optional<DataFlowBudget::Lease> flow;
        if (parameters_.flow_budget) {
            flow = parameters_.flow_budget->acquire(
                task_key, ftp_origin(parameters_.url), std::chrono::seconds(30), cancelled,
                parameters_.flow_weight);
            if (!flow) {
                if (cancelled()) return;
                throw std::runtime_error("Timed out waiting for FTP data-flow slot");
            }
        }

        const auto temp_path = parameters_.output_path + ".falcon.tmp";
        BandwidthBudget task_bandwidth_budget(
            ftp_effective_rate_limit(parameters_), 1024 * 1024);
        Bytes start_offset = 0;
        Bytes received = 0;
        curl_off_t content_length = -1;
        std::string last_error;
        const auto& options = parameters_.options;
        for (std::size_t attempt = 0; attempt <= options.max_retries; ++attempt) {
            if (cancelled() || writes.closed()) return;
            start_offset = 0;
            if (options.resume_enabled) {
                std::ifstream existing(temp_path, std::ios::binary | std::ios::ate);
                if (existing) start_offset = static_cast<Bytes>(existing.tellg());
            }
            std::ofstream file;
            file.open(temp_path, options.resume_enabled && start_offset > 0
                    ? std::ios::binary | std::ios::app
                    : std::ios::binary | std::ios::trunc);
            if (!file) {
                throw FileIOException("Unable to open FTP session output: " + temp_path);
            }

            CURL* curl = falcon::detail::inject_failure(
                             falcon::detail::InjectPoint::CurlEasyInit)
                             ? nullptr
                             : curl_easy_init();
            if (!curl) throw NetworkException("Failed to initialize CURL");

            FtpSessionContext context;
            context.parameters = &parameters_;
            context.task_bandwidth_budget = &task_bandwidth_budget;
            context.events = &events;
            context.writes = &writes;
            context.cancelled = &cancelled;
            context.file = &file;
            context.start_offset = start_offset;
            context.last_reported = start_offset;
            curl_easy_setopt(curl, CURLOPT_URL, parameters_.url.c_str());
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, ftp_session_write);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &context);
            curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, ftp_session_progress);
            curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &context);
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            apply_common_curl_options(curl, options, /*transfer=*/true);
            if (options.resume_enabled && start_offset > 0) {
                curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE,
                                 static_cast<curl_off_t>(start_offset));
            }

            const auto result = curl_easy_perform(curl);
            content_length = -1;
            curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &content_length);
            curl_easy_cleanup(curl);
            file.flush();
            const bool file_ok = static_cast<bool>(file);
            file.close();
            received = context.received;
            if (cancelled() || writes.closed()) return;
            if (!context.error.empty()) throw FileIOException(context.error);
            if (!file_ok) throw FileIOException("Unable to flush FTP session output");
            if (result == CURLE_OK) break;

            last_error = curl_easy_strerror(result);
            if (attempt == options.max_retries) {
                throw NetworkException("FTP transfer failed: " + last_error);
            }
            const auto delay = std::chrono::seconds(
                options.retry_delay_seconds * (std::size_t{1} << attempt));
            const auto deadline = std::chrono::steady_clock::now() + delay;
            while (!cancelled() && !writes.closed() &&
                   std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }
        if (cancelled() || writes.closed()) return;

        std::string commit_error;
        bool committed = false;
        if (!writes.write([&] {
                committed = OutputCommitter::commit(temp_path,
                    parameters_.output_path, &commit_error);
            })) return;
        if (cancelled()) return;
        if (!committed) {
            throw FileIOException("Unable to publish FTP output: " + commit_error);
        }

        const auto total = content_length > 0
            ? start_offset + static_cast<Bytes>(content_length)
            : start_offset + received;
        const auto downloaded = start_offset + received;
        events.emit(TransferEventKind::OutputReady, downloaded, total, 0,
                    parameters_.output_path);
        if (events.emit(TransferEventKind::Completed, downloaded, total)) {
            (void)OutputCommitter::complete(parameters_.output_path);
        }
    }

private:
    TransferSessionParameters parameters_;
};

} // namespace

FtpHandler::FtpHandler() = default;
FtpHandler::~FtpHandler() = default;

std::unique_ptr<TransferSession> FtpHandler::create_session(
    const TransferSessionParameters& parameters) {
    return std::make_unique<FtpTransferSession>(parameters);
}

bool FtpHandler::can_handle(const std::string& url) const {
    return url.rfind("ftp://", 0) == 0 || url.rfind("ftps://", 0) == 0;
}

FileInfo FtpHandler::get_file_info(const std::string& url, const DownloadOptions& options) {
    // 注入命中时短路真实调用，避免已创建句柄在 throw 路径泄漏
    CURL* curl = falcon::detail::inject_failure(
                     falcon::detail::InjectPoint::CurlEasyInit)
                     ? nullptr
                     : curl_easy_init();
    if (!curl) {
        throw NetworkException("Failed to initialize CURL");
    }

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    curl_easy_setopt(curl, CURLOPT_HEADER, 0L);
    curl_easy_setopt(curl, CURLOPT_FILETIME, 1L);

    apply_common_curl_options(curl, options, /*transfer=*/false);

    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        std::string msg = curl_easy_strerror(res);
        curl_easy_cleanup(curl);
        throw NetworkException("CURL error: " + msg);
    }

    curl_off_t cl = -1;
    curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &cl);

    FileInfo info;
    info.url = url;
    info.total_size = cl > 0 ? static_cast<Bytes>(cl) : 0;
    info.supports_resume = true; // FTP REST is common; actual resume is best-effort.

    curl_easy_cleanup(curl);
    return info;
}

void FtpHandler::download(DownloadTask::Ptr task, IEventListener* listener) {
    if (!task) return;
    const auto& options = task->options();
    const std::string temp_path = task->output_path() + ".falcon.tmp";

    std::string last_error;
    for (std::size_t attempt = 0; attempt <= options.max_retries; ++attempt) {
        if (task->status() == TaskStatus::Paused || task->status() == TaskStatus::Cancelled) {
            return;
        }

        // Best-effort file info for total length
        try {
            auto info = get_file_info(task->url(), options);
            task->set_file_info(info);
        } catch (...) {
            // Ignore; progress may still work with unknown total.
        }

        Bytes start_offset = 0;
        if (options.resume_enabled) {
            std::ifstream test(temp_path, std::ios::binary | std::ios::ate);
            if (test.is_open()) {
                start_offset = static_cast<Bytes>(test.tellg());
            }
        }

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

        curl_easy_setopt(curl, CURLOPT_URL, task->url().c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &file);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_callback);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

        ProgressData progress;
        progress.task = task;
        progress.listener = listener;
        progress.start_offset = start_offset;
        progress.last_update = std::chrono::steady_clock::now();
        progress.last_bytes = start_offset;
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &progress);

        apply_common_curl_options(curl, options, /*transfer=*/true);

        if (start_offset > 0) {
            curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE, static_cast<curl_off_t>(start_offset));
        }

        CURLcode res = curl_easy_perform(curl);
        file.close();
        curl_easy_cleanup(curl);

        if (res == CURLE_ABORTED_BY_CALLBACK) {
            return;
        }

        if (res != CURLE_OK) {
            last_error = curl_easy_strerror(res);
        } else {
            // Windows 杀毒/索引对刚写完文件的瞬时句柄占用值得重试而
            // 不是直接判失败（数据已完整落盘）
            const auto rr = protocols::detail::rename_with_retry(
                temp_path, task->output_path());
            if (!rr.ok) {
                throw FileIOException(
                    "Failed to move downloaded file to destination: " +
                    rr.error);
            }
            task->set_status(TaskStatus::Completed);
            return;
        }

        if (attempt >= options.max_retries) {
            throw NetworkException(last_error.empty() ? "FTP download failed" : last_error);
        }

        if (options.retry_delay_seconds > 0) {
            std::size_t backoff = options.retry_delay_seconds;
            backoff *= (std::size_t{1} << attempt);
            std::this_thread::sleep_for(std::chrono::seconds(backoff));
        }
    }
}

void FtpHandler::pause(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Paused);
}

void FtpHandler::resume(DownloadTask::Ptr task, IEventListener* listener) {
    if (!task) return;
    task->set_status(TaskStatus::Downloading);
    download(std::move(task), listener);
}

void FtpHandler::cancel(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Cancelled);
}

std::unique_ptr<IProtocolHandler> create_ftp_handler() {
    return std::make_unique<FtpHandler>();
}

} // namespace falcon::protocols
#else   // !FALCON_USE_CURL
namespace falcon::protocols {
std::unique_ptr<IProtocolHandler> create_ftp_handler() {
    return std::make_unique<FtpHandler>();
}
} // namespace falcon::protocols
#endif  // FALCON_USE_CURL
