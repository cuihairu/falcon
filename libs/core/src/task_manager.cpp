/**
 * @file task_manager.cpp
 * @brief 任务管理器实现
 * @author Falcon Team
 * @date 2025-12-21
 */
#include "task_manager_impl.hpp"

namespace falcon {

// Impl 在公共头里只做前向声明（unique_ptr<Impl> 成员），析构必须在看到
// Impl 完整类型的翻译单元里显式定义（= default 也要写出），否则消费方
// 链接时报 undefined reference to TaskManager::~TaskManager()
TaskManager::TaskManager(const TaskManagerConfig& config, EventDispatcher* event_dispatcher)
    // Node-scoped identity and attempt generation are normalized by Impl (v3).
    : impl_(std::make_unique<Impl>(config, event_dispatcher)) {}

TaskManager::~TaskManager() = default;

TaskId TaskManager::add_task(DownloadTask::Ptr task, TaskPriority priority) {
    return impl_->add_task(std::move(task), priority);
}

DownloadTask::Ptr TaskManager::get_task(TaskId id) const {
    return impl_->get_task(id);
}

std::optional<TaskSnapshot> TaskManager::get_task_snapshot(TaskId id) const {
    return impl_->get_task_snapshot(id);
}

std::vector<TaskSnapshot> TaskManager::get_task_snapshots() const {
    return impl_->get_task_snapshots();
}

const NodeId& TaskManager::node_id() const noexcept {
    return impl_->node_id();
}

std::vector<DownloadTask::Ptr> TaskManager::get_all_tasks() const {
    return impl_->get_all_tasks();
}

std::vector<DownloadTask::Ptr> TaskManager::get_tasks_by_status(TaskStatus status) const {
    return impl_->get_tasks_by_status(status);
}

std::vector<DownloadTask::Ptr> TaskManager::get_active_tasks() const {
    return impl_->get_active_tasks();
}

bool TaskManager::remove_task(TaskId id) {
    return impl_->remove_task(id);
}

bool TaskManager::discard_unstarted_task(TaskId id) {
    return impl_->discard_unstarted_task(id);
}

size_t TaskManager::cleanup_finished_tasks() {
    return impl_->cleanup_finished_tasks();
}

void TaskManager::set_cleanup_interval(std::chrono::seconds interval) {
    impl_->set_cleanup_interval(interval);
}

bool TaskManager::pause_task(TaskId id) {
    return impl_->pause_task(id);
}

bool TaskManager::queue_replacement(const DownloadTask::Ptr& previous, const TaskSnapshot& expected,
                                    const DownloadTask::Ptr& next) {
    return impl_->queue_replacement(previous, expected, next);
}

bool TaskManager::resume_task(TaskId id) {
    return impl_->resume_task(id);
}

bool TaskManager::cancel_task(TaskId id) {
    return impl_->cancel_task(id);
}

std::vector<TaskId> TaskManager::drain_for_shutdown(std::chrono::milliseconds timeout) {
    return impl_->drain_for_shutdown(timeout);
}

void TaskManager::pause_all() {
    impl_->pause_all();
}

void TaskManager::resume_all() {
    impl_->resume_all();
}

void TaskManager::cancel_all() {
    impl_->cancel_all();
}

bool TaskManager::wait_all(std::chrono::milliseconds timeout) {
    return impl_->wait_all(timeout);
}

size_t TaskManager::get_queue_size() const {
    return impl_->get_queue_size();
}

size_t TaskManager::get_active_task_count() const {
    return impl_->get_active_task_count();
}

size_t TaskManager::get_max_concurrent_tasks() const {
    return impl_->get_max_concurrent_tasks();
}

void TaskManager::set_max_concurrent_tasks(size_t max_tasks) {
    impl_->set_max_concurrent_tasks(max_tasks);
}

void TaskManager::set_global_speed_source(std::atomic<std::uint64_t>* source) {
    impl_->set_global_speed_source(source);
}

void TaskManager::set_bandwidth_budget(std::shared_ptr<BandwidthBudget> budget) {
    impl_->set_bandwidth_budget(std::move(budget));
}

void TaskManager::set_protocol_registry(ProtocolRegistry* registry) {
    impl_->set_protocol_registry(registry);
}

void TaskManager::set_output_factory(DownloadOutputFactory factory) {
    impl_->set_output_factory(std::move(factory));
}

void TaskManager::set_pull_source_provider(
    std::function<std::vector<std::string>(const std::string&)> provider) {
    impl_->set_pull_source_provider(std::move(provider));
}

void TaskManager::set_segment_bitmap_store(SegmentBitmapStore store) {
    impl_->set_segment_bitmap_store(std::move(store));
}

bool TaskManager::adjust_task_priority(TaskId id, TaskPriority priority) {
    return impl_->adjust_task_priority(id, priority);
}

TaskManager::Statistics TaskManager::get_statistics() const {
    return impl_->get_statistics();
}

bool TaskManager::save_state(const std::string& file_path) {
    return impl_->save_state(file_path);
}

bool TaskManager::load_state(const std::string& file_path) {
    return impl_->load_state(file_path);
}

void TaskManager::set_state_file(const std::string& file_path) {
    impl_->set_state_file(file_path);
}

void TaskManager::start() {
    impl_->start();
}

void TaskManager::stop() {
    impl_->stop();
}

bool TaskManager::is_running() const {
    return impl_->is_running();
}

void TaskManager::on_task_status_changed(TaskId task_id,
                                         TaskStatus old_status,
                                         TaskStatus new_status) {
    impl_->on_status_changed(task_id, old_status, new_status);
}

void TaskManager::on_task_progress(TaskId /*task_id*/, const ProgressInfo& progress) {
    impl_->on_progress(progress);
}

bool TaskManager::start_task(TaskId id) {
    return impl_->start_task(id);
}

bool TaskManager::start_task(TaskId id, TaskPriority priority) {
    return impl_->start_task(id, priority);
}


} // namespace falcon
