#include "task_file_repository.hpp"
#include "download_task_service.hpp"
#ifdef FALCON_HAS_SQLITE3
#include "storage/task_storage.hpp"
#endif

namespace falcon::daemon::application {

TaskFileRepository make_file_repository(DownloadEngine& engine, TaskStorage* storage) {
    TaskFileRepository repo;
#ifdef FALCON_HAS_SQLITE3
    if (!storage) return repo;
    repo.lookup = [storage, &engine](TaskId id) -> std::optional<TaskFileRepository::Stored> {
        auto record = storage->get_task(id);
        if (!record) return std::nullopt;
        return TaskFileRepository::Stored{task_snapshot_from_record(*record, engine.node_id()),
            [storage, saved = std::move(*record)] { return storage->create_task(saved) == saved.id; }};
    };
    repo.persist = [storage](const TaskSnapshot& view) {
        const auto result = storage->commit_checkpoint(view);
        return result == TaskStorage::CommitResult::Applied ||
               result == TaskStorage::CommitResult::Superseded;
    };
    repo.erase = [storage](TaskId id) { return storage->delete_task(id); };
    repo.clear_finished = [storage] { return storage->clear_finished(); };
    repo.begin = [storage](const FileChange& c) {
        return storage->begin_file_change({c.id, c.source, c.target, c.size});
    };
    repo.finish = [storage](const FileChange& c, bool moved) {
        return storage->finish_file_change({c.id, c.source, c.target, c.size}, moved);
    };
    repo.has_pending_change = [storage](TaskId id) {
        for (const auto& pending : storage->pending_file_changes())
            if (pending.id == id) return true;
        return false;
    };
#else
    (void)engine;
    (void)storage;
#endif
    return repo;
}

} // namespace falcon::daemon::application
