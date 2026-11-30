#pragma once

#include <falcon/download_task.hpp>

#include <memory>
#include <vector>

namespace falcon::cli {
struct CliArgs;
}  // namespace falcon::cli

int generate_summary(const std::vector<std::shared_ptr<falcon::DownloadTask>>& tasks);

/**
 * @brief 下载完成后的单发 swarm 公告（阻塞、无续租、无数据服务）
 *
 * 仅当传入 --swarm-server 时生效；成功完成且有真实落盘产物的任务同步
 * 算 sha256 后 announce 一次，随进程退出失效。公告失败只打 WARN，绝不
 * 改变下载退出码——调用方应先算好退出码再调用。
 */
void announce_p2sp_resources(
    const falcon::cli::CliArgs& args,
    const std::vector<std::shared_ptr<falcon::DownloadTask>>& tasks);
