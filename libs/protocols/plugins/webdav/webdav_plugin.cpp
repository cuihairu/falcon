/// @file webdav_plugin.cpp
/// WebDAV protocol handler (libcurl data plane).
///
/// dav:// -> http:// and davs:// -> https:// are rewritten for libcurl; auth uses
/// CURLOPT_USERNAME/PASSWORD + CURLOPT_HTTPAUTH(CURLAUTH_ANY) - Basic and
/// Digest are negotiated by libcurl on 401 challenges. userinfo is percent-decoded; path stays
/// percent-encoded (curl sends it verbatim, the server decodes it). Resume uses
/// CURLOPT_RESUME_FROM_LARGE (the `.falcon.tmp` size is the resume offset); curl guards
/// Range itself: a Range request answered with 200/416 yields CURLE_RANGE_ERROR,
/// so responses lacking Content-Range are never resumed and fresh/old data cannot mix.
/// timeout_seconds follows the http_handler contract (B6 P0 lesson): the download data plane
/// maps it to the LOW_SPEED stall watchdog (abort below 1 B/s for that many seconds; 0 = off),
/// **never CURLOPT_TIMEOUT** (a hard total-time cap; the default 30s kills slow but
/// healthy real downloads); HEAD probes keep CURLOPT_TIMEOUT (probes should finish in seconds).
/// Pause/cancel follows FtpHandler: progress_callback checks task state and returns 1
/// -> CURLE_ABORTED_BY_CALLBACK; download returns quietly (keeping the .falcon.tmp
/// resume point and never throwing, since the worker catch would overwrite Paused with Failed).

#include "webdav_handler.hpp"
#include <falcon/detail/injection.hpp>

#include <falcon/exceptions.hpp>
#include <falcon/logger.hpp>
#include <falcon/output_committer.hpp>
#include <falcon/protocols/fs_rename.hpp>

// Without libcurl the handler still exists as a stub that refuses to
// download, so create_webdav_handler() stays defined: the object library
// falcon_builtin_protocol_handlers always calls it when
// FALCON_ENABLE_WEBDAV_PLUGIN is set, whatever the curl outcome.
#ifdef FALCON_USE_CURL
#include <curl/curl.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>

