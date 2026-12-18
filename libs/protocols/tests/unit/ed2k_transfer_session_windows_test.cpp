// Winsock loopback coverage for the ED2K TransferSession path. The broader
// ED2K protocol fixture still uses POSIX poll/socket APIs; this focused test
// keeps pause/resume coverage runnable on Windows CI as well.

#include "ed2k_plugin.hpp"
#include "md4.hpp"

#include <falcon/download_engine.hpp>
#include <falcon/download_options.hpp>
#include <falcon/download_task.hpp>

#include <gtest/gtest.h>

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

using falcon::DownloadOptions;
using falcon::TaskStatus;
using falcon::protocols::ED2KHandler;

class WinsockRuntime {
public:
    WinsockRuntime() { ready_ = WSAStartup(MAKEWORD(2, 2), &data_) == 0; }
    ~WinsockRuntime() { if (ready_) WSACleanup(); }
    bool ready() const noexcept { return ready_; }

private:
    WSADATA data_{};
    bool ready_ = false;
};

WinsockRuntime& winsock_runtime() {
    static WinsockRuntime runtime;
    return runtime;
}

class Encoder {
public:
    void u8(std::uint8_t value) { bytes_.push_back(value); }
    void u16(std::uint16_t value) {
        u8(static_cast<std::uint8_t>(value));
        u8(static_cast<std::uint8_t>(value >> 8));
    }
    void u32(std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i)
            u8(static_cast<std::uint8_t>(value >> (8 * i)));
    }
    void raw(const void* data, std::size_t size) {
        const auto* first = static_cast<const std::uint8_t*>(data);
        bytes_.insert(bytes_.end(), first, first + size);
    }
    void string_tag(std::uint8_t name, const std::string& value) {
        u8(0x02);
        u16(1);
        u8(name);
        u16(static_cast<std::uint16_t>(value.size()));
        raw(value.data(), value.size());
    }
    const std::vector<std::uint8_t>& data() const { return bytes_; }

private:
    std::vector<std::uint8_t> bytes_;
};

bool send_all(SOCKET socket, const std::uint8_t* data, std::size_t size) {
    std::size_t sent = 0;
    while (sent < size) {
        const int amount = static_cast<int>((std::min)(
            size - sent, static_cast<std::size_t>((std::numeric_limits<int>::max)())));
        const int result = ::send(socket,
            reinterpret_cast<const char*>(data + sent), amount, 0);
        if (result <= 0) return false;
        sent += static_cast<std::size_t>(result);
    }
    return true;
}

bool read_all(SOCKET socket, std::uint8_t* data, std::size_t size) {
    std::size_t received = 0;
    while (received < size) {
        const int amount = static_cast<int>((std::min)(
            size - received, static_cast<std::size_t>((std::numeric_limits<int>::max)())));
        const int result = ::recv(socket,
            reinterpret_cast<char*>(data + received), amount, 0);
        if (result <= 0) return false;
        received += static_cast<std::size_t>(result);
    }
    return true;
}

bool read_packet(SOCKET socket, std::uint8_t& opcode,
                 std::vector<std::uint8_t>& payload) {
    std::uint8_t protocol = 0;
    if (!read_all(socket, &protocol, 1)) return false;
    std::uint32_t length = 0;
    if (protocol == 0xC5) {
        std::uint8_t size[2]{};
        if (!read_all(socket, size, sizeof(size))) return false;
        length = static_cast<std::uint32_t>(size[0]) |
                 (static_cast<std::uint32_t>(size[1]) << 8);
    } else {
        std::uint8_t size[4]{};
        if (!read_all(socket, size, sizeof(size))) return false;
        length = static_cast<std::uint32_t>(size[0]) |
                 (static_cast<std::uint32_t>(size[1]) << 8) |
                 (static_cast<std::uint32_t>(size[2]) << 16) |
                 (static_cast<std::uint32_t>(size[3]) << 24);
    }
    if (length == 0 || !read_all(socket, &opcode, 1)) return false;
    payload.assign(length - 1, 0);
    return payload.empty() || read_all(socket, payload.data(), payload.size());
}

bool send_packet(SOCKET socket, std::uint8_t opcode,
                 const std::vector<std::uint8_t>& payload) {
    Encoder header;
    header.u8(0xE3);
    header.u32(static_cast<std::uint32_t>(payload.size() + 1));
    std::vector<std::uint8_t> frame = header.data();
    frame.push_back(opcode);
    frame.insert(frame.end(), payload.begin(), payload.end());
    return send_all(socket, frame.data(), frame.size());
}

