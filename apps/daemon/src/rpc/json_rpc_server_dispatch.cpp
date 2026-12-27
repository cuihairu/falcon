#include <limits>
#include "json_rpc_server.hpp"
#include "application/download_task_service.hpp"
#include "json_rpc_server_detail.hpp"
#include "browse_service.hpp"  // falcon.listDir 族（NAS-011）
#include "search_service.hpp"  // falcon.search
#include "pairing_service.hpp" // falcon.pair* 族（NAS-012）
#include "device_connection_service.hpp"  // falcon.connection* 族（DDC-005a）
#include "transfer_service.hpp"  // falcon.transfer* 族（DDC-005b）
#include "rpc_transfer_transport.hpp"  // falcon.transferFrame 入站（UI-D2D-001）

#include <falcon/logger.hpp>
#include <falcon/detail/remove_output_file.hpp>
#include <falcon/protocols/builtin_handlers.hpp>
#include <falcon/protocols/fs_rename.hpp>

#include <falcon/task_files/trash_store.hpp>

#include <nlohmann/json.hpp>

#ifdef FALCON_HAS_SQLITE3
#include "storage/task_storage.hpp"
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace falcon::daemon::rpc {

using json = nlohmann::json;

JsonRpcServer::DispatchOutcome JsonRpcServer::dispatch_rpc(
    const std::string& method, nlohmann::json params) {
    // MCP tools/call 翻译层与 JSON-RPC 共用的方法分发（原 handle_jsonrpc 内联
    // lambda 提取）：token 容错剥离后按方法分发；业务错误以
    // {"error":{code,message}} 形状返回，由调用方决定映射为
    // JSON-RPC error 还是 MCP result.isError。
    // For system.multicall inner calls, some clients may redundantly include token again.
    detail::maybe_strip_token(params, auth_secret());

    if (method == "system.listMethods") {
        return json::array({
            "falcon.task.create",
            "falcon.task.pause",
            "falcon.task.pauseAll",
            "falcon.task.resume",
            "falcon.task.resumeAll",
            "falcon.task.cancel",
            "falcon.daemon.shutdown",
            "falcon.task.get",
            "falcon.task.active",
            "falcon.task.waiting",
            "falcon.task.stopped",
            "falcon.task.files",
            "falcon.task.sources",
            "falcon.task.options",
            "falcon.daemon.options",
            "falcon.daemon.configure",
            "falcon.task.setPriority",
            "falcon.daemon.stats",
            "falcon.daemon.version",
            "falcon.daemon.session",
            "falcon.history.clear",
            "falcon.history.remove",
            "falcon.stopSeeding",
            "falcon.renameTask",
            "falcon.moveTask",
            "falcon.purgeTask",
            "falcon.trashTask",
            "falcon.trashList",
            "falcon.trashRestore",
            "falcon.trashPurge",
            "falcon.trashClear",
            "falcon.swarm.status",
            "falcon.swarm.setShare",
            "falcon.listDir",
            "falcon.listStorages",
            "falcon.listStorageDir",
            "falcon.pairStart",
            "falcon.pairStatus",
            "falcon.pairConfirm",
            "falcon.pairCancel",
            "falcon.pairRemoveDevice",
            "falcon.pairExchange",
            "falcon.pairEnter",
            "falcon.connectionStatus",
            "falcon.connectionProbe",
            "falcon.connectionCheck",
            "falcon.transferSubmit",
            "falcon.transferStatus",
            "falcon.transferCancel",
            "falcon.transferFrame",
            "falcon.search",
            "system.listMethods",
            "system.multicall",
        });
    }

    if (method == "system.multicall") {
        if (!params.is_array() || params.empty() || !params[0].is_array()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        json results = json::array();
        for (const auto& call : params[0]) {
            // 非对象或缺失字符串 methodName 的条目不是合法调用（JSON-RPC 2.0）
            if (!call.is_object() || !call.contains("methodName") ||
                !call["methodName"].is_string()) {
                results.push_back(json{{"code", -32600}, {"message", "Invalid Request"}});
                continue;
            }
            const std::string cm = call.value("methodName", "");
            json cp = call.value("params", json::array());
            auto outcome = dispatch_rpc(cm, cp);
            if (std::holds_alternative<DispatchFailure>(outcome)) {
                const auto& failure = std::get<DispatchFailure>(outcome);
                results.push_back(json{{"code", failure.code},
                                       {"message", failure.message}});
            } else {
                results.push_back(json::array({std::get<json>(outcome)}));
            }
        }
        return results;
    }

    if (method == "falcon.daemon.version") {
        // SNIFF-002: 能力必须来自当前二进制实际编译进的协议处理器，
        // 不能由扩展按“约定”假定。describe_builtin_protocols() 在
        // FALCON_ENABLE_HLS 关闭时也返回 hls 条目，但 compiled_in=false。
        bool hls_compiled = false;
        bool dash_compiled = false;
        for (const auto& protocol : describe_builtin_protocols()) {
            if (protocol.protocol == "hls" && protocol.compiled_in) hls_compiled = true;
            if (protocol.protocol == "dash" && protocol.compiled_in) dash_compiled = true;
        }
        json features = json::array({"jsonrpc", "asyncdns", "https"});
        if (hls_compiled) {
            features.push_back("hls-master-playlist");
            features.push_back("extensionless-playlist");
        }
        if (dash_compiled) features.push_back("dash-track-selection");
        json out;
        out["version"] = "0.1.0";
        out["enabledFeatures"] = std::move(features);
        out["mediaCapabilities"] = {
            {"hlsMasterPlaylist", hls_compiled},
            {"extensionlessHlsPlaylist", hls_compiled},
            {"dashTrackSelection", dash_compiled},
            {"extensionlessDashPlaylist", dash_compiled},
        };
        return out;
    }

    if (method == "falcon.daemon.session") {
        return json{{"sessionId", session_id_}};
    }

    if (method == "falcon.task.pauseAll" || method == "falcon.task.resumeAll") {
#ifdef FALCON_HAS_SQLITE3
        std::vector<falcon::TaskId> affected;
        if (storage_) {
            // pause 对 Downloading 任务经 handler 异步生效，回读有竞态；
            // 先收集受影响任务，操作后按任务状态直接落目标状态
            if (method == "falcon.task.pauseAll") {
                for (const auto& t : engine_->get_active_tasks()) {
                    if (t) affected.push_back(t->id());
                }
            } else {
                for (const auto& t :
                     engine_->get_tasks_by_status(falcon::TaskStatus::Paused)) {
                    if (t) affected.push_back(t->id());
                }
            }
        }
#endif
        if (method == "falcon.task.pauseAll") {
            engine_->pause_all();
        } else {
            engine_->resume_all();
        }
#ifdef FALCON_HAS_SQLITE3
        if (storage_) {
            if (method == "falcon.task.pauseAll") {
                for (auto id : affected) {
                    if (!storage_->update_status(id, TaskStatus::Paused)) {
                        return DispatchFailure{-32000,
                            "Pause applied in memory, but persistence failed; restart may recover the previous states"};
                    }
                }
            } else {
                // 恢复经任务队列重新入队，RPC 返回时通常为 Pending，
                // 后续状态变化由持久化监听器异步修正
                for (auto id : affected) {
                    if (auto t = engine_->get_task(id)) {
                        if (!storage_->update_status(id, t->status())) {
                            return DispatchFailure{-32000,
                                "Resume applied in memory, but persistence failed; restart may recover the previous states"};
                        }
                    }
                }
            }
        }
#endif
        return "OK";
    }

    if (method == "falcon.daemon.shutdown") {
        FALCON_LOG_WARN_STREAM("Daemon shutdown requested via JSON-RPC (" << method << ")");
        if (shutdown_handler_) {
            shutdown_handler_();
        } else {
            FALCON_LOG_WARN_STREAM("No shutdown handler registered; ignoring " << method);
        }
        return "OK";
    }

    if (method == "falcon.history.clear") {
        std::lock_guard<std::mutex> lock(task_file_mutex_);
#ifdef FALCON_HAS_SQLITE3
        if (storage_) {
            for (auto status : {falcon::TaskStatus::Completed, falcon::TaskStatus::Failed,
                                falcon::TaskStatus::Cancelled}) {
                for (const auto& record : storage_->get_tasks_by_status(status)) {
                    if (!storage_->delete_task(record.id)) {
                        return DispatchFailure{-32000,
                            "Purge partially changed storage; remaining engine tasks were retained"};
                    }
                }
            }
        }
#endif
        engine_->remove_finished_tasks();
        return "OK";
    }

    if (method == "falcon.daemon.options") {
        json out;
        out["max-overall-download-limit"] = std::to_string(engine_->get_global_speed_limit());
        out["max-overall-upload-limit"] =
            std::to_string(engine_->get_global_upload_speed_limit());
        out["max-concurrent-downloads"] = std::to_string(engine_->get_max_concurrent_tasks());
        // daemon 没有全局默认下载目录的概念（addUri 逐任务指定），保持 RPC 键位存在
        out["dir"] = "";
        return out;
    }

    if (method == "falcon.task.setPriority") {
        // params = [gid, priority]；priority 用 falcon::TaskPriority 的数值
        // （0=Low 1=Normal 2=High 3=Critical），
        // 这是 Falcon 客户端约定
        if (!params.is_array() || params.size() < 2 || !params[0].is_string() ||
            (!params[1].is_number_integer() && !params[1].is_string())) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        auto tid = detail::gid_to_task_id(params[0].get<std::string>());
        if (!tid) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        int value = -1;
        try {
            value = params[1].is_number_integer()
                        ? params[1].get<int>()
                        : std::stoi(params[1].get<std::string>());
        } catch (const std::exception&) {
            return DispatchFailure{-32602, "Invalid priority"};
        }
        if (value < 0 || value > 3) {
            return DispatchFailure{1, "Priority must be 0..3"};
        }
        auto task = engine_->get_task(*tid);
        if (!task) {
            return DispatchFailure{2, "Task not found"};
        }
        engine_->adjust_task_priority(
            *tid, static_cast<falcon::TaskPriority>(value));
        return detail::task_id_to_gid(*tid);
    }

    if (method == "falcon.stopSeeding") {
        // Falcon 扩展：params = [gid]——请求任务停止做种（BitTorrent）。
        // 置粘性标志，BT 监控循环下一 tick 与策略达标同路径收口。
        // 错误码约定：1 = 任务不支持做种（非 BT/未在做种），2 = gid 不存在
        if (!params.is_array() || params.empty() || !params[0].is_string()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        auto tid = detail::gid_to_task_id(params[0].get<std::string>());
        if (!tid) {
            return DispatchFailure{2, "Task not found"};
        }
        auto task = engine_->get_task(*tid);
        if (!task) {
            return DispatchFailure{2, "Task not found"};
        }
        const auto seed = task->get_seed_info();
        if (!seed.seeding_active) {
            return DispatchFailure{1, "Task is not seeding"};
        }
        task->request_stop_seeding();
        return detail::task_id_to_gid(*tid);
    }

    if (method == "falcon.renameTask") {
        std::lock_guard<std::mutex> lock(task_file_mutex_);
        // Falcon 扩展：params = [gid, newFilename]——重命名已完成任务的
        // 成品文件（todo UI-DL-006）。磁盘改名（sharing violation 重试）
        // 与任务记录路径同步更新，重启保持。仅收已完成任务。
        // 错误码约定：1 = 非法文件名/目标已存在，2 = gid 不存在，
        // 3 = 任务未完成，4 = 磁盘改名失败
        if (!params.is_array() || params.size() != 2 ||
            !params[0].is_string() || !params[1].is_string()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        const auto tid = detail::gid_to_task_id(params[0].get<std::string>());
        if (!tid) {
            return DispatchFailure{2, "Task not found"};
        }
        const std::string new_filename = params[1].get<std::string>();
        if (new_filename.empty() ||
            new_filename.find('/') != std::string::npos ||
            new_filename.find('\\') != std::string::npos) {
            return DispatchFailure{1, "Invalid filename"};
        }

        // 当前成品路径：引擎内存态优先，storage 记录回落（重启后只有记录）
        std::string current_path;
        auto task = engine_->get_task(*tid);
        if (task) {
            current_path = task->output_path();
        }
#ifdef FALCON_HAS_SQLITE3
        std::optional<TaskRecord> record;
        if ((!task || current_path.empty()) && storage_) {
            record = storage_->get_task(*tid);
            if (record && current_path.empty()) {
                current_path = record->output_path;
            }
        }
#endif
        if (current_path.empty()) {
            return DispatchFailure{2, "Task not found"};
        }

        if (task && task->status() != falcon::TaskStatus::Completed) {
            return DispatchFailure{3, "Task is not completed"};
        }
        if (!task) {
#ifdef FALCON_HAS_SQLITE3
            if (!record || record->status != falcon::TaskStatus::Completed) {
                return DispatchFailure{3, "Task is not completed"};
            }
#endif
        }

        const std::filesystem::path current(current_path);
        const std::filesystem::path target = current.parent_path() / new_filename;
        if (target == current ||
            std::filesystem::exists(std::filesystem::symlink_status(target))) {
            return DispatchFailure{1, "Invalid filename or target already exists"};
        }
        const auto renamed = falcon::protocols::detail::rename_with_retry(current, target);
        if (!renamed.ok) {
            return DispatchFailure{4, renamed.error};
        }

        // 双源同步：引擎内存路径 + storage 记录（engine_ids 内的任务同样
        // 有记录——addUri 落库路径写显式 id）
        if (task) {
            task->set_output_path(target.string());
        }
#ifdef FALCON_HAS_SQLITE3
        if (storage_) {
            if (auto stored = storage_->get_task(*tid)) {
                stored->output_path = target.string();
                (void)storage_->update_task(*tid, *stored);
            }
        }
#endif
        return detail::task_id_to_gid(*tid);
    }

    if (method == "falcon.moveTask") {
        std::lock_guard<std::mutex> lock(task_file_mutex_);
        // Falcon 扩展：params = [gid, targetDir]——移动已完成任务的成品
        // 文件到目标目录（todo UI-DL-009）。rename 优先，跨卷（EXDEV/
        // ERROR_NOT_SAME_DEVICE）走 copy+删除 回退（move_with_fallback）；
        // 目标目录不存在时创建；绝不覆盖既有文件；磁盘移动与任务记录
        // 路径同步更新，重启保持。仅收已完成任务。路径以 daemon 所在
        // 机器为准。错误码约定：1 = 非法目标目录/目标已存在，
        // 2 = gid 不存在，3 = 任务未完成，4 = 磁盘移动失败
        if (!params.is_array() || params.size() != 2 ||
            !params[0].is_string() || !params[1].is_string()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        const auto tid = detail::gid_to_task_id(params[0].get<std::string>());
        if (!tid) {
            return DispatchFailure{2, "Task not found"};
        }
        const std::string target_dir = params[1].get<std::string>();
        if (target_dir.empty()) {
            return DispatchFailure{1, "Invalid target directory"};
        }

        // 当前成品路径：引擎内存态优先，storage 记录回落（重启后只有记录）
        std::string current_path;
        auto task = engine_->get_task(*tid);
        if (task) {
            current_path = task->output_path();
        }
#ifdef FALCON_HAS_SQLITE3
        std::optional<TaskRecord> record;
        if ((!task || current_path.empty()) && storage_) {
            record = storage_->get_task(*tid);
            if (record && current_path.empty()) {
                current_path = record->output_path;
            }
        }
#endif
        if (current_path.empty()) {
            return DispatchFailure{2, "Task not found"};
        }

        if (task && task->status() != falcon::TaskStatus::Completed) {
            return DispatchFailure{3, "Task is not completed"};
        }
        if (!task) {
#ifdef FALCON_HAS_SQLITE3
            if (!record || record->status != falcon::TaskStatus::Completed) {
                return DispatchFailure{3, "Task is not completed"};
            }
#endif
        }

        const std::filesystem::path current(current_path);
        const std::filesystem::path target =
            std::filesystem::path(target_dir) / current.filename();
        // 同目录移动同样命中 exists 检查（target == current 且在盘上）
        if (std::filesystem::exists(std::filesystem::symlink_status(target))) {
            return DispatchFailure{1, "Invalid target directory or target already exists"};
        }
        std::error_code mkdir_ec;
        std::filesystem::create_directories(target.parent_path(), mkdir_ec);
        if (mkdir_ec) {
            return DispatchFailure{1, "Invalid target directory: " + mkdir_ec.message()};
        }
        const auto moved = falcon::protocols::detail::move_with_fallback(current, target);
        if (!moved.ok) {
            // 失败收口：源文件原地完好（copy 成功但源删除失败时目标已在、
            // 源还在），任务路径不得更新
            return DispatchFailure{4, moved.error};
        }

        // 双源同步：引擎内存路径 + storage 记录
        if (task) {
            task->set_output_path(target.string());
        }
#ifdef FALCON_HAS_SQLITE3
        if (storage_) {
            if (auto stored = storage_->get_task(*tid)) {
                stored->output_path = target.string();
                (void)storage_->update_task(*tid, *stored);
            }
        }
#endif
        return detail::task_id_to_gid(*tid);
    }

    // ---- 回收站族（todo UI-DL-011）：软删除/还原/到期清理，路径以
    // daemon 所在机器为准。store 未注入（无 sqlite 或未接线）报 -32603。
    // 条目 id = 原任务 id，RPC 侧一律以 gid 十六进制串传递
    if (method.rfind("falcon.trash", 0) == 0) {
        if (!trash_store_) {
            return DispatchFailure{-32603, "Trash store unavailable"};
        }
    }

    if (method == "falcon.trashTask" || method == "falcon.purgeTask") {
        std::lock_guard<std::mutex> lock(task_file_mutex_);
        const bool permanent = method == "falcon.purgeTask";
        // params = [gid]——任务移出列表进回收站：活动任务先取消，仅
        // Completed 且成品在位才把文件移入回收站目录（取消/失败半成品
        // 只记录不移动），storage 记录删除。错误码：2 = gid 不存在，
        // 3 = 引擎移除失败（任务仍在列表可重试）
        if (!params.is_array() || params.size() != 1 || !params[0].is_string()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        const auto tid = detail::gid_to_task_id(params[0].get<std::string>());
        if (!tid) {
            return DispatchFailure{2, "Task not found"};
        }
        auto task = engine_->get_task(*tid);
#ifdef FALCON_HAS_SQLITE3
        std::optional<TaskRecord> record;
        if (storage_) {
            record = storage_->get_task(*tid);
        }
#else
        std::optional<TaskRecord> record;
#endif
        if (!task && !record) {
            return DispatchFailure{2, "Task not found"};
        }

        // 条目元数据：引擎内存态优先，storage 记录回落
        falcon::TrashEntry entry;
        entry.id = static_cast<std::uint64_t>(*tid);
        bool was_active = false;
        falcon::TaskStatus status = falcon::TaskStatus::Cancelled;
        if (task) {
            entry.url = task->url();
            entry.output_path = task->output_path();
            entry.total_bytes = static_cast<std::uint64_t>(task->total_bytes());
            status = task->status();
            was_active = !task->is_finished();
        }
#ifdef FALCON_HAS_SQLITE3
        if (record) {
            if (entry.url.empty()) entry.url = record->url;
            if (entry.output_path.empty()) entry.output_path = record->output_path;
            if (entry.total_bytes == 0) {
                entry.total_bytes = static_cast<std::uint64_t>(record->total_bytes);
            }
            if (!task) status = record->status;
        }
#endif
        if (permanent) {
            if (task && (task->get_seed_info().seeding_active ||
                         (was_active && !engine_->cancel_task(*tid) && !task->is_finished()))) {
                return DispatchFailure{3, "Stop the task or seeding before deleting it"};
            }
            if (status == falcon::TaskStatus::Completed) {
                const auto error = falcon::detail::remove_output_file(entry.output_path);
                if (!error.empty()) {
                    return DispatchFailure{4, error};
                }
            }
#ifdef FALCON_HAS_SQLITE3
            if (record && !storage_->delete_task(*tid)) {
                return DispatchFailure{-32000,
                    "Output file was deleted, but stored task removal failed; task record was retained"};
            }
#endif
            if (task && !engine_->remove_task(*tid)) {
#ifdef FALCON_HAS_SQLITE3
                if (record && storage_->create_task(*record) != *tid) {
                    return DispatchFailure{-32000,
                        "Output file was deleted; engine removal and stored record compensation failed"};
                }
#endif
                return DispatchFailure{3,
                    "Output file was deleted; task removal failed and stored record was restored when available"};
            }
            return detail::task_id_to_gid(*tid);
        }
        entry.file_name = std::filesystem::path(entry.output_path).filename().string();
        if (status == falcon::TaskStatus::Completed) {
            entry.status = "completed";
        } else if (status == falcon::TaskStatus::Failed) {
            entry.status = "failed";
        } else {
            entry.status = "cancelled";
        }

        // 先登记回收站，再移除引擎和存储记录。任何前置失败均保留可见
        // 任务/记录；删除后续步骤失败时尝试还原回收站条目与文件。
        entry.deleted_at = std::chrono::duration_cast<std::chrono::seconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
        std::string move_file;
        std::error_code file_ec;
        if (entry.status == "completed" && !entry.output_path.empty()
            && std::filesystem::is_regular_file(entry.output_path, file_ec)) {
            move_file = entry.output_path;
        }
        if (!trash_store_->add(entry, move_file)) {
            return DispatchFailure{-32000,
                "Could not persist trash entry; task remains available"};
        }

        if (task) {
            if (was_active) {
                (void)engine_->cancel_task(*tid);
            }
            if (!engine_->remove_task(*tid)) {
                const auto restored = trash_store_->restore(entry.id);
                return DispatchFailure{3, restored
                    ? "Failed to remove task; trash entry was rolled back"
                    : "Failed to remove task and trash rollback failed; entry remains recoverable"};
            }
        }
#ifdef FALCON_HAS_SQLITE3
        if (record && !storage_->delete_task(*tid)) {
            const auto restored = trash_store_->restore(entry.id);
            return DispatchFailure{-32000, restored
                ? "Failed to remove stored task; trash entry was rolled back"
                : "Failed to remove stored task and trash rollback failed; entry remains recoverable"};
        }
#endif
        return detail::task_id_to_gid(*tid);
    }

    if (method == "falcon.trashList") {
        // params = []——回收站条目快照（id/gid/元数据/暂存路径/删除时刻）
        auto entries = trash_store_->list();
        json out = json::array();
        for (const auto& e : entries) {
            out.push_back(json{
                {"id", e.id},
                {"gid", detail::task_id_to_gid(falcon::TaskId{e.id})},
                {"url", e.url},
                {"outputPath", e.output_path},
                {"fileName", e.file_name},
                {"totalBytes", e.total_bytes},
                {"status", e.status},
                {"fileInTrash", e.file_in_trash},
                {"trashFilePath", e.trash_file_path},
                {"deletedAt", e.deleted_at},
            });
        }
        return out;
    }

    if (method == "falcon.trashRestore") {
        // params = [gid]——文件移回原位（父目录自动创建、同名 ".N" 去重），
        // 条目删除。任务记录不重建（桌面侧同语义）。错误码：2 = 条目不存在
        if (!params.is_array() || params.size() != 1 || !params[0].is_string()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        const auto tid = detail::gid_to_task_id(params[0].get<std::string>());
        if (!tid) {
            return DispatchFailure{2, "Trash entry not found"};
        }
        auto restored = trash_store_->restore(static_cast<std::uint64_t>(*tid));
        if (!restored) {
            return DispatchFailure{2, "Could not restore trash entry"};
        }
        return *restored;
    }

    if (method == "falcon.trashPurge") {
        // params = [gid]——彻底删除：回收站文件 + 条目一并清除。
        // 错误码：2 = 条目不存在
        if (!params.is_array() || params.size() != 1 || !params[0].is_string()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        const auto tid = detail::gid_to_task_id(params[0].get<std::string>());
        if (!tid || !trash_store_->purge(static_cast<std::uint64_t>(*tid))) {
            return DispatchFailure{2, "Trash entry not found"};
        }
        return true;
    }

    if (method == "falcon.trashClear") {
        // params = []——清空回收站全部条目与文件，返回清除条数
        return trash_store_->clear();
    }

    if (method == "falcon.swarm.status") {
        // Falcon 扩展（§16.5）：announcer 快照。处理器由 main 注入——
        // FALCON_HAS_SWARM 缺席（未链 swarm client）时未注册，报 -32603
        if (!swarm_status_handler_) {
            return DispatchFailure{-32603, "Swarm announcer unavailable"};
        }
        return swarm_status_handler_();
    }

    if (method == "falcon.swarm.setShare") {
        // Falcon 扩展（§16.5）：params = [{enabled: bool}]——运行期共享
        // 开关（与 SIGHUP 热更同语义：翻关全量 retract，announcer 不停机）
        if (!swarm_share_handler_) {
            return DispatchFailure{-32603, "Swarm announcer unavailable"};
        }
        if (!params.is_array() || params.empty() || !params[0].is_object() ||
            !params[0].contains("enabled") || !params[0]["enabled"].is_boolean()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        return swarm_share_handler_(params[0]["enabled"].get<bool>());
    }

    if (method == "falcon.listDir" || method == "falcon.listStorages"
        || method == "falcon.listStorageDir") {
        // Web 端目录浏览（todo NAS-011）：服务由 main 注入——未注入
        //（未配置 browse 节或旧构建）时报 -32603，与 trash 族同语义
        if (!browse_service_) {
            return DispatchFailure{-32603, "Browse service unavailable"};
        }
        if (method == "falcon.listDir") return browse_service_->list_downloads_dir(params);
        if (method == "falcon.listStorages") return browse_service_->list_storages(params);
        return browse_service_->list_storage_dir(params);
    }

    if (method == "falcon.search") {
        // 资源搜索：服务由 main 在 search.enabled=true 时注入——未注入
        //（默认关）时报 -32603，不向第三方搜索站发任何外网请求
        if (!search_service_) {
            return DispatchFailure{-32603, "Search service unavailable"};
        }
        return search_service_->search(params);
    }

    if (method == "falcon.pairStart" || method == "falcon.pairStatus"
        || method == "falcon.pairConfirm" || method == "falcon.pairCancel"
        || method == "falcon.pairRemoveDevice"
        || method == "falcon.pairExchange"
        || method == "falcon.pairEnter") {
        // Web 端设备配对（todo NAS-012）：服务由 main 注入——未注入
        //（旧构建）时报 -32603，与 browse 族同语义
        if (!pairing_service_) {
            return DispatchFailure{-32603, "Pairing service unavailable"};
        }
        if (method == "falcon.pairStart") return pairing_service_->start_pairing(params);
        if (method == "falcon.pairStatus") return pairing_service_->pair_status(params);
        if (method == "falcon.pairConfirm") return pairing_service_->confirm_pairing(params);
        if (method == "falcon.pairCancel") return pairing_service_->cancel_pairing(params);
        if (method == "falcon.pairExchange") return pairing_service_->pair_exchange(params);
        if (method == "falcon.pairEnter") return pairing_service_->pair_enter(params);
        return pairing_service_->remove_device(params);
    }

    if (method == "falcon.connectionStatus" || method == "falcon.connectionProbe"
        || method == "falcon.connectionCheck") {
        // 设备连接状态（todo DDC-005a）：服务由 main 注入——未注入
        //（旧构建）时报 -32603，与 browse/pair 族同语义
        if (!device_connection_service_) {
            return DispatchFailure{-32603, "Device connection service unavailable"};
        }
        if (method == "falcon.connectionStatus") {
            return device_connection_service_->connection_status(params);
        }
        if (method == "falcon.connectionCheck") {
            // UI-D2D-001：按台账 endpoint 的 RPC 可达性探活（在线探针）
            return device_connection_service_->check_device(params);
        }
        return device_connection_service_->probe_device(params);
    }

    if (method == "falcon.transferSubmit" || method == "falcon.transferStatus"
        || method == "falcon.transferCancel") {
        // 设备传送（todo DDC-005b）：台账与进行态的同一数据源。服务由
        // main 注入——未注入（旧构建）时报 -32603，与 connection 族同语义
        if (!transfer_service_) {
            return DispatchFailure{-32603, "Transfer service unavailable"};
        }
        if (method == "falcon.transferSubmit") {
            return transfer_service_->submit_transfer(params);
        }
        if (method == "falcon.transferStatus") {
            return transfer_service_->transfer_status(params);
        }
        return transfer_service_->cancel_transfer(params);
    }

    if (method == "falcon.transferFrame") {
        // UI-D2D-001 临时传输面：对端 daemon 投来的一个传送协议帧
        //（hex；params[1] = 发送侧自报 RPC 基址，回帧路由的登记源）。
        // 走既有 token 闸（鉴权边界见 rpc_transfer_transport.hpp）；未
        // 注入帧泵报 -32603，形状非法 -32602
        if (!transfer_transport_) {
            return DispatchFailure{-32603, "Transfer transport unavailable"};
        }
        const std::string frame_hex = params.is_array() && !params.empty()
                                          && params[0].is_string()
                                      ? params[0].get<std::string>()
                                      : std::string{};
        std::vector<std::uint8_t> frame;
        if (!detail::hex_decode_strict(frame_hex, frame) || frame.empty()) {
            return DispatchFailure{-32602, "Invalid params: need hex frame"};
        }
        const std::string sender =
            params.is_array() && params.size() > 1 && params[1].is_string()
                ? params[1].get<std::string>()
                : std::string{};
        // LAN-002: the HTTP layer appends the verified device identity as a
        // third param when the strong identity gate is set; it binds the
        // reply route to the ledger instead of the self-reported base.
        const std::string verified_device =
            params.is_array() && params.size() > 2 && params[2].is_string()
                ? params[2].get<std::string>()
                : std::string{};
        if (!transfer_transport_->accept_inbound(sender, frame,
                                                 verified_device)) {
            return DispatchFailure{-32602, "Invalid params: not a transfer frame"};
        }
        return json{{"accepted", true}};
    }

    if (method == "falcon.daemon.configure") {
        // RPC 签名是 (secret, options)：token 剥离后 options 就在 params[0]
        if (!params.is_array() || params.empty() || !params[0].is_object()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        json result;
        for (const auto& [key, value] : params[0].items()) {
            try {
                if (key == "max-overall-download-limit") {
                    const std::string v = value.is_string()
                                              ? value.get<std::string>()
                                              : value.dump();
                    falcon::BytesPerSecond limit = 0;
                    if (v != "none" && v != "0") {
                        limit = static_cast<falcon::BytesPerSecond>(std::stoull(v));
                    }
                    engine_->set_global_speed_limit(limit);
                } else if (key == "max-overall-upload-limit") {
                    const std::string v = value.is_string()
                                              ? value.get<std::string>()
                                              : value.dump();
                    falcon::BytesPerSecond limit = 0;
                    if (v != "none" && v != "0") {
                        limit = static_cast<falcon::BytesPerSecond>(std::stoull(v));
                    }
                    engine_->set_global_upload_speed_limit(limit);
                } else if (key == "max-concurrent-downloads") {
                    const std::size_t n = value.is_number_integer()
                        ? static_cast<std::size_t>(value.get<int>())
                        : static_cast<std::size_t>(std::stoull(value.get<std::string>()));
                    engine_->set_max_concurrent_tasks(n);
                } else {
                    return DispatchFailure{1, "Option not supported: " + key};
                }
            } catch (const std::exception&) {
                return DispatchFailure{1, "Invalid option value: " + key};
            }
        }
        return "OK";
    }

    if (method == "falcon.daemon.stats") {
        auto tasks = engine_->get_all_tasks();
        std::size_t active = 0, waiting = 0, stopped = 0;
        for (const auto& t : tasks) {
            if (!t) continue;
            switch (t->status()) {
                case falcon::TaskStatus::Downloading:
                case falcon::TaskStatus::Preparing:
                    active++;
                    break;
                case falcon::TaskStatus::Pending:
                case falcon::TaskStatus::Paused:
                    waiting++;
                    break;
                case falcon::TaskStatus::Completed:
                case falcon::TaskStatus::Failed:
                case falcon::TaskStatus::Cancelled:
                    stopped++;
                    break;
            }
        }

#ifdef FALCON_HAS_SQLITE3
        // 重启后终态历史只存在于 storage（引擎恢复时跳过终态），
        // 计数需合并 storage 独有记录，与 tell* 视图保持一致
        if (storage_) {
            waiting += detail::storage_extra_records(
                storage_, tasks, {falcon::TaskStatus::Pending, falcon::TaskStatus::Paused}).size();
            stopped += detail::storage_extra_records(
                storage_, tasks,
                {falcon::TaskStatus::Completed, falcon::TaskStatus::Failed,
                 falcon::TaskStatus::Cancelled}).size();
        }
#endif

        json out;
        out["downloadSpeed"] = std::to_string(engine_->get_total_speed());
        out["uploadSpeed"] = "0";
        out["numActive"] = std::to_string(active);
        out["numWaiting"] = std::to_string(waiting);
        out["numStopped"] = std::to_string(stopped);
        out["numStoppedTotal"] = std::to_string(stopped);
        return out;
    }

    if (method == "falcon.task.create") {
        if (!params.is_array() || params.empty() || !params[0].is_array() || params[0].empty()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        const auto& uris = params[0];
        const std::string url = uris[0].get<std::string>();

        falcon::DownloadOptions options;
        if (params.size() >= 2 && params[1].is_object()) {
            const auto& o = params[1];
            if (o.contains("dir") && o["dir"].is_string()) options.output_directory = o["dir"].get<std::string>();
            if (o.contains("out") && o["out"].is_string()) options.output_filename = o["out"].get<std::string>();
            if (o.contains("user-agent") && o["user-agent"].is_string()) options.user_agent = o["user-agent"].get<std::string>();
            if (o.contains("referer") && o["referer"].is_string()) options.referer = o["referer"].get<std::string>();
            if (o.contains("load-cookies") && o["load-cookies"].is_string()) options.cookie_file = o["load-cookies"].get<std::string>();
            if (o.contains("save-cookies") && o["save-cookies"].is_string()) options.cookie_jar = o["save-cookies"].get<std::string>();
            if (o.contains("http-user") && o["http-user"].is_string()) options.http_username = o["http-user"].get<std::string>();
            if (o.contains("http-passwd") && o["http-passwd"].is_string()) options.http_password = o["http-passwd"].get<std::string>();
            if (o.contains("certificate") && o["certificate"].is_string()) options.client_certificate = o["certificate"].get<std::string>();
            if (o.contains("private-key") && o["private-key"].is_string()) options.client_private_key = o["private-key"].get<std::string>();
            if (o.contains("all-proxy") && o["all-proxy"].is_string()) options.proxy = o["all-proxy"].get<std::string>();
            if (o.contains("all-proxy-user") && o["all-proxy-user"].is_string()) options.proxy_username = o["all-proxy-user"].get<std::string>();
            if (o.contains("all-proxy-passwd") && o["all-proxy-passwd"].is_string()) options.proxy_password = o["all-proxy-passwd"].get<std::string>();

            if (o.contains("check-certificate")) {
                auto v = detail::parse_bool_option(o["check-certificate"]);
                if (!v) return DispatchFailure{-32602, "Invalid value for option: check-certificate"};
                options.verify_ssl = *v;
            }

            if (o.contains("max-tries")) {
                auto v = detail::parse_numeric_option(o["max-tries"]);
                if (!v) return DispatchFailure{-32602, "Invalid value for option: max-tries"};
                options.max_retries = *v;
            }
            if (o.contains("retry-wait")) {
                auto v = detail::parse_numeric_option(o["retry-wait"]);
                if (!v) return DispatchFailure{-32602, "Invalid value for option: retry-wait"};
                options.retry_delay_seconds = *v;
            }
            if (o.contains("timeout")) {
                auto v = detail::parse_numeric_option(o["timeout"]);
                if (!v) return DispatchFailure{-32602, "Invalid value for option: timeout"};
                options.timeout_seconds = *v;
            }
            if (o.contains("max-connection-per-server")) {
                auto v = detail::parse_numeric_option(o["max-connection-per-server"]);
                if (!v) return DispatchFailure{-32602, "Invalid value for option: max-connection-per-server"};
                options.max_connections = *v;
            }
            // min-split-size：分段最小段长，接受裸字
            // 节数与 K/M/G/T 后缀形态（复用核心 parse_size_with_suffix，
            // 永不抛，溢出即 -32602）
            if (o.contains("min-split-size")) {
                if (!o["min-split-size"].is_string()) {
                    return DispatchFailure{-32602, "Invalid value for option: min-split-size"};
                }
                auto v = falcon::parse_size_with_suffix(o["min-split-size"].get<std::string>());
                if (!v || *v == 0 || *v > (std::numeric_limits<std::size_t>::max)()) {
                    return DispatchFailure{-32602, "Invalid value for option: min-split-size"};
                }
                options.min_segment_size = static_cast<std::size_t>(*v);
            }
            if (o.contains("max-download-limit")) {
                auto v = detail::parse_numeric_option(o["max-download-limit"]);
                if (!v) return DispatchFailure{-32602, "Invalid value for option: max-download-limit"};
                options.speed_limit = static_cast<falcon::BytesPerSecond>(*v);
            }

            // split / continue / allow-overwrite / auto-file-renaming：
            // MCP falcon_add_download 白名单与文档长期广告，补齐到
            // V1 DownloadOptions 的真实字段（分段连接数 / 续传 /
            // 覆盖 / 自动改名），不再静默丢弃
            if (o.contains("split")) {
                auto v = detail::parse_numeric_option(o["split"]);
                if (!v) return DispatchFailure{-32602, "Invalid value for option: split"};
                options.max_connections = *v;
            }
            if (o.contains("continue")) {
                auto v = detail::parse_bool_option(o["continue"]);
                if (!v) return DispatchFailure{-32602, "Invalid value for option: continue"};
                options.resume_enabled = *v;
            }
            if (o.contains("allow-overwrite")) {
                auto v = detail::parse_bool_option(o["allow-overwrite"]);
                if (!v) return DispatchFailure{-32602, "Invalid value for option: allow-overwrite"};
                options.overwrite_existing = *v;
            }
            if (o.contains("auto-file-renaming")) {
                auto v = detail::parse_bool_option(o["auto-file-renaming"]);
                if (!v) return DispatchFailure{-32602, "Invalid value for option: auto-file-renaming"};
                options.auto_file_renaming = *v;
            }

            // 任务选项；单一 V1 引擎当前不消费，仅透传到
            // DownloadOptions 并随任务持久化，不再声称有引擎侧门禁
            if (o.contains("file-allocation")) {
                if (!o["file-allocation"].is_string()) {
                    return DispatchFailure{-32602, "Invalid value for option: file-allocation"};
                }
                options.file_allocation = o["file-allocation"].get<std::string>();
            }
            if (o.contains("conditional-get")) {
                auto v = detail::parse_bool_option(o["conditional-get"]);
                if (!v) return DispatchFailure{-32602, "Invalid value for option: conditional-get"};
                options.conditional_get = *v;
            }

            if (o.contains("pull-multi-source")) {
                auto v = detail::parse_bool_option(o["pull-multi-source"]);
                if (!v) return DispatchFailure{-32602, "Invalid value for option: pull-multi-source"};
                options.pull_multi_source = *v;
            }
            if (o.contains("expected-sha256")) {
                if (!o["expected-sha256"].is_string()) {
                    return DispatchFailure{-32602, "Invalid value for option: expected-sha256"};
                }
                options.expected_sha256 =
                    o["expected-sha256"].get<std::string>();
                const auto& digest = options.expected_sha256;
                const bool valid_digest = digest.size() == 64 &&
                    std::all_of(digest.begin(), digest.end(), [](unsigned char c) {
                        return std::isxdigit(c) != 0;
                    });
                if (!valid_digest) {
                    return DispatchFailure{-32602, "Invalid value for option: expected-sha256"};
                }
                std::transform(options.expected_sha256.begin(),
                               options.expected_sha256.end(),
                               options.expected_sha256.begin(),
                               [](unsigned char c) {
                                   return static_cast<char>(std::tolower(c));
                               });
            }

            // SNIFF-002: 嗅探器对无后缀 mpegurl 清单给出的显式协议提示；
            // 只接受 HLS 别名，避免调用方借此影响其它协议分派。
            if (o.contains("protocol-hint")) {
                if (!o["protocol-hint"].is_string()) {
                    return DispatchFailure{-32602, "Invalid value for option: protocol-hint"};
                }
                const auto hint = o["protocol-hint"].get<std::string>();
                if (hint != "hls" && hint != "m3u8" && hint != "dash" && hint != "mpd") {
                    return DispatchFailure{-32602, "Unsupported protocol-hint"};
                }
                options.protocol_hint = hint;
            }
            // HLS 主清单画质选择：auto/best/worst/WxH/序号，由 HLS 会话消费。
            if (o.contains("hls-quality")) {
                if (!o["hls-quality"].is_string() || o["hls-quality"].get<std::string>().empty()) {
                    return DispatchFailure{-32602, "Invalid value for option: hls-quality"};
                }
                options.hls_quality = o["hls-quality"].get<std::string>();
            }
            // SNIFF-006: opt-in live recording. Stopping a live HLS task
            // publishes the segments collected so far when this is enabled.
            if (o.contains("live-recording")) {
                if (!o["live-recording"].is_boolean()) {
                    return DispatchFailure{-32602, "Invalid value for option: live-recording"};
                }
                options.hls_live_recording = o["live-recording"].get<bool>();
            }
            if (o.contains("dash-video")) {
                if (!o["dash-video"].is_string() || o["dash-video"].get<std::string>().empty()) {
                    return DispatchFailure{-32602, "Invalid value for option: dash-video"};
                }
                options.dash_video_quality = o["dash-video"].get<std::string>();
            }
            if (o.contains("dash-audio")) {
                if (!o["dash-audio"].is_string() || o["dash-audio"].get<std::string>().empty()) {
                    return DispatchFailure{-32602, "Invalid value for option: dash-audio"};
                }
                options.dash_audio_quality = o["dash-audio"].get<std::string>();
            }

            // 做种策略（BitTorrent）：字符串与数值双
            // 形态；负值钳 0（与 CLI --seed-ratio/--seed-time 同语义）
            if (o.contains("seed-ratio")) {
                double ratio = -1.0;
                if (o["seed-ratio"].is_string()) {
                    try {
                        ratio = std::stod(o["seed-ratio"].get<std::string>());
                    } catch (const std::exception&) {
                        ratio = -1.0;
                    }
                }
                if (o["seed-ratio"].is_number()) {
                    ratio = o["seed-ratio"].get<double>();
                }
                options.seed_ratio = std::max(0.0, ratio);
            }
            if (o.contains("seed-time")) {
                double minutes = -1.0;
                if (o["seed-time"].is_string()) {
                    try {
                        minutes = std::stod(o["seed-time"].get<std::string>());
                    } catch (const std::exception&) {
                        minutes = -1.0;
                    }
                }
                if (o["seed-time"].is_number()) {
                    minutes = o["seed-time"].get<double>();
                }
                options.seed_time_minutes = static_cast<std::size_t>(
                    std::max(0.0, minutes));
            }

            // P2SP 共享三态（§16.5）：仅接受 "true"/"false" 字符串
            //；缺省 = ""（回落全局开关），其余值 -32602
            if (o.contains("p2sp-share")) {
                if (!o["p2sp-share"].is_string() ||
                    (o["p2sp-share"].get<std::string>() != "true" &&
                     o["p2sp-share"].get<std::string>() != "false")) {
                    return DispatchFailure{-32602, "p2sp-share must be \"true\" or \"false\""};
                }
                options.p2sp_share = o["p2sp-share"].get<std::string>();
            }

            if (o.contains("header")) {
                if (o["header"].is_array()) {
                    for (const auto& hv : o["header"]) {
                        if (!hv.is_string()) continue;
                        const std::string h = hv.get<std::string>();
                        auto pos = h.find(':');
                        if (pos == std::string::npos) continue;
                        options.headers[detail::trim(h.substr(0, pos))] = detail::trim(h.substr(pos + 1));
                    }
                } else if (o["header"].is_string()) {
                    const std::string h = o["header"].get<std::string>();
                    auto pos = h.find(':');
                    if (pos != std::string::npos) {
                        options.headers[detail::trim(h.substr(0, pos))] = detail::trim(h.substr(pos + 1));
                    }
                }
            }
        }

        const auto outcome = task_service_->create_task(url, options);
        if (const auto* error = std::get_if<falcon::daemon::application::TaskApplicationError>(&outcome)) {
            const int code = error->kind == falcon::daemon::application::TaskApplicationErrorKind::UnsupportedUrl
                                 ? 1
                                 : -32000;
            return DispatchFailure{code, error->message};
        }
        return detail::task_id_to_gid(std::get<falcon::TaskId>(outcome));
    }

    if (method == "falcon.task.get") {
        if (!params.is_array() || params.empty() || !params[0].is_string()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        auto tid = detail::gid_to_task_id(params[0].get<std::string>());
        if (!tid) {
            return DispatchFailure{2, "Task not found"};
        }
        const auto lookup = task_query_service_->find(*tid);
        if (lookup.snapshot) {
            return detail::task_to_status_json(*lookup.snapshot);
        }
        return DispatchFailure{2, "Task not found"};
    }

    if (method == "falcon.task.files" || method == "falcon.task.sources" || method == "falcon.task.options") {
        if (!params.is_array() || params.empty() || !params[0].is_string()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        auto tid = detail::gid_to_task_id(params[0].get<std::string>());
        if (!tid) {
            return DispatchFailure{2, "Task not found"};
        }

        auto task = engine_->get_task(*tid);
#ifdef FALCON_HAS_SQLITE3
        std::optional<TaskRecord> record;
        if (!task && storage_) {
            record = storage_->get_task(*tid);
        }
        if (!task && !record) {
            return DispatchFailure{2, "Task not found"};
        }
        if (method == "falcon.task.files") {
            if (task) {
                return detail::files_json(task->output_path(), task->total_bytes(),
                                  task->downloaded_bytes(), task->url(), true);
            }
            return detail::files_json(record->output_path, record->total_bytes,
                              record->downloaded_bytes, record->url, true);
        }
        if (method == "falcon.task.sources") {
            const std::string& uri = task ? task->url() : record->url;
            return json::array({json{{"uri", uri}, {"status", "used"}}});
        }
        return detail::download_options_to_json(task ? task->options() : record->options);
#else
        if (!task) {
            return DispatchFailure{2, "Task not found"};
        }
        if (method == "falcon.task.files") {
            return detail::files_json(task->output_path(), task->total_bytes(),
                              task->downloaded_bytes(), task->url(), true);
        }
        if (method == "falcon.task.sources") {
            return json::array({json{{"uri", task->url()}, {"status", "used"}}});
        }
        return detail::download_options_to_json(task->options());
#endif
    }

    if (method == "falcon.task.pause" ||
        method == "falcon.task.resume" ||
        method == "falcon.task.cancel") {
        if (!params.is_array() || params.empty() || !params[0].is_string()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        const std::string gid = params[0].get<std::string>();
        auto tid = detail::gid_to_task_id(gid);
        if (!tid) {
            return DispatchFailure{2, "Task not found"};
        }
        const auto command = method == "falcon.task.pause"
            ? falcon::TaskCommandKind::Pause
            : method == "falcon.task.resume"
                ? falcon::TaskCommandKind::Resume
                : falcon::TaskCommandKind::Cancel;
        const auto outcome = task_service_->control_task(*tid, command);
        if (const auto* error = std::get_if<
                falcon::daemon::application::TaskControlError>(&outcome)) {
            int code = 1;
            if (error->kind == falcon::daemon::application::TaskControlErrorKind::NotFound) {
                code = 2;
            } else if (error->kind ==
                       falcon::daemon::application::TaskControlErrorKind::PersistenceFailed) {
                code = -32000;
            }
            return DispatchFailure{code, error->message};
        }
        return gid;
    }

    if (method == "falcon.task.active") {
        json out = json::array();
        for (const auto& t : engine_->get_active_tasks()) {
            if (!t) continue;
            out.push_back(detail::task_to_status_json(t->snapshot(engine_->node_id())));
        }
        return out;
    }

    if (method == "falcon.task.waiting") {
        if (!params.is_array() || params.size() < 2) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        const int offset = params[0].is_number_integer() ? params[0].get<int>() : std::stoi(params[0].get<std::string>());
        const int num = params[1].is_number_integer() ? params[1].get<int>() : std::stoi(params[1].get<std::string>());

        std::vector<json> items;
        auto tasks = engine_->get_all_tasks();
        for (const auto& t : tasks) {
            if (!t) continue;
            if (t->status() == falcon::TaskStatus::Pending ||
                t->status() == falcon::TaskStatus::Paused) {
                items.push_back(detail::task_to_status_json(t->snapshot(engine_->node_id())));
            }
        }
#ifdef FALCON_HAS_SQLITE3
        if (storage_) {
            for (const auto& record : detail::storage_extra_records(
                     storage_, tasks,
                     {falcon::TaskStatus::Pending, falcon::TaskStatus::Paused})) {
                items.push_back(detail::task_to_status_json(
                    falcon::daemon::application::task_snapshot_from_record(
                        record, engine_->node_id())));
            }
        }
#endif
        return detail::paginate_items(items, offset, num);
    }

    if (method == "falcon.task.stopped") {
        if (!params.is_array() || params.size() < 2) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        const int offset = params[0].is_number_integer() ? params[0].get<int>() : std::stoi(params[0].get<std::string>());
        const int num = params[1].is_number_integer() ? params[1].get<int>() : std::stoi(params[1].get<std::string>());

        std::vector<json> items;
        auto tasks = engine_->get_all_tasks();
        for (const auto& t : tasks) {
            if (!t) continue;
            if (t->status() == falcon::TaskStatus::Completed ||
                t->status() == falcon::TaskStatus::Failed ||
                t->status() == falcon::TaskStatus::Cancelled) {
                items.push_back(detail::task_to_status_json(t->snapshot(engine_->node_id())));
            }
        }
#ifdef FALCON_HAS_SQLITE3
        if (storage_) {
            for (const auto& record : detail::storage_extra_records(
                     storage_, tasks,
                     {falcon::TaskStatus::Completed, falcon::TaskStatus::Failed,
                      falcon::TaskStatus::Cancelled})) {
                items.push_back(detail::task_to_status_json(
                    falcon::daemon::application::task_snapshot_from_record(
                        record, engine_->node_id())));
            }
        }
#endif
        return detail::paginate_items(items, offset, num);
    }

    if (method == "falcon.history.remove") {
        if (!params.is_array() || params.empty() || !params[0].is_string()) {
            return DispatchFailure{-32602, "Invalid params"};
        }
        auto tid = detail::gid_to_task_id(params[0].get<std::string>());
        if (!tid) {
            return DispatchFailure{2, "Task not found"};
        }

        std::lock_guard<std::mutex> lock(task_file_mutex_);
        const auto task = engine_->get_task(*tid);
        if (task && !task->is_finished()) {
            return DispatchFailure{1, "Task cannot be removed while active"};
        }
#ifdef FALCON_HAS_SQLITE3
        std::optional<TaskRecord> record;
        if (storage_) {
            record = storage_->get_task(*tid);
            if (record && !storage_->delete_task(*tid)) {
                return DispatchFailure{-32000, "Failed to delete stored task; engine state was retained"};
            }
        }
        const bool existed = static_cast<bool>(task) || record.has_value();
#else
        const bool existed = static_cast<bool>(task);
#endif
        if (!existed) {
            return DispatchFailure{2, "Task not found"};
        }
#ifdef FALCON_HAS_SQLITE3
        if (task && !engine_->remove_task(*tid)) {
            if (record && storage_->create_task(*record) != *tid) {
                return DispatchFailure{-32000,
                    "Engine task removal failed and stored record compensation failed"};
            }
            return DispatchFailure{1, "Task removal failed; stored record was restored"};
        }
#else
        if (task && !engine_->remove_task(*tid)) {
            return DispatchFailure{1, "Task cannot be removed while active"};
        }
#endif
        return "OK";
    }

    return DispatchFailure{-32601, "Method not found"};
}

} // namespace falcon::daemon::rpc
