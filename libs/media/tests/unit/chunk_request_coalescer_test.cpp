/**
 * @file chunk_request_coalescer_test.cpp
 * @brief MED-013 playback/download chunk coalescing tests
 */

#include <falcon/media/chunk_request_coalescer.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace falcon {
namespace {

ChunkKey key(const std::string& content, std::uint64_t version = 1,
             std::uint32_t index = 0) {
    return ChunkKey{content, version, index};
}

std::vector<std::uint8_t> payload(std::uint8_t seed, std::size_t size = 64) {
    std::vector<std::uint8_t> bytes(size);
    for (std::size_t i = 0; i < size; ++i) bytes[i] = static_cast<std::uint8_t>(seed + i);
    return bytes;
}

TEST(ChunkRequestCoalescerTest, SequentialPlaybackAndDownloadUseSingleUpstream) {
    int calls = 0;
    ChunkRequestCoalescer coalescer([&](const ChunkKey&) {
        ++calls;
        return ChunkFetchOutcome{true, payload(7), ""};
    });
    const auto k = key("content-a", 1, 3);
    const auto playback = coalescer.fetch(k, ChunkRequestor::Playback);
    const auto download = coalescer.fetch(k, ChunkRequestor::Download);
    ASSERT_TRUE(playback.success);
    ASSERT_TRUE(download.success);
    EXPECT_EQ(playback.bytes, download.bytes);
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(coalescer.upstream_request_count(k), 1u);
    EXPECT_EQ(coalescer.cache_hit_count(), 1u);
    const auto participants = coalescer.participants(k);
    ASSERT_EQ(participants.size(), 2u);
    EXPECT_EQ(participants[0], ChunkRequestor::Playback);
    EXPECT_EQ(participants[1], ChunkRequestor::Download);
    EXPECT_STREQ(chunk_requestor_name(participants[1]), "download");
}

TEST(ChunkRequestCoalescerTest, ConcurrentPlaybackAndDownloadRequestUpstreamOnce) {
    std::atomic<int> started{0};
    std::atomic<int> calls{0};
    ChunkRequestCoalescer coalescer([&](const ChunkKey&) {
        ++calls;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(3000);
        // Wait for every waiter to join the in-flight entry so the coalesced
        // waiter count is deterministic even under coverage instrumentation.
        while ((started.load() < 8 || coalescer.coalesced_waiter_count() < 7) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return ChunkFetchOutcome{true, payload(11), ""};
    });
    const auto k = key("content-b", 2, 0);
    std::vector<std::thread> threads;
    std::vector<ChunkFetchOutcome> outcomes(8);
    for (std::size_t i = 0; i < outcomes.size(); ++i) {
        threads.emplace_back([&, i] {
            started.fetch_add(1);
            outcomes[i] = coalescer.fetch(
                k, (i % 2 == 0) ? ChunkRequestor::Playback
                                : ChunkRequestor::Download);
        });
    }
    for (auto& t : threads) t.join();
    for (const auto& out : outcomes) {
        ASSERT_TRUE(out.success) << out.error;
        EXPECT_EQ(out.bytes, payload(11));
    }
    EXPECT_EQ(calls.load(), 1);
    EXPECT_EQ(coalescer.upstream_request_count(k), 1u);
    EXPECT_EQ(coalescer.coalesced_waiter_count(), 7u);
    EXPECT_EQ(coalescer.in_flight_count(), 0u);
}

TEST(ChunkRequestCoalescerTest, DifferentChunksVersionsAndContentsDoNotCoalesce) {
    int calls = 0;
    ChunkRequestCoalescer coalescer([&](const ChunkKey& k) {
        ++calls;
        return ChunkFetchOutcome{true, payload(static_cast<std::uint8_t>(k.chunk_index)), ""};
    });
    EXPECT_TRUE(coalescer.fetch(key("c", 1, 0), ChunkRequestor::Playback).success);
    EXPECT_TRUE(coalescer.fetch(key("c", 1, 1), ChunkRequestor::Download).success);
    EXPECT_TRUE(coalescer.fetch(key("c", 2, 0), ChunkRequestor::Download).success);
    EXPECT_TRUE(coalescer.fetch(key("d", 1, 0), ChunkRequestor::Playback).success);
    EXPECT_EQ(calls, 4);
    EXPECT_EQ(coalescer.upstream_request_count(), 4u);
    EXPECT_EQ(coalescer.coalesced_waiter_count(), 0u);
}

TEST(ChunkRequestCoalescerTest, CancelAbortsSharedRequestAndAllowsRetry) {
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    std::atomic<int> calls{0};
    ChunkRequestCoalescer coalescer([&](const ChunkKey&) {
        ++calls;
        entered.store(true);
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(500);
        while (!release.load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return ChunkFetchOutcome{true, payload(3), ""};
    });
    const auto k = key("cancel", 1, 0);
    std::atomic<int> cancelled{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&] {
            auto out = coalescer.fetch(k, ChunkRequestor::Playback);
            if (!out.success && out.error == "cancelled") cancelled.fetch_add(1);
        });
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(3000);
    // Wait for the leader and all three waiters to be inside fetch() before
    // cancelling; otherwise a late thread can observe the cached result.
    while ((!entered.load() || coalescer.coalesced_waiter_count() < 3) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    coalescer.cancel(k);
    release.store(true);
    for (auto& t : threads) t.join();
    EXPECT_EQ(cancelled.load(), 4);
    EXPECT_EQ(coalescer.in_flight_count(), 0u);
    EXPECT_TRUE(coalescer.fetch(k, ChunkRequestor::Download).success);
    EXPECT_EQ(coalescer.upstream_request_count(k), 2u);
}

TEST(ChunkRequestCoalescerTest, UpstreamFailureIsSharedAndRetryable) {
    std::atomic<int> calls{0};
    std::atomic<int> started{0};
    ChunkRequestCoalescer coalescer([&](const ChunkKey&) {
        if (++calls == 1) {
            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(3000);
            while (started.load() < 2 && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield();
            }
            // Give the second thread time to enter fetch() as a waiter under load.
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            return ChunkFetchOutcome{false, {}, "upstream_503"};
        }
        return ChunkFetchOutcome{true, payload(21), ""};
    });
    const auto k = key("fail", 1, 0);
    std::vector<ChunkFetchOutcome> outcomes(2);
    std::vector<std::thread> threads;
    for (std::size_t i = 0; i < outcomes.size(); ++i) {
        threads.emplace_back([&, i] {
            started.fetch_add(1);
            outcomes[i] = coalescer.fetch(
                k, i == 0 ? ChunkRequestor::Playback : ChunkRequestor::Download);
        });
    }
    for (auto& t : threads) t.join();
    for (const auto& out : outcomes) {
        EXPECT_FALSE(out.success);
        EXPECT_EQ(out.error, "upstream_503");
    }
    EXPECT_EQ(coalescer.upstream_request_count(k), 1u);
    EXPECT_EQ(coalescer.cached_result_count(), 0u);
    const auto retry = coalescer.fetch(k, ChunkRequestor::Playback);
    EXPECT_TRUE(retry.success) << retry.error;
    EXPECT_EQ(retry.bytes, payload(21));
    EXPECT_EQ(coalescer.upstream_request_count(k), 2u);
}

TEST(ChunkRequestCoalescerTest, InvalidateAndCacheBoundControlRefetch) {
    int calls = 0;
    ChunkRequestCoalescer coalescer([&](const ChunkKey&) {
        ++calls;
        return ChunkFetchOutcome{true, payload(9), ""};
    });
    coalescer.set_max_cached_results(2);
    const auto k1 = key("c1", 1, 0);
    const auto k2 = key("c2", 1, 0);
    const auto k3 = key("c3", 1, 0);
    EXPECT_TRUE(coalescer.fetch(k1, ChunkRequestor::Playback).success);
    EXPECT_TRUE(coalescer.fetch(k2, ChunkRequestor::Playback).success);
    EXPECT_TRUE(coalescer.fetch(k3, ChunkRequestor::Playback).success);
    EXPECT_EQ(coalescer.cached_result_count(), 2u);
    EXPECT_TRUE(coalescer.fetch(k1, ChunkRequestor::Download).success);
    EXPECT_EQ(coalescer.upstream_request_count(k1), 2u);
    EXPECT_TRUE(coalescer.fetch(k3, ChunkRequestor::Download).success);
    EXPECT_EQ(coalescer.upstream_request_count(k3), 1u);
    coalescer.invalidate(k3);
    EXPECT_TRUE(coalescer.fetch(k3, ChunkRequestor::Download).success);
    EXPECT_EQ(coalescer.upstream_request_count(k3), 2u);
}

TEST(ChunkRequestCoalescerTest, StressAcrossFiveKeysRequestsEachOnce) {
    std::atomic<int> calls{0};
    ChunkRequestCoalescer coalescer([&](const ChunkKey& k) {
        ++calls;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return ChunkFetchOutcome{true,
                                 payload(static_cast<std::uint8_t>(k.chunk_index)),
                                 ""};
    });
    std::vector<std::thread> threads;
    std::atomic<int> ok{0};
    for (int i = 0; i < 50; ++i) {
        threads.emplace_back([&, i] {
            const auto k = key("stress", 1, static_cast<std::uint32_t>(i % 5));
            const auto out = coalescer.fetch(
                k, (i % 2 == 0) ? ChunkRequestor::Playback
                                : ChunkRequestor::Download);
            if (out.success && out.bytes == payload(static_cast<std::uint8_t>(i % 5))) {
                ok.fetch_add(1);
            }
        });
    }
    for (auto& t : threads) t.join();
    EXPECT_EQ(ok.load(), 50);
    EXPECT_EQ(calls.load(), 5);
    EXPECT_EQ(coalescer.coalesced_waiter_count(), 45u);
    EXPECT_EQ(coalescer.in_flight_count(), 0u);
}

} // namespace
} // namespace falcon
