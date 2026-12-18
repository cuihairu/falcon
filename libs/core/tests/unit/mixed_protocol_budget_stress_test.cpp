#include <falcon/download_engine.hpp>
#include <falcon/protocol_handler.hpp>
#include <falcon/transfer_session.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;

enum class ScenarioProtocol : std::size_t { Http = 0, BitTorrent = 1, Hls = 2 };

struct BudgetStressState {
    std::mutex mutex;
    std::shared_ptr<falcon::DataFlowBudget> flow_budget;
    std::shared_ptr<falcon::PendingWriteBudget> write_budget;
    std::shared_ptr<falcon::BandwidthBudget> bandwidth_budget;
    std::atomic<std::size_t> peak_flows{0};
    std::atomic<std::size_t> active_writers{0};
    std::atomic<std::size_t> peak_writers{0};
    std::array<std::atomic<int>, 3> executions{};
};

void update_peak(std::atomic<std::size_t>& peak, std::size_t value) {
    auto observed = peak.load();
    while (observed < value &&
           !peak.compare_exchange_weak(observed, value)) {}
}

class BudgetStressSession final : public falcon::TransferSession {
public:
    BudgetStressSession(falcon::TransferSessionParameters parameters,
                        ScenarioProtocol protocol,
                        std::shared_ptr<BudgetStressState> state)
        : parameters_(std::move(parameters)), protocol_(protocol),
          state_(std::move(state)) {}

    const falcon::TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    Capabilities capabilities() const noexcept override {
        // Matches the current adapter contracts: BT has one native session
        // and cannot apply core per-peer flow or pending-write limits; HTTP
        // and HLS acquire individual streams and honor the shared write queue.
        if (protocol_ == ScenarioProtocol::BitTorrent) return {false, true, false};
        return {true, true, true};
    }

    void run(falcon::TransferEventEmitter& events,
             falcon::TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        constexpr falcon::Bytes kWireBytes = 32;
        const auto protocol_index = static_cast<std::size_t>(protocol_);
        ++state_->executions[protocol_index];

        std::optional<falcon::DataFlowBudget::Lease> flow;
        std::optional<falcon::PendingWriteBudget::Reservation> pending;
        if (protocol_ != ScenarioProtocol::BitTorrent) {
            flow = parameters_.flow_budget->acquire(
                parameters_.task.node_id + ":" +
                    std::to_string(parameters_.task.task_id),
                "shared-slow-disk-origin", 2s, cancelled,
                parameters_.flow_weight);
            if (!flow) throw std::runtime_error("flow budget timed out");
            update_peak(state_->peak_flows, parameters_.flow_budget->active());

            pending = parameters_.write_buffer_budget->reserve(
                kWireBytes, 2s, cancelled);
            if (!pending) throw std::runtime_error("write budget timed out");
        }

        if (!parameters_.bandwidth_budget->consume(kWireBytes, 2s, cancelled) &&
            !cancelled()) {
            throw std::runtime_error("bandwidth budget timed out");
        }

        if (protocol_ != ScenarioProtocol::BitTorrent) {
            const auto active = state_->active_writers.fetch_add(1) + 1;
            update_peak(state_->peak_writers, active);
            const bool wrote = writes.write([] {
                // Deterministic slow-disk stand-in: hold the receive reservation
                // while a serialized commit is in flight.
                std::this_thread::sleep_for(25ms);
            });
            state_->active_writers.fetch_sub(1);
            if (!wrote && !cancelled()) {
                throw std::runtime_error("write barrier rejected commit");
            }
            pending.reset();
            flow.reset();
        } else {
            // Native BitTorrent owns its disk path, but still reports real wire
            // bytes through the shared bandwidth accounting hook.
            std::this_thread::sleep_for(10ms);
        }

        if (cancelled()) return;
        events.emit(falcon::TransferEventKind::Progress,
                    kWireBytes, kWireBytes, kWireBytes);
        events.emit(falcon::TransferEventKind::Completed,
                    kWireBytes, kWireBytes);
    }

private:
    const falcon::TransferSessionParameters parameters_;
    ScenarioProtocol protocol_;
    std::shared_ptr<BudgetStressState> state_;
};

