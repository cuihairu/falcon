#include "download_task_service.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <unordered_set>

namespace falcon::daemon::application {
namespace {
constexpr std::size_t kWindow = 8192;
using Status = TaskStatus;

bool waiting(Status s) { return s == Status::Pending || s == Status::Paused; }
bool stopped(Status s) {
    return s == Status::Completed || s == Status::Failed || s == Status::Cancelled;
}
void count(TaskCounts& counts, Status s, std::size_t n) {
    if (waiting(s)) counts.waiting += n;
    else if (stopped(s)) counts.stopped += n;
    else counts.active += n;
}
} // namespace

TaskCounts TaskQueryService::counts() const {
    TaskCounts counts;
    std::unordered_set<TaskId> live;
    for (const auto& task : engine_.get_all_tasks()) {
        if (!task) continue;
        live.insert(task->id());
        count(counts, task->status(), 1);
    }
#ifdef FALCON_HAS_SQLITE3
    if (storage_) {
        for (const auto& [status, n] : storage_->count_by_status(live)) {
            // A persisted running row is only active once restored by the engine.
            if (waiting(status) || stopped(status)) count(counts, status, n);
        }
    }
#endif
    return counts;
}

std::vector<TaskSnapshot> TaskQueryService::list(bool history, int offset, int limit) const {
    if (limit <= 0) return {};
    offset = std::max(offset, 0);
    std::vector<TaskSnapshot> page;
    auto tasks = engine_.get_all_tasks();
    std::sort(tasks.begin(), tasks.end(), [](const auto& a, const auto& b) {
        return a->id() > b->id();
    });
    std::unordered_set<TaskId> live;
    for (const auto& task : tasks) {
        live.insert(task->id());
        auto view = task->snapshot(engine_.node_id());
        if (history ? !stopped(view.status) : !waiting(view.status)) continue;
        if (offset > 0) { --offset; continue; }
        page.push_back(std::move(view));
        if (--limit == 0) return page;
    }
#ifdef FALCON_HAS_SQLITE3
    if (storage_) {
        TaskQueryOptions q;
        q.limit = limit;
        q.offset = offset;
        q.statuses = history
            ? std::vector<Status>{Status::Completed, Status::Failed, Status::Cancelled}
            : std::vector<Status>{Status::Pending, Status::Paused};
        q.include_options = false;
        q.require_complete = true;
        q.exclude_ids = std::move(live);
        for (const auto& row : storage_->list_tasks(q))
            page.push_back(task_snapshot_from_record(row, engine_.node_id()));
    }
#endif
    return page;
}

void TaskQueryService::observe_changes(const std::vector<TaskSnapshot>& live) {
    std::set<TaskId> dirty;
#ifdef FALCON_HAS_SQLITE3
    if (storage_) {
        auto db = storage_->changes_since(database_cursor_);
        if (db.gap) {
            changes_.clear();
            ++cursor_; // force every pre-gap cursor to resynchronize
        }
        database_cursor_ = db.cursor;
        dirty.insert(db.ids.begin(), db.ids.end());
    }
#endif
    decltype(versions_) current;
    for (const auto& task : live) {
        const auto id = task.key.task_id;
        const auto version = std::make_pair(task.generation, task.revision);
        current.emplace(id, version);
        auto previous = versions_.find(id);
        if (previous == versions_.end() || previous->second != version) dirty.insert(id);
    }
    for (const auto& item : versions_)
        if (!current.count(item.first)) dirty.insert(item.first);
    versions_.swap(current);
    for (TaskId id : dirty) {
        changes_.push_back(id);
        ++cursor_;
        if (changes_.size() > kWindow) changes_.pop_front();
    }
}

TaskPage TaskQueryService::sync(const SyncRequest& request) {
    std::lock_guard<std::mutex> lock(sync_mutex_);
    if (request.limit == 0 || request.limit > 512) throw std::invalid_argument("Invalid page size");
    std::vector<TaskSnapshot> live;
    for (const auto& task : engine_.get_all_tasks())
        if (task) live.push_back(task->snapshot(engine_.node_id()));
    observe_changes(live);
    TaskPage page;
    if (request.full) {
        if (request.after != 0 && (request.cursor > cursor_ ||
                request.cursor < cursor_ - changes_.size())) {
            page.reset = true;
            return page;
        }
        page.cursor = request.after == 0 ? cursor_ : request.cursor;
        page.after = request.after;
        std::map<TaskId, TaskSnapshot> selected;
        for (auto& view : live)
            if (view.key.task_id > request.after)
                selected.emplace(view.key.task_id, std::move(view));
#ifdef FALCON_HAS_SQLITE3
        if (storage_) {
            TaskQueryOptions q;
            q.after_id = request.after;
            q.include_options = false;
            q.require_complete = true;
            q.limit = static_cast<int>(request.limit + 1);
            for (const auto& row : storage_->list_tasks(q))
                selected.emplace(row.id, task_snapshot_from_record(row, engine_.node_id()));
        }
#endif
        page.more = selected.size() > request.limit;
        for (auto& [id, view] : selected) {
            if (page.tasks.size() == request.limit) break;
            page.tasks.push_back(std::move(view));
            page.after = id;
        }
        return page;
    }
    const auto first = cursor_ - changes_.size();
    page.until = request.until ? request.until : cursor_;
    if (request.cursor < first || request.cursor > page.until || page.until > cursor_) {
        page.reset = true;
        return page;
    }
    page.cursor = request.cursor;
    std::set<TaskId> dirty;
    while (page.cursor < page.until && dirty.size() < request.limit) {
        dirty.insert(changes_[static_cast<std::size_t>(page.cursor - first)]);
        ++page.cursor;
    }
    page.more = page.cursor < page.until;
    for (auto id : dirty) {
        auto task = find(id);
        if (task.snapshot) page.tasks.push_back(std::move(*task.snapshot));
        else page.deleted.push_back(id);
    }
    return page;
}

} // namespace falcon::daemon::application
