#include <falcon/segment_store.hpp>

#include <limits>
#include <stdexcept>
#include <utility>

namespace falcon {

SegmentStore::SegmentStore(const std::filesystem::path& path,
                           PersistCompleted persist,
                           FaultInjector fault_injector)
    : output_(path), persist_(std::move(persist)),
      fault_injector_(std::move(fault_injector)) {}

void SegmentStore::write_at(std::uint64_t offset, const void* data,
                            std::size_t size) {
    if (fault_injector_) fault_injector_(SegmentCommitPoint::BeforeDataWrite);
    output_.write_at(offset, data, size);
}

bool SegmentStore::commit_range(std::uint64_t offset, std::uint64_t length,
                                std::string source) {
    if (length == 0 || length > std::numeric_limits<std::uint64_t>::max() - offset) {
        throw std::invalid_argument("Invalid completed segment range");
    }

    std::lock_guard<std::mutex> lock(mutex_);
    output_.flush_durable();
    if (fault_injector_) fault_injector_(SegmentCommitPoint::AfterDataPersisted);

    SegmentRangeRecord record{offset, length, std::move(source)};
    if (persist_ && !persist_(record)) return false;
    committed_ranges_.push_back(record);
    if (fault_injector_) fault_injector_(SegmentCommitPoint::AfterRangeRegistered);
    return true;
}

std::vector<SegmentRangeRecord> SegmentStore::committed_ranges() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return committed_ranges_;
}

} // namespace falcon
