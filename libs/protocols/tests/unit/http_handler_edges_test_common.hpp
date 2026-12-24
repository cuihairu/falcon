/**
 * @file http_handler_edges_test_common.hpp
 * @brief HTTP handler 边缘测试共享前奏（includes / 夹具 / 辅助）
 *
 * 由 http_handler_edges_test.cpp 抽出，供主文件与 _part2 两个 TU 共用；
 * 匿名 namespace 实体在每个 TU 各有一份内部副本。
 * @author Falcon Team
 */
#pragma once

#include "plugins/http/http_handler.hpp"

#include <falcon/download_engine.hpp>
#include <falcon/download_options.hpp>
#include <falcon/download_task.hpp>
#include <falcon/event_listener.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/file_hash.hpp>
#include <falcon/transfer_session.hpp>

#include <falcon/detail/injection.hpp>
#include "scripted_http_server.hpp"

#include <curl/curl.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <cstdint>
#include <iomanip>
#include <memory>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>
namespace {

using namespace falcon;
namespace fs = std::filesystem;

// 可编程 HTTP 测试服务器已抽取为共享基建（metalink 委托 e2e 同用）
using falcon::testscripts::FakeResponse;
using falcon::testscripts::RecordedRequest;
using HttpTestServer = falcon::testscripts::ScriptedHttpServer;

//==============================================================================
// 夹具与辅助
//==============================================================================

int uniqueSuffix() {
    static int counter = 0;
    // 熵源用 random_device 而非 pid+时钟:CI VM 的 steady_clock 粒度是
    // 粗的(毫秒级),pid*质数+时钟截断的跨进程同名概率在千级并行下
    // 不可忽略——同名 TempDir 会被并行进程的析构 remove_all 连树删掉,
    // 下载期间目录消失即静默改变被测行为(CI Coverage 两轮实证:并行
    // 进程删掉段 0 占位目录 → 分段全成功,"目录占用必须失败"的用例
    // 反而下载成功)。random_device 读内核熵池,与时钟粒度彻底解耦
    static const int base = [] {
        std::random_device rd;
        return static_cast<int>(rd() % 1000000000);
    }();
    return base + (counter++);
}

class TempDir {
public:
    TempDir() {
        path_ = fs::temp_directory_path() /
                ("falcon_http_edges_" + std::to_string(uniqueSuffix()));
        fs::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    const fs::path& path() const { return path_; }
    std::string file(const std::string& name) const { return (path_ / name).string(); }

private:
    fs::path path_;
};

std::string readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeFile(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
}

void writePartialVersion(const std::string& temp_path, const std::string& url,
                         std::uint64_t size, const std::string& etag) {
    std::ofstream out(temp_path + ".version", std::ios::binary | std::ios::trunc);
    const auto scope = FileHasher::calculate(url.data(), url.size(),
                                             HashAlgorithm::SHA256);
    out << size << ' ' << std::quoted(scope) << ' '
        << std::quoted("etag:" + etag) << '\n';
}

DownloadTask::Ptr makeTask(int id, const std::string& url, const std::string& output_path,
                           const DownloadOptions& options = {}) {
    auto task = std::make_shared<DownloadTask>(id, url, options);
    task->set_output_path(output_path);
    return task;
}

/// 可编程限速 listener：按查询次数返回预设值序列（末值无限重复）
class ScriptedSpeedListener : public IEventListener {
public:
    explicit ScriptedSpeedListener(std::vector<BytesPerSecond> limits)
        : limits_(std::move(limits)) {}

    BytesPerSecond query_speed_limit(TaskId) override {
        std::lock_guard<std::mutex> lock(mutex_);
        const size_t idx = calls_++;
        return idx < limits_.size() ? limits_[idx] : limits_.back();
    }

private:
    std::vector<BytesPerSecond> limits_;
    size_t calls_ = 0;
    std::mutex mutex_;
};

/// 进度观测 listener：记录全部 on_progress 快照（终态穿透断言用）
class ProgressRecorder : public IEventListener {
public:
    void on_progress(const ProgressInfo& info) override {
        std::lock_guard<std::mutex> lock(mutex_);
        updates_.push_back(info);
    }
    std::vector<ProgressInfo> updates() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return updates_;
    }

private:
    std::vector<ProgressInfo> updates_;
    mutable std::mutex mutex_;
};

class SharedBudgetListener : public IEventListener {
public:
    SharedBudgetListener()
        : flow_budget(std::make_shared<DataFlowBudget>(2, 1, 2))
        , pending_write_budget(std::make_shared<PendingWriteBudget>(1024, 512))
        , bandwidth_budget(std::make_shared<BandwidthBudget>(0, 64 * 1024)) {}