namespace falcon::protocols {
namespace {

/// RFC 3986 percent-decode ('+' is not a space - URL userinfo semantics)
std::string percent_decode(const std::string& s) {
    auto hex_value = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            int hi = hex_value(s[i + 1]);
            int lo = hex_value(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>(hi * 16 + lo));
                i += 2;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::uint16_t parse_port(const std::string& text, const std::string& url) {
    if (text.empty()) return 0;
    if (text.find_first_not_of("0123456789") != std::string::npos) {
        throw InvalidURLException("WebDAV URL has invalid port '" + text +
                                  "': " + url);
    }
    unsigned long value = 0;
    try {
        value = std::stoul(text);
    } catch (const std::exception&) {
        throw InvalidURLException("WebDAV URL has invalid port '" + text +
                                  "': " + url);
    }
    if (value == 0 || value > 65535) {
        throw InvalidURLException("WebDAV URL port out of range '" + text +
                                  "': " + url);
    }
    return static_cast<std::uint16_t>(value);
}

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

static void apply_dav_curl_options(CURL* curl,
                                   const DownloadOptions& options,
                                   const detail::WebdavEndpoint& endpoint) {
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);

    if (!endpoint.user.empty()) {
        curl_easy_setopt(curl, CURLOPT_USERNAME, endpoint.user.c_str());
        curl_easy_setopt(curl, CURLOPT_PASSWORD, endpoint.password.c_str());
        // Basic and Digest are negotiated by libcurl on 401 challenges (CURLAUTH_ANY)
        curl_easy_setopt(curl, CURLOPT_HTTPAUTH, CURLAUTH_ANY);
    }

    if (!options.proxy.empty()) {
        curl_easy_setopt(curl, CURLOPT_PROXY, options.proxy.c_str());
        // An explicit task proxy must not be bypassed by NO_PROXY from the environment.
        curl_easy_setopt(curl, CURLOPT_NOPROXY, "");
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

struct WebdavSessionContext {
    const TransferSessionParameters* parameters = nullptr;
    TransferEventEmitter* events = nullptr;
    TransferWriteBarrier* writes = nullptr;
    std::function<bool()> cancelled;
    std::ofstream* file = nullptr;
    BandwidthBudget* task_rate = nullptr;
    Bytes start_offset = 0;
    Bytes last_reported = 0;
    Bytes received = 0;
    std::chrono::steady_clock::time_point last_update =
        std::chrono::steady_clock::now();
    std::exception_ptr failure;
};

bool webdav_charge_task_rate(BandwidthBudget& budget,
                             const TransferSessionParameters& parameters,
                             Bytes bytes,
                             const std::function<bool()>& cancelled) {
    Bytes remaining = bytes;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(30);
    while (remaining > 0) {
        const auto amount = (std::min)(remaining, Bytes{32 * 1024});
        for (;;) {
            if (cancelled()) return false;
            const auto task_limit = current_rate_limit(parameters);
            const BytesPerSecond option_limit = parameters.options.speed_limit;
            budget.set_rate(task_limit == 0 ? option_limit
                : option_limit == 0 ? task_limit : (std::min)(task_limit, option_limit));
            if (budget.try_consume(amount)) break;
            if (std::chrono::steady_clock::now() >= deadline) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        remaining -= amount;
    }
    return true;
}

size_t webdav_session_write(void* contents, size_t size, size_t nmemb,
                            void* userp) {
    auto* context = static_cast<WebdavSessionContext*>(userp);
    if (!context || !context->parameters || !context->writes || !context->file)
        return 0;
    if (size != 0 && nmemb > (std::numeric_limits<size_t>::max)() / size)
        return 0;
    const size_t count = size * nmemb;
    if (count == 0) return 0;
    try {
        if (context->cancelled() || context->writes->closed()) return 0;
        std::optional<PendingWriteBudget::Reservation> reservation;
        if (context->parameters->write_buffer_budget) {
            reservation = context->parameters->write_buffer_budget->reserve(
                count, std::chrono::seconds(30), context->cancelled);
            if (!reservation) return 0;
        }
        const auto bytes = static_cast<Bytes>(count);
        if (!webdav_charge_task_rate(*context->task_rate,
                                     *context->parameters, bytes,
                                     context->cancelled)) return 0;
        if (context->parameters->bandwidth_budget &&
            !context->parameters->bandwidth_budget->consume(
                bytes, std::chrono::seconds(30), context->cancelled)) return 0;
        if (!context->writes->write([&] {
                context->file->write(static_cast<const char*>(contents),
                                     static_cast<std::streamsize>(count));
                if (!*context->file) {
                    throw FileIOException("WebDAV: disk write failed");
                }
            })) return 0;
        context->received += bytes;
        return count;
    } catch (...) {
        context->failure = std::current_exception();
        return 0;
    }
}

Bytes webdav_file_size_or_zero(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return 0;
    const auto end = file.tellg();
    return end > 0 ? static_cast<Bytes>(end) : 0;
}

int webdav_session_progress(void* clientp, curl_off_t dltotal,
                             curl_off_t dlnow, curl_off_t, curl_off_t) {
    auto* context = static_cast<WebdavSessionContext*>(clientp);
    if (!context || !context->parameters || !context->events) return 1;
    if (context->cancelled() || context->writes->closed()) return 1;
    const Bytes downloaded = context->start_offset +
                             static_cast<Bytes>((std::max)(curl_off_t{0}, dlnow));
    const Bytes total = dltotal > 0
        ? context->start_offset + static_cast<Bytes>(dltotal) : 0;
    const auto now = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        now - context->last_update);
    if (elapsed.count() >= 200 && downloaded >= context->last_reported) {
        const auto speed = elapsed.count() > 0
            ? static_cast<BytesPerSecond>((downloaded - context->last_reported) *
                1000 / static_cast<Bytes>(elapsed.count())) : 0;
        context->events->emit(TransferEventKind::Progress, downloaded, total, speed);
        context->last_reported = downloaded;
        context->last_update = now;
    }
    return 0;
}

class WebdavTransferSession final : public TransferSession {
public:
    explicit WebdavTransferSession(TransferSessionParameters parameters)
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
        const auto endpoint = detail::parse_dav_url(parameters_.url,
                                                     parameters_.options);
        const std::string http_url = detail::to_http_url(endpoint);
        const auto task_key = parameters_.task.node_id + ":" +
                              std::to_string(parameters_.task.task_id);
        const auto port = endpoint.port != 0 ? endpoint.port
            : endpoint.secure ? 443 : 80;
        std::optional<DataFlowBudget::Lease> flow;
        if (parameters_.flow_budget) {
            flow = parameters_.flow_budget->acquire(
                task_key, endpoint.host + ":" + std::to_string(port),
                std::chrono::seconds(30), cancelled, parameters_.flow_weight);
            if (!flow) {
                if (cancelled()) return;
                throw NetworkException("WebDAV: timed out waiting for a data-flow slot");
            }
        }

        const auto temp_path = parameters_.output_path + ".falcon.tmp";
        BandwidthBudget task_rate(0, 1024 * 1024);
        const auto& options = parameters_.options;
        for (std::size_t attempt = 0; attempt <= options.max_retries; ++attempt) {
            if (cancelled() || writes.closed()) return;
            const Bytes start_offset = options.resume_enabled
                ? webdav_file_size_or_zero(temp_path) : 0;
            std::ofstream file(temp_path, std::ios::binary |
                (start_offset > 0 ? std::ios::app : std::ios::trunc));
            if (!file) throw FileIOException("WebDAV: failed to open output: " + temp_path);

            CURL* curl = falcon::detail::inject_failure(
                falcon::detail::InjectPoint::CurlEasyInit) ? nullptr : curl_easy_init();
            if (!curl) throw NetworkException("WebDAV: failed to initialize CURL");
            WebdavSessionContext context;
            context.parameters = &parameters_;
            context.events = &events;
            context.writes = &writes;
            context.cancelled = cancelled;
            context.file = &file;
            context.task_rate = &task_rate;
            context.start_offset = start_offset;
            context.last_reported = start_offset;

            curl_easy_setopt(curl, CURLOPT_URL, http_url.c_str());
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, webdav_session_write);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &context);
            curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, webdav_session_progress);
            curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &context);
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            apply_dav_curl_options(curl, options, endpoint);
            // The Session enforces dynamically updated rates via a shared token bucket; avoid
            // double-applying curl's static receive limit to the same budget.
            curl_easy_setopt(curl, CURLOPT_MAX_RECV_SPEED_LARGE,
                             static_cast<curl_off_t>(0));
            if (start_offset > 0) {
                curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE,
                                 static_cast<curl_off_t>(start_offset));
            }
            if (options.timeout_seconds > 0) {
                curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
                curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME,
                                 static_cast<long>(options.timeout_seconds));
            }

            const CURLcode result = curl_easy_perform(curl);
            long response_code = 0;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);
            curl_off_t content_length = -1;
            curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T,
                              &content_length);
            curl_easy_cleanup(curl);
            file.flush();
            const bool file_ok = static_cast<bool>(file);
            file.close();
            if (context.failure) std::rethrow_exception(context.failure);
            if (cancelled() || writes.closed() ||
                result == CURLE_ABORTED_BY_CALLBACK) return;
            if (!file_ok) throw FileIOException("WebDAV: failed to flush output: " + temp_path);

            if (response_code >= 400) {
                if (response_code < 500) {
                    std::error_code ec;
                    std::filesystem::remove(temp_path, ec);
                    throw NetworkException("WebDAV: server returned HTTP " +
                                           std::to_string(response_code));
                }
                // 5xx is retried by the loop below: keep the temp file so the
                // next attempt resumes instead of restarting from byte 0.
            }

            if (result == CURLE_OK && response_code < 400) {
                if (content_length >= 0 && context.received !=
                        static_cast<Bytes>(content_length)) {
                    throw NetworkException("WebDAV: response length mismatch (received " +
                        std::to_string(context.received) + " of " +
                        std::to_string(content_length) + " bytes)");
                }
                const Bytes total = content_length >= 0
                    ? start_offset + static_cast<Bytes>(content_length)
                    : start_offset + context.received;
                std::string commit_error;
                bool committed = false;
                if (!writes.write([&] {
                        committed = OutputCommitter::commit(
                            temp_path, parameters_.output_path, &commit_error);
                    })) return;
                if (!committed) {
                    throw FileIOException("WebDAV: output publication failed: " +
                                          commit_error);
                }
                events.emit(TransferEventKind::Progress, total, total, 0);
                events.emit(TransferEventKind::OutputReady, total, total, 0,
                            parameters_.output_path);
                if (events.emit(TransferEventKind::Completed, total, total))
                    (void)OutputCommitter::complete(parameters_.output_path);
                return;
            }

            if (attempt >= options.max_retries) {
                if (response_code >= 400) {
                    throw NetworkException("WebDAV: server returned HTTP " +
                                           std::to_string(response_code));
                }
                throw NetworkException(std::string("WebDAV: ") +
                                       curl_easy_strerror(result));
            }
            auto delay = (std::min<std::uint64_t>(
                options.retry_delay_seconds, 3600));
            for (std::size_t retry = 0; retry < attempt && delay < 3600;
                 ++retry) {
                delay = delay > 1800 ? 3600 : delay * 2;
            }
            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::seconds(delay);
            while (!cancelled() && !writes.closed() &&
                   std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }

