#include "dash_transfer_session.hpp"

#include "dash_manifest.hpp"
#include "mp4_mux.hpp"

#include <falcon/output_committer.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

#ifdef FALCON_USE_CURL
#include <curl/curl.h>
#endif

namespace falcon::protocols {
namespace {

using Bytes = std::vector<std::uint8_t>;

std::string origin_of(const std::string& url) {
    const auto scheme_end = url.find("://");
    if (scheme_end == std::string::npos) return {};
    const auto authority_end = url.find_first_of("/?#", scheme_end + 3);
    std::string authority = url.substr(scheme_end + 3,
        authority_end == std::string::npos ? std::string::npos
                                           : authority_end - (scheme_end + 3));
    const auto userinfo = authority.rfind('@');
    if (userinfo != std::string::npos) authority.erase(0, userinfo + 1);
    std::string scheme = url.substr(0, scheme_end);
    std::transform(scheme.begin(), scheme.end(), scheme.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    std::transform(authority.begin(), authority.end(), authority.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    const auto colon = authority.rfind(':');
    if (colon != std::string::npos &&
        ((scheme == "http" && authority.substr(colon) == ":80") ||
         (scheme == "https" && authority.substr(colon) == ":443"))) {
        authority.erase(colon);
    }
    return scheme + "://" + authority;
}

std::string resolve_url(const std::string& reference, const std::string& base) {
    if (reference.find("://") != std::string::npos) return reference;
    const auto scheme = base.find("://");
    if (scheme == std::string::npos) return reference;
    if (reference.rfind("//", 0) == 0) return base.substr(0, scheme) + ":" + reference;
    const auto authority_end = base.find('/', scheme + 3);
    const auto origin = authority_end == std::string::npos
                            ? base
                            : base.substr(0, authority_end);
    if (!reference.empty() && reference.front() == '/') return origin + reference;
    const auto query = base.find_first_of("?#");
    const auto clean = base.substr(0, query);
    const auto slash = clean.find_last_of('/');
    return (slash == std::string::npos ? clean + "/" : clean.substr(0, slash + 1)) +
           reference;
}

#ifdef FALCON_USE_CURL
struct CurlSink {
    const DashTransferSession::ChunkSink* sink = nullptr;
    const DashTransferSession::Cancelled* cancelled = nullptr;
    std::string* redirect = nullptr;
    bool ignore_body = false;
};

std::size_t curl_write(char* data, std::size_t size, std::size_t count, void* opaque) {
    const auto bytes = size * count;
    auto& context = *static_cast<CurlSink*>(opaque);
    if (context.ignore_body) return bytes;
    if ((*context.cancelled)() || !(*context.sink)(
            reinterpret_cast<const std::uint8_t*>(data), bytes)) return 0;
    return bytes;
}

std::size_t curl_header(char* data, std::size_t size, std::size_t count, void* opaque) {
    const auto bytes = size * count;
    constexpr char prefix[] = "location:";
    auto& context = *static_cast<CurlSink*>(opaque);
    if (bytes >= 5 && std::string_view(data, bytes).rfind("HTTP/", 0) == 0) {
        const std::string_view line(data, bytes);
        const auto first_space = line.find(' ');
        if (first_space != std::string_view::npos && first_space + 4 <= line.size()) {
            const auto status = line.substr(first_space + 1, 3);
            context.ignore_body = status[0] == '3' && status[1] >= '0' && status[1] <= '9' &&
                                  status[2] >= '0' && status[2] <= '9';
        }
    }
    if (context.redirect && bytes >= sizeof(prefix) - 1) {
        std::string_view line(data, bytes);
        bool matches = true;
        for (std::size_t i = 0; i < sizeof(prefix) - 1; ++i) {
            if (static_cast<char>(std::tolower(static_cast<unsigned char>(line[i]))) != prefix[i]) {
                matches = false;
                break;
            }
        }
        if (matches) {
            const auto first = line.find_first_not_of(" \t", sizeof(prefix) - 1);
            const auto last = line.find_last_not_of(" \t\r\n");
            if (first != std::string_view::npos && last >= first) {
                context.redirect->assign(line.substr(first, last - first + 1));
            }
        }
    }
    return bytes;
}

int curl_progress(void* opaque, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return (*static_cast<const DashTransferSession::Cancelled*>(opaque))() ? 1 : 0;
}

void fetch_http(const std::string& url, const DownloadOptions& options,
                const DashTransferSession::ChunkSink& sink,
                const DashTransferSession::Cancelled& cancelled) {
    static const int curl_initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (curl_initialized != CURLE_OK) throw std::runtime_error("libcurl initialization failed");
    std::string current_url = url;
    DownloadOptions current_options = options;
    const auto original_origin = origin_of(url);
    for (unsigned redirects = 0; redirects <= 5; ++redirects) {
        using Curl = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
        Curl curl(curl_easy_init(), &curl_easy_cleanup);
        if (!curl) throw std::runtime_error("Unable to create DASH HTTP request");
        std::string redirect;
        CurlSink context{&sink, &cancelled, &redirect};
        curl_easy_setopt(curl.get(), CURLOPT_URL, current_url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 20L);
        curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, current_options.user_agent.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYPEER, current_options.verify_ssl ? 1L : 0L);
        curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYHOST, current_options.verify_ssl ? 2L : 0L);
        if (current_options.timeout_seconds > 0) {
            curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_LIMIT, 1L);
            curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_TIME,
                             static_cast<long>(current_options.timeout_seconds));
        }
        if (!current_options.referer.empty()) {
            curl_easy_setopt(curl.get(), CURLOPT_REFERER, current_options.referer.c_str());
        }
        if (!current_options.proxy.empty()) {
            curl_easy_setopt(curl.get(), CURLOPT_PROXY, current_options.proxy.c_str());
        }
        if (!current_options.proxy_username.empty()) {
            curl_easy_setopt(curl.get(), CURLOPT_PROXYUSERNAME, current_options.proxy_username.c_str());
            curl_easy_setopt(curl.get(), CURLOPT_PROXYPASSWORD, current_options.proxy_password.c_str());
        }
        if (!current_options.http_username.empty()) {
            curl_easy_setopt(curl.get(), CURLOPT_USERNAME, current_options.http_username.c_str());
            curl_easy_setopt(curl.get(), CURLOPT_PASSWORD, current_options.http_password.c_str());
        }
        if (!current_options.cookie_file.empty()) {
            curl_easy_setopt(curl.get(), CURLOPT_COOKIEFILE, current_options.cookie_file.c_str());
        }
        if (!current_options.cookie_jar.empty()) {
            curl_easy_setopt(curl.get(), CURLOPT_COOKIEJAR, current_options.cookie_jar.c_str());
        }
        curl_slist* raw_headers = nullptr;
        for (const auto& [name, value] : current_options.headers) {
            const auto header = name + ": " + value;
            raw_headers = curl_slist_append(raw_headers, header.c_str());
        }
        using HeaderList = std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)>;
        HeaderList headers(raw_headers, &curl_slist_free_all);
        if (headers) curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, &curl_write);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &context);
        curl_easy_setopt(curl.get(), CURLOPT_HEADERFUNCTION, &curl_header);
        curl_easy_setopt(curl.get(), CURLOPT_HEADERDATA, &context);
        curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, &curl_progress);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &cancelled);
        const auto result = curl_easy_perform(curl.get());
        if (cancelled()) return;
        if (result != CURLE_OK) {
            throw std::runtime_error(std::string("DASH HTTP request failed: ") +
                                     curl_easy_strerror(result));
        }
        long status = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
        const bool local_file = current_url.rfind("file://", 0) == 0;
        if (status >= 300 && status < 400 && !redirect.empty()) {
            if (redirects == 5) throw std::runtime_error("Too many DASH HTTP redirects");
            current_url = resolve_url(redirect, current_url);
            if (origin_of(current_url) != original_origin) {
                current_options.headers.clear();
                current_options.http_username.clear();
                current_options.http_password.clear();
                current_options.referer.clear();
                current_options.cookie_file.clear();
                current_options.cookie_jar.clear();
            }
            continue;
        }
        if (!local_file && (status < 200 || status >= 300)) {
            throw std::runtime_error("DASH HTTP request returned status " +
                                     std::to_string(status));
        }
        return;
    }
}
#else
void fetch_http(const std::string&, const DownloadOptions&,
                const DashTransferSession::ChunkSink&,
                const DashTransferSession::Cancelled&) {
    throw std::runtime_error("DASH requires libcurl support");
}
#endif