    TransferBudgetContext query_transfer_budgets(TaskId id) override {
        return {"http-test:" + std::to_string(id), 1,
                flow_budget, pending_write_budget, bandwidth_budget};
    }

    std::shared_ptr<DataFlowBudget> flow_budget;
    std::shared_ptr<PendingWriteBudget> pending_write_budget;
    std::shared_ptr<BandwidthBudget> bandwidth_budget;
};

//==============================================================================
// DLC-102c 迁移辅助：HTTP 旧执行入口（download/pause/resume/cancel）退出后，
// 边缘用例改走原生 TransferSession 或 DownloadEngine（内部 TaskManager
// 原生会话编排）。断言语义与旧入口一一对齐。
//==============================================================================

/// 原生流断点 sidecar（<out>.falcon.tmp.stream-checkpoint）：格式为
/// `prefix total "scope" "etag"`，scope = URL 范围指纹，etag 必须是带引号
/// 的强 ETag（read_http_stream_checkpoint 全项校验）。
void writeStreamCheckpoint(const std::string& temp_path, const std::string& url,
                           std::uint64_t prefix, std::uint64_t total,
                           const std::string& etag) {
    std::ofstream out(temp_path + ".stream-checkpoint", std::ios::binary |
                                                         std::ios::trunc);
    out << prefix << ' ' << total << ' '
        << std::quoted(FileHasher::calculate(url.data(), url.size(),
                                             HashAlgorithm::SHA256))
        << ' ' << std::quoted(etag) << '\n';
}

/// 以原生会话参数跑一次 HTTP 会话；run 抛出的异常原样上抛（EXPECT_THROW
/// 用），成功返回 false，cancelled 谓词为 true 时返回 true（静默返回）。
bool runHttpSession(protocols::HttpHandler& handler,
                    const TransferSessionParameters& parameters,
                    std::vector<TransferEvent>* collected = nullptr,
                    const std::function<bool()>& cancelled = {}) {
    auto session = handler.create_session(parameters);
    if (!session) throw std::logic_error("HTTP create_session returned null");
    TransferEventGate gate(
        parameters.task, parameters.generation,
        [&](const TransferEvent& event) {
            if (collected) collected->push_back(event);
        });
    TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    // 空谓词不能直接传给 run——会话入口无条件调用 cancelled()，
    // 空 std::function 会抛 bad_function_call
    const auto never = [] { return false; };
    session->run(emitter, writes,
                 cancelled ? cancelled : std::function<bool()>(never));
    return cancelled && cancelled();
}

/// 组装最小原生会话参数：单连接流式，URL/输出/选项来自任务形态。
TransferSessionParameters streamParameters(const std::string& task_name,
                                           TaskId id, const std::string& url,
                                           const std::string& output_path,
                                           const DownloadOptions& options,
                                           TaskGeneration generation = 1) {
    TransferSessionParameters parameters;
    parameters.task = TaskKey{task_name, id};
    parameters.generation = generation;
    parameters.url = url;
    parameters.output_path = output_path;
    parameters.options = options;
    parameters.options.max_connections = 1;
    parameters.file_info.url = url;
    return parameters;
}

/// 引擎内同步执行一次任务：add_task → start → wait，返回任务指针（失败时
/// 状态仍为 Failed，断言交由调用方）。engine 须已 register_handler。
/// listener 可选挂接（引擎内部状态变化经它同步回调；进度事件经引擎异步
/// 分发器到达）。
DownloadTask::Ptr runEngineTask(DownloadEngine& engine, const std::string& url,
                                const DownloadOptions& options,
                                const std::string& output_path,
                                IEventListener* listener = nullptr,
                                std::chrono::seconds timeout =
                                    std::chrono::seconds(30)) {
    auto task = engine.add_task(url, options);
    if (!task) return nullptr;
    task->set_output_path(output_path);
    if (listener) task->set_listener(listener);
    if (!engine.start_task(task->id())) return task;
    task->wait_for(timeout);
    return task;
}

} // namespace

class HttpHandlerEdgesTest : public ::testing::Test {
protected:
    void SetUp() override {
        server_ = std::make_unique<HttpTestServer>();
        server_->start();
        handler_ = std::make_unique<protocols::HttpHandler>();
    }
    void TearDown() override {
        handler_.reset();
        server_->stop();
    }

    HttpTestServer& server() { return *server_; }
    protocols::HttpHandler* handler() { return handler_.get(); }

private:
    std::unique_ptr<HttpTestServer> server_;
    std::unique_ptr<protocols::HttpHandler> handler_;
};