private:
    TransferSessionParameters parameters_;
};

} // namespace

WebdavHandler::WebdavHandler() = default;
WebdavHandler::~WebdavHandler() = default;

std::unique_ptr<TransferSession> WebdavHandler::create_session(
    const TransferSessionParameters& parameters) {
    return std::make_unique<WebdavTransferSession>(parameters);
}

bool WebdavHandler::can_handle(const std::string& url) const {
    return url.rfind("dav://", 0) == 0 || url.rfind("davs://", 0) == 0;
}

FileInfo WebdavHandler::get_file_info(const std::string& url, const DownloadOptions& options) {
    const auto endpoint = detail::parse_dav_url(url, options);
    const std::string http_url = detail::to_http_url(endpoint);

    // Short-circuit the real call on injection to avoid leaking a created handle on throw
    // Fully qualify the injection point: detail:: in webdav_handler.hpp (WebdavEndpoint etc.)
    // occupies falcon::protocols::detail, so qualified lookup will not reach falcon::detail
    CURL* curl = falcon::detail::inject_failure(
                     falcon::detail::InjectPoint::CurlEasyInit)
                     ? nullptr
                     : curl_easy_init();
    if (!curl) {
        throw NetworkException("Failed to initialize CURL");
    }

    curl_easy_setopt(curl, CURLOPT_URL, http_url.c_str());
    curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    curl_easy_setopt(curl, CURLOPT_HEADER, 0L);
    // HEAD probe keeps the total-time cap (probes should finish in seconds, like http_handler HEAD)
    if (options.timeout_seconds > 0) {
        curl_easy_setopt(curl, CURLOPT_TIMEOUT,
                         static_cast<long>(options.timeout_seconds));
    }

    apply_dav_curl_options(curl, options, endpoint);

    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        std::string msg = curl_easy_strerror(res);
        curl_easy_cleanup(curl);
        throw NetworkException("CURL error: " + msg);
    }

    long response_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);
    if (response_code >= 400) {
        curl_easy_cleanup(curl);
        throw NetworkException("WebDAV server returned HTTP " +
                               std::to_string(response_code) + " for " + url);
    }

    curl_off_t cl = -1;
    curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &cl);

    FileInfo info;
    info.url = url;
    info.total_size = cl > 0 ? static_cast<Bytes>(cl) : 0;
    info.supports_resume = true; // curl Range guard fallback; WebDAV servers generally support it

    curl_easy_cleanup(curl);
    return info;
}

