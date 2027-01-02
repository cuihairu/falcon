#include <falcon/connects/fetch_result.hpp>

#include <algorithm>
#include <limits>
#include <utility>

namespace falcon::connects {

DelegatedFetchResultCommitter::DelegatedFetchResultCommitter(
    DelegatedFetchAuthority& authority, WriteSink sink, PersistSink persist)
    : authority_(authority),
      sink_(std::move(sink)),
      persist_(std::move(persist)) {}

SubmitStatus DelegatedFetchResultCommitter::submit(
    const GroupPublicKey& assistant, std::uint64_t lease_id,
    std::uint64_t offset, const std::vector<std::uint8_t>& chunk) {
    const auto* lease = authority_.find_lease(lease_id);
    if (!lease || lease->assistant != assistant) {
        return SubmitStatus::kInvalidLease;
    }
    return submit_lease(*lease, assistant, offset, chunk);
}

SubmitStatus DelegatedFetchResultCommitter::submit_lease(
    const FetchLease& lease, const GroupPublicKey& assistant,
    std::uint64_t offset, const std::vector<std::uint8_t>& chunk) {
    const std::uint64_t lease_id = lease.lease_id;
    if (lease.assistant != assistant) return SubmitStatus::kInvalidLease;
    if (lease.authority_generation != authority_.generation()
        || !authority_.is_authorized(assistant, lease_id)) {
        return SubmitStatus::kStaleLease;
    }

    // The caller-held copy is only a claim: the authority's stored lease is
    // the source of truth for the granted scope and assistant.
    const auto* authoritative = authority_.find_lease(lease_id);
    if (!authoritative || authoritative->assistant != assistant ||
        authoritative->scope.offset != lease.scope.offset ||
        authoritative->scope.length != lease.scope.length) {
        return SubmitStatus::kInvalidLease;
    }

    auto& assembly = assemblies_[lease_id];
    if (assembly.committed) return SubmitStatus::kCommitted;
    if (chunk.empty()) return SubmitStatus::kOutOfRange;

    const std::uint64_t begin = lease.scope.offset;
    if (lease.scope.length > std::numeric_limits<std::uint64_t>::max() - begin) {
        return SubmitStatus::kOutOfRange;  // GCOVR_EXCL_LINE
    }
    const std::uint64_t end = begin + lease.scope.length;
    if (offset < begin || offset >= end
        || static_cast<std::uint64_t>(chunk.size()) > end - offset) {
        return SubmitStatus::kOutOfRange;
    }

    if (assembly.data.empty()) {
        assembly.data.assign(lease.scope.length, 0);
        assembly.received.assign(lease.scope.length, false);
    }

    const auto relative = static_cast<std::size_t>(offset - begin);
    for (std::size_t i = 0; i < chunk.size(); ++i) {
        if (assembly.received[relative + i]) {
            // Retry of a chunk already accepted: when every byte has been
            // received but the final sink write failed earlier, retry that
            // write instead of rejecting the retry as a duplicate forever.
            if (assembly.count == assembly.received.size() && !assembly.committed) {
                return commit_assembly(assembly, begin);
            }
            return SubmitStatus::kDuplicate;
        }
    }

    if (persist_ && !persist_(offset, chunk)) return SubmitStatus::kWriteFailed;

    for (std::size_t i = 0; i < chunk.size(); ++i) {
        assembly.received[relative + i] = true;
        assembly.data[relative + i] = chunk[i];
    }
    assembly.count += chunk.size();

    if (assembly.count < assembly.received.size()) return SubmitStatus::kOk;
    return commit_assembly(assembly, begin);
}

SubmitStatus DelegatedFetchResultCommitter::commit_assembly(
    Assembly& assembly, std::uint64_t begin) {
    if (!sink_ || !sink_(begin, assembly.data)) {
        return SubmitStatus::kWriteFailed;
    }
    assembly.committed = true;
    ++commit_count_;
    return SubmitStatus::kOk;
}

std::size_t DelegatedFetchResultCommitter::received_bytes(
    std::uint64_t lease_id) const {
    const auto it = assemblies_.find(lease_id);
    return it == assemblies_.end() ? 0 : it->second.count;
}

}  // namespace falcon::connects