std::uint32_t read_u32(const std::vector<std::uint8_t>& bytes,
                       std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
           (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

class QueueControlledPeer {
public:
    explicit QueueControlledPeer(std::vector<std::uint8_t> payload)
        : payload_(std::move(payload)), hash_(falcon::protocols::ed2k::md4(payload_)) {
        if (!winsock_runtime().ready()) return;
        listener_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener_ == INVALID_SOCKET) return;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (::bind(listener_, reinterpret_cast<const sockaddr*>(&address),
                   sizeof(address)) != 0 || ::listen(listener_, 4) != 0) {
            close_listener();
            return;
        }
        int length = sizeof(address);
        if (::getsockname(listener_, reinterpret_cast<sockaddr*>(&address),
                          &length) != 0) {
            close_listener();
            return;
        }
        port_ = ntohs(address.sin_port);
        ready_ = true;
        worker_ = std::thread([this] { serve(); });
    }

    ~QueueControlledPeer() {
        stopping_.store(true);
        if (listener_ != INVALID_SOCKET) {
            SOCKET wake = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (wake != INVALID_SOCKET) {
                sockaddr_in address{};
                address.sin_family = AF_INET;
                address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                address.sin_port = htons(port_);
                (void)::connect(wake, reinterpret_cast<const sockaddr*>(&address),
                                sizeof(address));
                ::closesocket(wake);
            }
        }
        if (worker_.joinable()) worker_.join();
        close_listener();
    }

    bool ready() const noexcept { return ready_; }
    std::uint16_t port() const noexcept { return port_; }
    unsigned connections() const noexcept { return connections_.load(); }
    void release_queue() noexcept { queue_released_.store(true); }

private:
    void close_listener() {
        if (listener_ != INVALID_SOCKET) {
            ::closesocket(listener_);
            listener_ = INVALID_SOCKET;
        }
    }

    bool wait_for_connection() const {
        fd_set read_set;
        FD_ZERO(&read_set);
        FD_SET(listener_, &read_set);
        timeval timeout{0, 100000};
        return ::select(0, &read_set, nullptr, nullptr, &timeout) > 0;
    }

    void serve() {
        while (!stopping_.load()) {
            if (listener_ == INVALID_SOCKET || !wait_for_connection()) continue;
            const SOCKET client = ::accept(listener_, nullptr, nullptr);
            if (client == INVALID_SOCKET) continue;
            ++connections_;
            serve_client(client);
            ::closesocket(client);
        }
    }

    void serve_client(SOCKET client) {
        bool hello_seen = false;
        while (!stopping_.load()) {
            std::uint8_t opcode = 0;
            std::vector<std::uint8_t> payload;
            if (!read_packet(client, opcode, payload)) return;
            if (opcode == 0x01 && !hello_seen) {
                Encoder answer;
                answer.u8(16);
                const std::array<std::uint8_t, 16> empty_hash{};
                answer.raw(empty_hash.data(), empty_hash.size());
                answer.u32(0x7F000001u);
                answer.u16(4662);
                answer.u32(1);
                answer.string_tag(0x01, "falcon-winsock-peer");
                if (!send_packet(client, 0x18, answer.data())) return;
                const std::array<std::uint8_t, 8> info{
                    0xC5, 0x07, 0x00, 0x91, 0x40, 0x01, 0x00, 0x00};
                const std::array<std::uint8_t, 2> info_tail{0x00, 0x00};
                if (!send_all(client, info.data(), info.size()) ||
                    !send_all(client, info_tail.data(), info_tail.size())) return;
                hello_seen = true;
            } else if (opcode == 0x58) {
                Encoder name;
                name.raw(hash_.data(), hash_.size());
                name.u32(1);
                name.string_tag(0x01, "payload.bin");
                if (!send_packet(client, 0x59, name.data())) return;
                Encoder availability;
                availability.raw(hash_.data(), hash_.size());
                availability.u8(16);
                const std::array<std::uint8_t, 16> empty_hash{};
                availability.raw(empty_hash.data(), empty_hash.size());
                availability.u32(1);
                if (!send_packet(client, 0x58, availability.data())) return;
            } else if (opcode == 0x51) {
                Encoder hashset;
                hashset.raw(hash_.data(), hash_.size());
                hashset.u32(1);
                hashset.raw(hash_.data(), hash_.size());
                if (!send_packet(client, 0x52, hashset.data())) return;
            } else if (opcode == 0x54) {
                Encoder rank;
                rank.u16(queue_released_.load() ? 1 : 7);
                if (!send_packet(client, 0x5C, rank.data())) return;
                while (!stopping_.load() && !queue_released_.load()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    if (!queue_released_.load() &&
                        !send_packet(client, 0x5C, rank.data())) return;
                }
                if (stopping_.load()) return;
                if (!send_packet(client, 0x55, {})) return;
            } else if (opcode == 0x47 && payload.size() >= 40) {
                for (std::size_t i = 0; i < 3; ++i) {
                    const auto start = read_u32(payload, 16 + i * 4);
                    const auto end = read_u32(payload, 28 + i * 4);
                    if (end <= start || end > payload_.size()) continue;
                    Encoder part;
                    part.raw(hash_.data(), hash_.size());
                    part.u32(start);
                    part.u32(end);
                    part.raw(payload_.data() + start, end - start);
                    if (!send_packet(client, 0x46, part.data())) return;
                }
            }
        }
    }

    std::vector<std::uint8_t> payload_;
    std::array<std::uint8_t, 16> hash_{};
    SOCKET listener_ = INVALID_SOCKET;
    std::uint16_t port_ = 0;
    std::atomic<unsigned> connections_{0};
    std::atomic<bool> queue_released_{false};
    std::atomic<bool> stopping_{false};
    bool ready_ = false;
    std::thread worker_;
};

std::vector<std::uint8_t> make_payload(std::size_t size) {
    std::vector<std::uint8_t> data(size);
    for (std::size_t i = 0; i < size; ++i)
        data[i] = static_cast<std::uint8_t>((i * 31 + (i >> 8)) & 0xff);
    return data;
}

std::string hash_hex(const std::array<std::uint8_t, 16>& hash) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(hash.size() * 2);
    for (const auto value : hash) {
        result.push_back(digits[value >> 4]);
        result.push_back(digits[value & 0x0f]);
    }
    return result;
}