void WebdavHandler::download(DownloadTask::Ptr task, IEventListener* listener) {
    if (!task) return;
    const auto& options = task->options();
    const auto endpoint = detail::parse_dav_url(task->url(), options);
    const std::string http_url = detail::to_http_url(endpoint);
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

        // Short-circuit the real call on injection to avoid leaking a created handle on throw
        CURL* curl = falcon::detail::inject_failure(
                         falcon::detail::InjectPoint::CurlEasyInit)
            ? nullptr
            : curl_easy_init();
        if (!curl) {
            throw NetworkException("Failed to initialize CURL");
        }

        curl_easy_setopt(curl, CURLOPT_URL, http_url.c_str());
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

        apply_dav_curl_options(curl, options, endpoint);

        if (start_offset > 0) {
            curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE, static_cast<curl_off_t>(start_offset));
        }

        // timeout_seconds is a stall timeout (aria2 --timeout semantics): abort below
        // 1 B/s for that many seconds - never CURLOPT_TIMEOUT (a hard cap over the whole
        // transfer; the default 30s kills slow but healthy downloads, B6 P0 lesson).
        // 0 = disable the stall watchdog (contract in download_options.hpp)
        if (options.timeout_seconds > 0) {
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME,
                             static_cast<long>(options.timeout_seconds));
        }

        CURLcode res = curl_easy_perform(curl);
        long response_code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);
        file.close();
        curl_easy_cleanup(curl);

        if (res == CURLE_ABORTED_BY_CALLBACK) {
            return;
        }

        // Without FAILONERROR, 4xx/5xx also yield CURLE_OK - skipping status check would
        // rename an error page into the final file. Treat >=400 as failure and leave bytes for retry.
        if (res == CURLE_OK && response_code < 400) {
            // Windows antivirus/indexer briefly holding a just-written file deserves a retry
            // rather than immediate failure (the data is already fully on disk)
            const auto rr = detail::rename_with_retry(
                temp_path, task->output_path());
            if (!rr.ok) {
                throw FileIOException(
                    "Failed to move downloaded file to destination: " +
                    rr.error);
            }
            task->set_status(TaskStatus::Completed);
            return;
        }

        if (res != CURLE_OK) {
            last_error = curl_easy_strerror(res);
        } else {
            last_error = "WebDAV server returned HTTP " + std::to_string(response_code);
        }

        if (attempt >= options.max_retries) {
            throw NetworkException(last_error.empty() ? "WebDAV download failed" : last_error);
        }

        if (options.retry_delay_seconds > 0) {
            std::size_t backoff = options.retry_delay_seconds;
            backoff *= (std::size_t{1} << attempt);
            std::this_thread::sleep_for(std::chrono::seconds(backoff));
        }
    }
}