struct CleanupDirectory {
    std::filesystem::path path;
    ~CleanupDirectory() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

}  // namespace

DashTransferSession::DashTransferSession(TransferSessionParameters parameters,
                                         ResourceFetcher fetcher)
    : parameters_(std::move(parameters)), fetcher_(std::move(fetcher)) {
    if (!fetcher_) {
        const auto options = parameters_.options;
        const auto source_origin = origin_of(parameters_.url);
        fetcher_ = [options, source_origin](const std::string& url, const ChunkSink& sink,
                             const Cancelled& cancelled) {
            auto scoped_options = options;
            if (origin_of(url) != source_origin) {
                scoped_options.headers.clear();
                scoped_options.http_username.clear();
                scoped_options.http_password.clear();
                scoped_options.referer.clear();
                scoped_options.cookie_file.clear();
                scoped_options.cookie_jar.clear();
            }
            fetch_http(url, scoped_options, sink, cancelled);
        };
    }
}

void DashTransferSession::run(TransferEventEmitter& events,
                              TransferWriteBarrier& writes,
                              const std::function<bool()>& cancelled) {
    if (parameters_.output_path.empty()) throw std::runtime_error("DASH output path is empty");
    events.emit(TransferEventKind::Preparing);

    const auto output = std::filesystem::path(parameters_.output_path);
    const auto temp_dir = output.parent_path() /
        (output.filename().string() + ".dash-" + std::to_string(parameters_.generation));
    std::error_code ec;
    std::filesystem::create_directories(temp_dir, ec);
    if (ec) throw std::runtime_error("Unable to create DASH staging directory: " + ec.message());
    CleanupDirectory cleanup{temp_dir};

    const auto task_key = parameters_.task.node_id + ":" +
                          std::to_string(parameters_.task.task_id);
    auto fetch_resource = [&](const std::string& url, const ChunkSink& sink) {
        std::optional<DataFlowBudget::Lease> flow;
        if (parameters_.flow_budget) {
            flow = parameters_.flow_budget->acquire(
                task_key, origin_of(url), std::chrono::seconds(30), cancelled,
                parameters_.flow_weight);
            if (!flow) {
                if (cancelled()) return;
                throw std::runtime_error("Timed out waiting for a DASH data-flow slot");
            }
        }
        const ChunkSink budgeted_sink = [&](const std::uint8_t* data, std::size_t size) {
            std::size_t offset = 0;
            while (offset < size) {
                if (cancelled()) return false;
                std::size_t amount = size - offset;
                std::optional<PendingWriteBudget::Reservation> reservation;
                if (parameters_.write_buffer_budget) {
                    const auto cap = parameters_.write_buffer_budget->limit_bytes();
                    amount = std::min(amount, std::max<std::size_t>(1, cap));
                    reservation = parameters_.write_buffer_budget->reserve(
                        amount, std::chrono::seconds(30), cancelled);
                    if (!reservation) {
                        if (cancelled()) return false;
                        throw std::runtime_error("Timed out waiting for DASH write-buffer capacity");
                    }
                }
                if (parameters_.bandwidth_budget &&
                    !parameters_.bandwidth_budget->consume(
                        amount, std::chrono::seconds(30), cancelled)) {
                    if (cancelled()) return false;
                    throw std::runtime_error("Timed out waiting for DASH bandwidth budget");
                }
                if (!sink(data + offset, amount)) return false;
                offset += amount;
            }
            return true;
        };
        fetcher_(url, budgeted_sink, cancelled);
    };
    const auto fetch_all = [&](const std::string& url, std::size_t limit) {
        Bytes body;
        fetch_resource(url, [&](const std::uint8_t* data, std::size_t size) {
            if (size > limit - body.size()) {
                throw std::runtime_error("DASH resource exceeds size limit");
            }
            body.insert(body.end(), data, data + size);
            return true;
        });
        if (cancelled()) return Bytes{};
        if (body.empty()) throw std::runtime_error("DASH resource is empty: " + url);
        return body;
    };

    const auto manifest_body = fetch_all(parameters_.url, 8 * 1024 * 1024);
    if (cancelled()) return;
    const auto manifest = parse_dash_manifest(
        std::string(manifest_body.begin(), manifest_body.end()), parameters_.url);
    const auto plan = select_dash_tracks(manifest, parameters_.url,
                                         parameters_.options.dash_video_quality,
                                         parameters_.options.dash_audio_quality);
    const auto& video = manifest.adaptation_sets[plan.video.adaptation_set]
                            .representations[plan.video.representation];
    if (manifest.duration_seconds <= 0 || video.segment_duration_seconds <= 0) {
        throw std::runtime_error("DASH manifest has no finite VoD duration");
    }

    std::atomic<std::uint64_t> received{0};
    auto fetch_counted = [&](const std::string& url, std::size_t limit) {
        auto body = fetch_all(url, limit);
        received.fetch_add(body.size());
        events.emit(TransferEventKind::Progress, received.load(), 0);
        return body;
    };
    auto fetch_track = [&](const std::string& init_url, const DashRepresentation& rep) {
        // Each representation carries its own segment duration; an audio
        // AdaptationSet can differ from video, so count per representation.
        if (rep.segment_duration_seconds <= 0) {
            throw std::runtime_error("DASH representation has no segment duration");
        }
        const auto track_segments = static_cast<std::size_t>(std::ceil(
            manifest.duration_seconds / rep.segment_duration_seconds));
        if (track_segments == 0) throw std::runtime_error("DASH manifest has no segments");
        auto init = fetch_counted(init_url, 64 * 1024 * 1024);
        std::vector<Bytes> segments;
        segments.reserve(track_segments);
        for (std::size_t i = 0; i < track_segments; ++i) {
            if (cancelled()) return std::pair<Bytes, std::vector<Bytes>>{};
            const auto url = dash_segment_url(rep, rep.start_number + i);
            segments.push_back(fetch_counted(url, 256 * 1024 * 1024));
        }
        return std::pair<Bytes, std::vector<Bytes>>{std::move(init), std::move(segments)};
    };

    auto video_track = fetch_track(plan.video.url, video);
    if (cancelled()) return;
    Bytes audio_init;
    std::vector<Bytes> audio_segments;
    if (!plan.audio.url.empty()) {
        const auto& audio = manifest.adaptation_sets[plan.audio.adaptation_set]
                                .representations[plan.audio.representation];
        auto audio_track = fetch_track(plan.audio.url, audio);
        if (cancelled()) return;
        audio_init = std::move(audio_track.first);
        audio_segments = std::move(audio_track.second);
    }

    Bytes merged = mux_dash_fmp4(video_track.first, video_track.second,
                                 audio_init, audio_segments);
    const auto merged_path = temp_dir / "complete.mp4";
    {
        std::ofstream file(merged_path, std::ios::binary | std::ios::trunc);
        if (!file) throw std::runtime_error("Unable to create DASH output");
        file.write(reinterpret_cast<const char*>(merged.data()),
                   static_cast<std::streamsize>(merged.size()));
        if (!file) throw std::runtime_error("Unable to write DASH output");
    }
    std::string commit_error;
    bool committed = false;
    if (!writes.write([&] {
            if (cancelled()) return;
            committed = OutputCommitter::commit(merged_path.string(),
                                                parameters_.output_path, &commit_error);
        })) return;
    if (cancelled()) return;
    if (!committed) throw std::runtime_error("Unable to publish DASH output: " + commit_error);

    events.emit(TransferEventKind::OutputReady, received.load(), received.load(), 0,
                parameters_.output_path);
    if (events.emit(TransferEventKind::Completed, received.load(), received.load())) {
        (void)OutputCommitter::complete(parameters_.output_path);
    }
}

}  // namespace falcon::protocols
