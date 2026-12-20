#include "hls_transfer_session.hpp"

#include <falcon/output_committer.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <cctype>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

#ifdef FALCON_USE_CURL
#include <curl/curl.h>
#endif

namespace falcon::protocols {
namespace {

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

// EXT-X-STREAM-INF attribute lists may contain quoted values with commas
// (notably CODECS="avc1...,mp4a..."), so a plain split(',') is not enough.
std::vector<std::pair<std::string, std::string>> parse_hls_attributes(
    const std::string& text) {
    std::vector<std::pair<std::string, std::string>> attributes;
    std::string token;
    bool quoted = false;
    auto push_token = [&] {
        const auto equals = token.find('=');
        if (equals == std::string::npos) return;
        std::string key = token.substr(0, equals);
        std::string value = token.substr(equals + 1);
        const auto trim = [](std::string& s) {
            const auto first = s.find_first_not_of(" \t");
            if (first == std::string::npos) {
                s.clear();
                return;
            }
            const auto last = s.find_last_not_of(" \t");
            s = s.substr(first, last - first + 1);
        };
        trim(key);
        trim(value);
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value = value.substr(1, value.size() - 2);
        }
        if (!key.empty()) attributes.emplace_back(std::move(key), std::move(value));
        token.clear();
    };
    for (char ch : text) {
        if (ch == '"') {
            quoted = !quoted;
            token.push_back(ch);
        } else if (ch == ',' && !quoted) {
            push_token();
        } else {
            token.push_back(ch);
        }
    }
    push_token();
    return attributes;
}

std::string attribute_value(
    const std::vector<std::pair<std::string, std::string>>& attributes,
    const std::string& key) {
    for (const auto& [name, value] : attributes) {
        if (name == key) return value;
    }
    return {};
}

std::uint64_t parse_bandwidth(const std::string& value) {
    try {
        return std::stoull(value);
    } catch (...) {
        return 0;
    }
}

bool parse_resolution(const std::string& value, std::uint32_t& width,
                      std::uint32_t& height) {
    const auto x = value.find('x');
    if (x == std::string::npos) return false;
    try {
        const auto parsed_width = std::stoul(value.substr(0, x));
        const auto parsed_height = std::stoul(value.substr(x + 1));
        if (parsed_width == 0 || parsed_height == 0) return false;
        width = static_cast<std::uint32_t>(parsed_width);
        height = static_cast<std::uint32_t>(parsed_height);
        return true;
    } catch (...) {
        return false;
    }
}

#ifdef FALCON_USE_CURL
struct CurlSink {
    const HlsTransferSession::ChunkSink* sink = nullptr;
    const HlsTransferSession::Cancelled* cancelled = nullptr;
    std::string* redirect = nullptr;
    bool ignore_body = false;
};

size_t curl_write(char* data, size_t size, size_t count, void* opaque) {
    const auto bytes = size * count;
    auto& context = *static_cast<CurlSink*>(opaque);
    if (context.ignore_body) return bytes;
    if ((*context.cancelled)() || !(*context.sink)(
            reinterpret_cast<const std::uint8_t*>(data), bytes)) return 0;
    return bytes;
}

size_t curl_header(char* data, size_t size, size_t count, void* opaque) {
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
    return (*static_cast<const HlsTransferSession::Cancelled*>(opaque))() ? 1 : 0;
}

void fetch_http(const std::string& url, const DownloadOptions& options,
                const HlsTransferSession::ChunkSink& sink,
                const HlsTransferSession::Cancelled& cancelled) {
    static const int curl_initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (curl_initialized != CURLE_OK) throw std::runtime_error("libcurl initialization failed");
    std::string current_url = url;
    DownloadOptions current_options = options;
    const auto original_origin = origin_of(url);
    for (unsigned redirects = 0; redirects <= 5; ++redirects) {
        using Curl = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
        Curl curl(curl_easy_init(), &curl_easy_cleanup);
        if (!curl) throw std::runtime_error("Unable to create HLS HTTP request");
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
        if (!current_options.referer.empty()) curl_easy_setopt(curl.get(), CURLOPT_REFERER, current_options.referer.c_str());
        if (!current_options.proxy.empty()) curl_easy_setopt(curl.get(), CURLOPT_PROXY, current_options.proxy.c_str());
        if (!current_options.proxy_username.empty()) {
            curl_easy_setopt(curl.get(), CURLOPT_PROXYUSERNAME, current_options.proxy_username.c_str());
            curl_easy_setopt(curl.get(), CURLOPT_PROXYPASSWORD, current_options.proxy_password.c_str());
        }
        if (!current_options.http_username.empty()) {
            curl_easy_setopt(curl.get(), CURLOPT_USERNAME, current_options.http_username.c_str());
            curl_easy_setopt(curl.get(), CURLOPT_PASSWORD, current_options.http_password.c_str());
        }
        if (!current_options.cookie_file.empty()) curl_easy_setopt(curl.get(), CURLOPT_COOKIEFILE, current_options.cookie_file.c_str());
        if (!current_options.cookie_jar.empty()) curl_easy_setopt(curl.get(), CURLOPT_COOKIEJAR, current_options.cookie_jar.c_str());
        if (!current_options.client_certificate.empty()) {
            curl_easy_setopt(curl.get(), CURLOPT_SSLCERT, current_options.client_certificate.c_str());
        }
        if (!current_options.client_private_key.empty()) {
            curl_easy_setopt(curl.get(), CURLOPT_SSLKEY, current_options.client_private_key.c_str());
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
            throw std::runtime_error(std::string("HLS HTTP request failed: ") +
                                     curl_easy_strerror(result));
        }
        long status = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
        const bool local_file = current_url.rfind("file://", 0) == 0;
        if (status >= 300 && status < 400 && !redirect.empty()) {
            if (redirects == 5) throw std::runtime_error("Too many HLS HTTP redirects");
            current_url = resolve_url(redirect, current_url);
            if (origin_of(current_url) != original_origin) {
                current_options.headers.clear();
                current_options.http_username.clear();
                current_options.http_password.clear();
                current_options.referer.clear();
                current_options.cookie_file.clear();
                current_options.cookie_jar.clear();
                current_options.client_certificate.clear();
                current_options.client_private_key.clear();
            }
            continue;
        }
        if (!local_file && (status < 200 || status >= 300)) {
            throw std::runtime_error("HLS HTTP request returned status " +
                                     std::to_string(status));
        }
        return;
    }
}
#else
void fetch_http(const std::string&, const DownloadOptions&,
                const HlsTransferSession::ChunkSink&,
                const HlsTransferSession::Cancelled&) {
    throw std::runtime_error("HLS requires libcurl support");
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

DownloadOptions hls_options_for_url(const std::string& url,
                                    const std::string& source_origin,
                                    const DownloadOptions& options) {
    if (origin_of(url) == source_origin) return options;
    auto scoped = options;
    scoped.headers.clear();
    scoped.http_username.clear();
    scoped.http_password.clear();
    scoped.referer.clear();
    scoped.cookie_file.clear();
    scoped.cookie_jar.clear();
    scoped.client_certificate.clear();
    scoped.client_private_key.clear();
    return scoped;
}

HlsPlaylist parse_hls_playlist(const std::string& body,
                              const std::string& playlist_url) {
    HlsPlaylist playlist;
    std::istringstream input(body);
    std::string line;
    bool has_header = false;
    bool has_sequence = false;
    bool pending_variant = false;
    HlsVariant variant;
    while (std::getline(input, line)) {
        const auto first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) continue;
        line = line.substr(first, line.find_last_not_of(" \t\r\n") - first + 1);
        if (line == "#EXTM3U") {
            has_header = true;
        } else if (line.rfind("#EXT-X-STREAM-INF:", 0) == 0) {
            const auto attributes = parse_hls_attributes(line.substr(18));
            variant = HlsVariant{};
            variant.bandwidth = parse_bandwidth(attribute_value(attributes, "BANDWIDTH"));
            (void)parse_resolution(attribute_value(attributes, "RESOLUTION"),
                                   variant.width, variant.height);
            variant.codecs = attribute_value(attributes, "CODECS");
            variant.name = attribute_value(attributes, "NAME");
            playlist.is_master = true;
            pending_variant = true;
        } else if (line.rfind("#EXT-X-ENDLIST", 0) == 0) {
            playlist.ended = true;
        } else if (line.rfind("#EXT-X-TARGETDURATION:", 0) == 0) {
            try {
                playlist.target_duration_seconds = std::max<std::uint32_t>(
                    1, static_cast<std::uint32_t>(std::stoul(line.substr(22))));
            } catch (...) {
                throw std::runtime_error("Invalid HLS target duration");
            }
        } else if (line.rfind("#EXT-X-MEDIA-SEQUENCE:", 0) == 0) {
            try {
                playlist.media_sequence = std::stoull(line.substr(22));
                has_sequence = true;
            } catch (...) {
                throw std::runtime_error("Invalid HLS media sequence");
            }
        } else if (line.front() != '#') {
            if (pending_variant) {
                variant.url = resolve_url(line, playlist_url);
                playlist.variants.push_back(std::move(variant));
                variant = HlsVariant{};
                pending_variant = false;
                continue;
            }
            const auto sequence = playlist.media_sequence + playlist.segments.size();
            playlist.segments.push_back({resolve_url(line, playlist_url),
                                         sequence});
        }
    }
    if (!has_header) throw std::runtime_error("Invalid HLS playlist: missing EXTM3U header");
    if (!has_sequence) playlist.media_sequence = 0;
    return playlist;
}

std::size_t select_hls_variant_index(const HlsPlaylist& playlist,
                                     const std::string& quality) {
    if (playlist.variants.empty()) {
        throw std::runtime_error("HLS master playlist has no variants");
    }
    const std::string selector = quality.empty() ? "auto" : quality;
    auto better = [](const HlsVariant& lhs, const HlsVariant& rhs) {
        if (lhs.bandwidth != rhs.bandwidth) return lhs.bandwidth > rhs.bandwidth;
        if (lhs.width != rhs.width) return lhs.width > rhs.width;
        return lhs.height > rhs.height;
    };
    if (selector == "auto" || selector == "best") {
        std::size_t best = 0;
        for (std::size_t i = 1; i < playlist.variants.size(); ++i) {
            if (better(playlist.variants[i], playlist.variants[best])) best = i;
        }
        return best;
    }
    if (selector == "worst") {
        std::size_t worst = 0;
        for (std::size_t i = 1; i < playlist.variants.size(); ++i) {
            if (better(playlist.variants[worst], playlist.variants[i])) worst = i;
        }
        return worst;
    }
    const auto x = selector.find('x');
    if (x != std::string::npos) {
        const auto wanted_width = parse_bandwidth(selector.substr(0, x));
        const auto wanted_height = parse_bandwidth(selector.substr(x + 1));
        for (std::size_t i = 0; i < playlist.variants.size(); ++i) {
            if (playlist.variants[i].width == wanted_width &&
                playlist.variants[i].height == wanted_height) {
                return i;
            }
        }
        throw std::runtime_error("HLS quality not available: " + selector);
    }
    try {
        const auto index = std::stoull(selector);
        if (index < playlist.variants.size()) return static_cast<std::size_t>(index);
    } catch (...) {
        // Fall through to named variants.
    }
    for (std::size_t i = 0; i < playlist.variants.size(); ++i) {
        if (playlist.variants[i].name == selector) return i;
    }
    throw std::runtime_error("Unknown HLS quality: " + selector);
}

HlsTransferSession::HlsTransferSession(TransferSessionParameters parameters,
                                       ResourceFetcher fetcher)
    : parameters_(std::move(parameters)), fetcher_(std::move(fetcher)) {
    if (!fetcher_) {
        const auto options = parameters_.options;
        const auto source_origin = origin_of(parameters_.url);
        fetcher_ = [options, source_origin](const std::string& url, const ChunkSink& sink,
                             const Cancelled& cancelled) {
            fetch_http(url, hls_options_for_url(url, source_origin, options),
                       sink, cancelled);
        };
    }
}

void HlsTransferSession::run(TransferEventEmitter& events,
                             TransferWriteBarrier& writes,
                             const std::function<bool()>& cancelled) {
    if (parameters_.output_path.empty()) {
        throw std::runtime_error("HLS output path is empty");
    }
    events.emit(TransferEventKind::Preparing);
    const std::filesystem::path output(parameters_.output_path);
    const auto temp_dir = output.parent_path() /
        (output.filename().string() + ".hls-" +
         std::to_string(parameters_.generation));
    std::error_code ec;
    std::filesystem::create_directories(temp_dir, ec);
    if (ec) throw std::runtime_error("Unable to create HLS staging directory: " + ec.message());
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
                throw std::runtime_error("Timed out waiting for an HLS data-flow slot");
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
                        throw std::runtime_error("Timed out waiting for HLS write-buffer capacity");
                    }
                }
                if (parameters_.bandwidth_budget &&
                    !parameters_.bandwidth_budget->consume(
                        amount, std::chrono::seconds(30), cancelled)) {
                    if (cancelled()) return false;
                    throw std::runtime_error("Timed out waiting for HLS bandwidth budget");
                }
                if (!sink(data + offset, amount)) return false;
                offset += amount;
            }
            return true;
        };
        fetcher_(url, budgeted_sink, cancelled);
    };
    const auto fetch_playlist = [&](const std::string& url, std::string& body) {
        fetch_resource(url, [&body](const std::uint8_t* data, std::size_t size) {
            constexpr std::size_t max_playlist_bytes = 8 * 1024 * 1024;
            if (size > max_playlist_bytes - body.size()) {
                throw std::runtime_error("HLS playlist exceeds 8 MiB limit");
            }
            body.append(reinterpret_cast<const char*>(data), size);
            return true;
        });
    };

    std::vector<std::filesystem::path> segment_files;
    std::atomic<Bytes> received{0};
    std::set<std::uint64_t> seen_sequences;
    std::uint32_t poll_seconds = 3;
    bool ended = false;
    bool live_seen = false;
    const bool recording_enabled = parameters_.options.hls_live_recording;

    auto merge_and_commit = [&]() -> bool {
        auto merged_path = temp_dir / "complete.part";
        std::ofstream merged(merged_path, std::ios::binary | std::ios::trunc);
        if (!merged) throw std::runtime_error("Unable to create HLS output");
        std::vector<char> buffer(64 * 1024);
        for (const auto& segment_path : segment_files) {
            std::ifstream segment(segment_path, std::ios::binary);
            if (!segment) throw std::runtime_error("Missing downloaded HLS segment");
            while (segment) {
                segment.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                const auto count = segment.gcount();
                if (count <= 0) break;
                if (!writes.write([&] {
                        merged.write(buffer.data(), count);
                        if (!merged) throw std::runtime_error("Unable to merge HLS segments");
                    })) return false;
            }
        }
        merged.close();
        std::string commit_error;
        bool committed = false;
        if (!writes.write([&] {
                committed = OutputCommitter::commit(merged_path.string(),
                                                    parameters_.output_path,
                                                    &commit_error);
            })) return false;
        if (!committed) {
            throw std::runtime_error("Unable to publish HLS output: " + commit_error);
        }
        return true;
    };

    // Live recording publishes what was collected when the user stops the
    // task. Ordinary VOD cancellation still discards staging files.
    auto finish_on_stop = [&]() {
        if (!recording_enabled || !live_seen || segment_files.empty()) return;
        if (!merge_and_commit()) return;
        const auto total = received.load();
        events.emit(TransferEventKind::OutputReady, total, total, 0,
                    parameters_.output_path);
    };
    while (!cancelled() && !ended) {
        std::string playlist_body;
        fetch_playlist(parameters_.url, playlist_body);
        if (cancelled()) {
            finish_on_stop();
            return;
        }
        auto playlist = parse_hls_playlist(playlist_body, parameters_.url);
        std::string media_playlist_url = parameters_.url;
        if (playlist.is_master) {
            const auto index = select_hls_variant_index(
                playlist, parameters_.options.hls_quality);
            media_playlist_url = playlist.variants[index].url;
            playlist_body.clear();
            fetch_playlist(media_playlist_url, playlist_body);
            if (cancelled()) {
                finish_on_stop();
                return;
            }
            playlist = parse_hls_playlist(playlist_body, media_playlist_url);
            if (playlist.is_master) {
                throw std::runtime_error("Selected HLS variant is another master playlist");
            }
        }
        poll_seconds = std::max<std::uint32_t>(1, playlist.target_duration_seconds / 2);
        ended = playlist.ended;
        live_seen = live_seen || !ended;

        std::vector<HlsMediaSegment> pending;
        for (auto& segment : playlist.segments) {
            if (seen_sequences.insert(segment.sequence).second) {
                pending.push_back(std::move(segment));
            }
        }
        if (pending.empty() && segment_files.empty() && ended) {
            throw std::runtime_error("HLS playlist has no media segments");
        }

        std::vector<std::filesystem::path> batch_files(pending.size());
        std::atomic<std::size_t> next{0};
        std::atomic<bool> failed{false};
        std::mutex error_mutex;
        std::string error;
        const auto workers = std::max<std::size_t>(1, std::min<std::size_t>(
            std::max<std::size_t>(1, pending.size()),
            std::max<std::uint32_t>(1, parameters_.max_connections)));
        std::vector<std::thread> threads;
        threads.reserve(workers);
        for (std::size_t worker = 0; worker < workers; ++worker) {
            threads.emplace_back([&, worker] {
                (void)worker;
                while (!cancelled() && !failed.load()) {
                    const auto index = next.fetch_add(1);
                    if (index >= pending.size()) return;
                    const auto ordered_index = segment_files.size() + index;
                    const auto path = temp_dir /
                        ("segment-" + std::to_string(ordered_index) + ".part");
                    std::ofstream file(path, std::ios::binary | std::ios::trunc);
                    if (!file) {
                        failed.store(true);
                        std::lock_guard<std::mutex> lock(error_mutex);
                        error = "Unable to create HLS segment staging file";
                        return;
                    }
                    try {
                        fetch_resource(pending[index].url,
                            [&](const std::uint8_t* data, std::size_t size) {
                                if (cancelled()) return false;
                                const bool accepted = writes.write([&] {
                                    file.write(reinterpret_cast<const char*>(data),
                                               static_cast<std::streamsize>(size));
                                    if (!file) throw std::runtime_error("Unable to write HLS segment");
                                });
                                if (!accepted) return false;
                                const auto total = received.fetch_add(size) + size;
                                events.emit(TransferEventKind::Progress, total, 0);
                                return true;
                            });
                        file.close();
                        if (!cancelled()) batch_files[index] = path;
                    } catch (const std::exception& exception) {
                        failed.store(true);
                        std::lock_guard<std::mutex> lock(error_mutex);
                        error = exception.what();
                        return;
                    }
                }
            });
        }
        for (auto& thread : threads) thread.join();
        if (cancelled()) {
            finish_on_stop();
            return;
        }
        if (failed.load()) throw std::runtime_error(error);
        segment_files.insert(segment_files.end(), batch_files.begin(), batch_files.end());

        if (!ended) {
            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::seconds(poll_seconds);
            while (!cancelled() && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    }
    if (cancelled()) {
        finish_on_stop();
        return;
    }
    if (!merge_and_commit()) return;
    events.emit(TransferEventKind::OutputReady, received.load(), received.load(), 0,
                parameters_.output_path);
    if (events.emit(TransferEventKind::Completed, received.load(), received.load())) {
        (void)OutputCommitter::complete(parameters_.output_path);
    }
}

}  // namespace falcon::protocols