void WebdavHandler::pause(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Paused);
}

void WebdavHandler::resume(DownloadTask::Ptr task, IEventListener* listener) {
    if (!task) return;
    task->set_status(TaskStatus::Downloading);
    download(std::move(task), listener);
}

void WebdavHandler::cancel(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Cancelled);
}

std::unique_ptr<IProtocolHandler> create_webdav_handler() {
    return std::make_unique<WebdavHandler>();
}

namespace detail {

WebdavEndpoint parse_dav_url(const std::string& url,
                             const DownloadOptions& options) {
    const bool secure = url.rfind("davs://", 0) == 0;
    const std::string scheme = secure ? "davs://" : "dav://";
    std::string rest = url.substr(scheme.size());

    const std::size_t slash = rest.find('/');
    const std::string authority =
        slash == std::string::npos ? rest : rest.substr(0, slash);
    const std::string path =
        slash == std::string::npos ? std::string() : rest.substr(slash);

    std::string userpart;
    std::string hostpart;
    const std::size_t at = authority.rfind('@');
    if (at != std::string::npos) {
        userpart = authority.substr(0, at);
        hostpart = authority.substr(at + 1);
    } else {
        hostpart = authority;
    }

    std::string host;
    std::uint16_t port = 0;
    if (!hostpart.empty() && hostpart[0] == '[') {
        // RFC 3986: [IPv6-literal] with optional ]:port
        const std::size_t close = hostpart.find(']');
        if (close == std::string::npos) {
            throw InvalidURLException("WebDAV URL has malformed IPv6 literal: " +
                                      url);
        }
        host = hostpart.substr(1, close - 1);
        if (close + 2 < hostpart.size() && hostpart[close + 1] == ':') {
            port = parse_port(hostpart.substr(close + 2), url);
        }
    } else {
        const std::size_t colon = hostpart.rfind(':');
        if (colon != std::string::npos) {
            port = parse_port(hostpart.substr(colon + 1), url);
            host = hostpart.substr(0, colon);
        } else {
            host = hostpart;
        }
    }
    if (host.empty()) {
        throw InvalidURLException("WebDAV URL has no host: " + url);
    }

    std::string user;
    std::string password;
    if (at != std::string::npos) {
        const std::size_t colon = userpart.find(':');
        if (colon == std::string::npos) {
            user = userpart;
        } else {
            user = userpart.substr(0, colon);
            password = userpart.substr(colon + 1);
        }
    }
    if (user.empty()) user = options.http_username;
    if (password.empty()) password = options.http_password;
    if (path.empty()) {
        throw InvalidURLException("WebDAV URL has no remote path: " + url);
    }

    WebdavEndpoint endpoint;
    endpoint.secure = secure;
    endpoint.host = host;
    endpoint.port = port;
    endpoint.user = percent_decode(user);
    endpoint.password = percent_decode(password);
    endpoint.path = path; // Keep percent-encoded verbatim for curl
    return endpoint;
}

std::string to_http_url(const WebdavEndpoint& endpoint) {
    std::string out = endpoint.secure ? "https://" : "http://";
    if (endpoint.host.find(':') != std::string::npos) {
        out += '[' + endpoint.host + ']'; // Keep IPv6 literal in [..] form
    } else {
        out += endpoint.host;
    }
    if (endpoint.port != 0) {
        out += ':' + std::to_string(endpoint.port);
    }
    out += endpoint.path;
    return out;
}

} // namespace detail

} // namespace falcon::protocols
#else   // !FALCON_USE_CURL
namespace falcon::protocols {

WebdavHandler::WebdavHandler() = default;
WebdavHandler::~WebdavHandler() = default;

bool WebdavHandler::can_handle(const std::string& url) const {
    return url.rfind("dav://", 0) == 0 || url.rfind("davs://", 0) == 0;
}

FileInfo WebdavHandler::get_file_info(const std::string& url, const DownloadOptions&) {
    const auto endpoint = detail::parse_dav_url(url, DownloadOptions{});
    FileInfo info;
    info.url = detail::to_http_url(endpoint);
    return info;
}

void WebdavHandler::download(DownloadTask::Ptr, IEventListener*) {
    throw UnsupportedProtocolException(
        "WebDAV downloads require libcurl. Please compile with FALCON_USE_CURL=ON");
}

void WebdavHandler::pause(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Paused);
}

void WebdavHandler::resume(DownloadTask::Ptr task, IEventListener* listener) {
    download(std::move(task), listener);
}

void WebdavHandler::cancel(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Cancelled);
}

std::unique_ptr<IProtocolHandler> create_webdav_handler() {
    return std::make_unique<WebdavHandler>();
}

} // namespace falcon::protocols
#endif  // FALCON_USE_CURL