TEST(Ed2kTransferSessionWindowsTest,
     PauseClosesSessionAndResumeCompletesVerifiedOutput) {
    ASSERT_TRUE(winsock_runtime().ready());
    const auto payload = make_payload(300000);
    const auto hash = falcon::protocols::ed2k::md4(payload);
    QueueControlledPeer peer(payload);
    ASSERT_TRUE(peer.ready());

    static std::atomic<unsigned> next_id{1};
    const auto unique = std::to_string(next_id.fetch_add(1));
    const auto directory = std::filesystem::temp_directory_path() /
                          ("falcon-ed2k-winsock-" + unique);
    std::filesystem::create_directories(directory);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{directory};

    DownloadOptions options;
    options.output_directory = directory.string();
    options.output_filename = "payload.bin";
    const auto output = directory / options.output_filename;
    const std::string link = "ed2k://|file|payload.bin|" +
        std::to_string(payload.size()) + "|" + hash_hex(hash) +
        "|sources,127.0.0.1:" + std::to_string(peer.port()) + "|/";

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));

    const auto connect_deadline = std::chrono::steady_clock::now() +
                                  std::chrono::seconds(10);
    while (peer.connections() == 0 &&
           std::chrono::steady_clock::now() < connect_deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ASSERT_GT(peer.connections(), 0u);
    ASSERT_TRUE(engine.pause_task(task->id()));

    const auto pause_deadline = std::chrono::steady_clock::now() +
                                std::chrono::seconds(10);
    while (task->status() != TaskStatus::Paused &&
           std::chrono::steady_clock::now() < pause_deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ASSERT_EQ(TaskStatus::Paused, task->status()) << task->error_message();
    EXPECT_FALSE(std::filesystem::exists(output));

    peer.release_queue();
    ASSERT_TRUE(engine.resume_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(30)));
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();
    std::ifstream file(output, std::ios::binary);
    std::string actual;
    actual.assign(std::istreambuf_iterator<char>(file),
                  std::istreambuf_iterator<char>());
    ASSERT_EQ(payload.size(), actual.size());
    EXPECT_EQ(0, std::memcmp(payload.data(), actual.data(), payload.size()));
}

TEST(Ed2kTransferSessionWindowsTest,
     CancelWhileQueuedDoesNotPublishOutput) {
    ASSERT_TRUE(winsock_runtime().ready());
    const auto payload = make_payload(300000);
    const auto hash = falcon::protocols::ed2k::md4(payload);
    QueueControlledPeer peer(payload);
    ASSERT_TRUE(peer.ready());

    static std::atomic<unsigned> next_id{1000};
    const auto unique = std::to_string(next_id.fetch_add(1));
    const auto directory = std::filesystem::temp_directory_path() /
                          ("falcon-ed2k-winsock-cancel-" + unique);
    std::filesystem::create_directories(directory);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{directory};

    DownloadOptions options;
    options.output_directory = directory.string();
    options.output_filename = "payload.bin";
    const auto output = directory / options.output_filename;
    const std::string link = "ed2k://|file|payload.bin|" +
        std::to_string(payload.size()) + "|" + hash_hex(hash) +
        "|sources,127.0.0.1:" + std::to_string(peer.port()) + "|/";

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    const auto connect_deadline = std::chrono::steady_clock::now() +
                                  std::chrono::seconds(10);
    while (peer.connections() == 0 &&
           std::chrono::steady_clock::now() < connect_deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ASSERT_GT(peer.connections(), 0u);
    ASSERT_TRUE(engine.cancel_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(10)));
    EXPECT_EQ(TaskStatus::Cancelled, task->status());
    EXPECT_FALSE(std::filesystem::exists(output));
}

} // namespace
