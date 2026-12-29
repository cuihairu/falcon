#pragma once

#include <rpc/json_rpc_client.hpp>
#include <rpc/rpc_snapshots.hpp>

#include <cstdio>
#include <functional>
#include <map>
#include <stdexcept>

namespace falcon::desktop {

/// Only a fully validated scan or change batch is published. A failed request
/// never advances the cursor or turns a partial response into removals.
class TaskSnapshotCache {
    using Json = nlohmann::json;
    using Row = daemon::rpc::TaskSnapshot;
    using Error = daemon::rpc::JsonRpcError;
    using Changes = std::map<TaskId, std::optional<Row>>;
public:
    using Call = std::function<std::optional<Json>(const std::string&, Json, Error*)>;

    std::vector<Row> current() const {
        std::vector<Row> result;
        result.reserve(rows_.size());
        for (const auto& entry : rows_) result.push_back(entry.second);
        return result;
    }

    std::vector<Row> refresh(const Call& call) {
        bool full = !initialized_;
        for (int attempt = 0; attempt < 2; ++attempt) {
            Changes changes;
            auto session = session_;
            auto cursor = cursor_;
            std::uint64_t until = 0;
            TaskId after = 0;
            bool scanning = full;
            for (;;) {
                Error error;
                auto response = call("falcon.task.sync", Json::array({{
                    {"session", session}, {"cursor", cursor}, {"full", scanning},
                    {"after", after}, {"until", until}, {"limit", 128}
                }}), &error);
                if (!response && error.code == -32601) return legacy(call);
                if (!response || !response->is_object()) fail();
                const auto& page = *response;
                if (page.at("reset").get<bool>()) break;
                auto epoch = page.at("session").get<std::string>();
                if (scanning && !after) session = epoch;
                if (epoch != session || !page.at("deleted").is_array()) fail();
                const auto next = page.at("cursor").get<std::uint64_t>();
                const bool more = page.at("more").get<bool>();
                append(page.at("tasks"), changes);
                for (const auto& gid : page.at("deleted")) {
                    auto id = daemon::rpc::task_id_from_gid(gid.get<std::string>());
                    if (!id || scanning) fail();
                    changes[*id] = std::nullopt;
                }
                if (scanning) {
                    const auto key = page.at("after").get<TaskId>();
                    if ((more && key <= after) || (after && next != cursor)) fail();
                    after = key;
                    cursor = next;
                    // Replay even after the last full page. Status changes,
                    // moves and deletions may have arrived between requests.
                    if (!more) scanning = false;
                    continue;
                }
                const auto upper = page.at("until").get<std::uint64_t>();
                if (next < cursor || next > upper || (until && upper != until) ||
                    more != (next < upper) || (more && next == cursor)) fail();
                cursor = next;
                until = upper;
                if (more) continue;
                publish(changes, full);
                cursor_ = cursor;
                session_ = std::move(session);
                initialized_ = true;
                return current();
            }
            full = true;
        }
        fail();
    }

private:
    [[noreturn]] static void fail() {
        throw std::runtime_error("Incomplete task synchronization; retaining the last complete list");
    }

    static void append(const Json& array, Changes& changes) {
        if (!array.is_array()) fail();
        for (const auto& item : array) {
            auto row = daemon::rpc::snapshot_from_status_json(item);
            if (!row || !row->id) fail();
            const auto id = row->id;
            changes[id] = std::move(row);
        }
    }

    void publish(Changes& changes, bool full) {
        if (full) rows_.clear();
        for (auto& [id, task] : changes) {
            if (task) rows_.insert_or_assign(id, std::move(*task));
            else rows_.erase(id);
        }
    }

    std::vector<Row> legacy(const Call& call) {
        Changes all;
        Error error;
        auto active = call("falcon.task.active", Json::array(), &error);
        if (!active) fail();
        append(*active, all);
        for (auto group : {"falcon.task.waiting", "falcon.task.stopped"}) {
            std::size_t offset = 0;
            for (;;) {
                auto page = call(group, Json::array({offset, 128}), &error);
                if (!page) fail();
                append(*page, all);
                if (page->size() < 128) break;
                offset += page->size();
            }
        }
        // Legacy group requests are not one snapshot. A task can move into
        // a group we already read, or shift across a pagination boundary.
        for (const auto& [id, previous] : rows_) {
            if (all.count(id)) continue;
            char gid[32];
            std::snprintf(gid, sizeof(gid), "%016llx", static_cast<unsigned long long>(id));
            Error lookup_error;
            auto status = call("falcon.task.get", Json::array({gid}), &lookup_error);
            if (!status) {
                if (lookup_error.code == 2) continue; // Explicitly not found.
                fail();
            }
            auto row = daemon::rpc::snapshot_from_status_json(*status);
            if (!row || row->id != id) fail();
            all[id] = std::move(row);
        }
        publish(all, true);
        initialized_ = false;
        return current();
    }

    std::map<TaskId, Row, std::greater<TaskId>> rows_;
    std::string session_;
    std::uint64_t cursor_ = 0;
    bool initialized_ = false;
};

} // namespace falcon::desktop