class BudgetStressHandler final : public falcon::IProtocolHandler,
                                  public falcon::ITransferSessionProvider {
public:
    BudgetStressHandler(ScenarioProtocol protocol,
                       std::shared_ptr<BudgetStressState> state)
        : protocol_(protocol), state_(std::move(state)) {}

    std::string protocol_name() const override {
        switch (protocol_) {
        case ScenarioProtocol::Http: return "http-budget-stress";
        case ScenarioProtocol::BitTorrent: return "bittorrent-budget-stress";
        case ScenarioProtocol::Hls: return "hls-budget-stress";
        }
        return "budget-stress";
    }

    std::vector<std::string> supported_schemes() const override {
        return {scheme()};
    }

    bool can_handle(const std::string& url) const override {
        return url.rfind(scheme() + "://", 0) == 0;
    }

    falcon::FileInfo get_file_info(const std::string& url,
                                   const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = scheme() + ".bin";
        info.total_size = 32;
        return info;
    }

    void download(falcon::DownloadTask::Ptr task,
                  falcon::IEventListener*) override {
        task->set_error("stress scenario must use TransferSession");
    }
    void pause(falcon::DownloadTask::Ptr) override {}
    void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void cancel(falcon::DownloadTask::Ptr) override {}

    std::unique_ptr<falcon::TransferSession> create_session(
        const falcon::TransferSessionParameters& parameters) override {
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (!state_->flow_budget) {
                state_->flow_budget = parameters.flow_budget;
                state_->write_budget = parameters.write_buffer_budget;
                state_->bandwidth_budget = parameters.bandwidth_budget;
            } else {
                EXPECT_EQ(state_->flow_budget.get(), parameters.flow_budget.get());
                EXPECT_EQ(state_->write_budget.get(),
                          parameters.write_buffer_budget.get());
                EXPECT_EQ(state_->bandwidth_budget.get(),
                          parameters.bandwidth_budget.get());
            }
        }
        return std::make_unique<BudgetStressSession>(parameters, protocol_, state_);
    }

private:
    std::string scheme() const {
        switch (protocol_) {
        case ScenarioProtocol::Http: return "http-stress";
        case ScenarioProtocol::BitTorrent: return "bt-stress";
        case ScenarioProtocol::Hls: return "hls-stress";
        }
        return "stress";
    }

    ScenarioProtocol protocol_;
    std::shared_ptr<BudgetStressState> state_;
};

TEST(MixedProtocolBudgetStressTest,
     HttpBitTorrentAndHlsAdvanceUnderSharedSlowDiskBudgets) {
    falcon::EngineConfig config;
    config.max_concurrent_tasks = 3;
    config.max_active_data_flows = 2;
    config.max_data_flows_per_task = 1;
    config.max_data_flows_per_host = 2;
    config.max_buffered_write_bytes = 48;
    config.write_buffer_low_watermark = 16;
    config.global_speed_burst = 64;

    falcon::DownloadEngine engine(config);
    auto state = std::make_shared<BudgetStressState>();
    engine.register_handler(std::make_unique<BudgetStressHandler>(
        ScenarioProtocol::Http, state));
    engine.register_handler(std::make_unique<BudgetStressHandler>(
        ScenarioProtocol::BitTorrent, state));
    engine.register_handler(std::make_unique<BudgetStressHandler>(
        ScenarioProtocol::Hls, state));

    const std::array<std::string, 3> urls = {
        "http-stress://origin/file",
        "bt-stress://swarm/file",
        "hls-stress://origin/playlist",
    };
    std::array<falcon::DownloadTask::Ptr, 3> tasks;
    for (std::size_t i = 0; i < urls.size(); ++i) {
        falcon::DownloadOptions options;
        options.output_directory = std::filesystem::temp_directory_path().string();
        options.output_filename = "mixed-budget-" + std::to_string(i) + ".bin";
        tasks[i] = engine.add_task(urls[i], options);
        ASSERT_TRUE(tasks[i]);
        ASSERT_TRUE(engine.start_task(tasks[i]->id()));
    }

    for (const auto& task : tasks) {
        ASSERT_TRUE(task->wait_for(5s));
        EXPECT_EQ(task->status(), falcon::TaskStatus::Completed)
            << task->error_message();
        EXPECT_EQ(task->downloaded_bytes(), 32U);
    }
    engine.wait_all();

    ASSERT_TRUE(state->flow_budget);
    ASSERT_TRUE(state->write_budget);
    ASSERT_TRUE(state->bandwidth_budget);
    EXPECT_EQ(state->flow_budget->active(), 0U);
    EXPECT_EQ(state->flow_budget->waiting(), 0U);
    EXPECT_EQ(state->write_budget->used_bytes(), 0U);
    EXPECT_LE(state->write_budget->peak_bytes(), 48U);
    EXPECT_EQ(state->write_budget->limit_bytes(), 48U);
    EXPECT_EQ(state->peak_flows.load(), 2U);
    EXPECT_LE(state->peak_writers.load(), 1U);
    EXPECT_EQ(state->bandwidth_budget->burst(), 64U);
    EXPECT_EQ(state->bandwidth_budget->consumed_bytes(), 96U);
    for (const auto& executions : state->executions) {
        EXPECT_EQ(executions.load(), 1);
    }
}

}  // namespace
