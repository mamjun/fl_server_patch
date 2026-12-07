#pragma once
#include <cstddef>
#include <cstdint>

namespace fl_server_patch::shared_cache_storage {
// All cache writers on this UID/mount serialize allocation and leave at least
// max(1 GiB, 25% of tmpfs) available. Existing/foreign allocations count too.
// Returns false with errno; callers retain their native fallback.
bool preallocate(int fd, std::uint64_t offset, std::size_t bytes) noexcept;

// New, disposable snapshots live separately from reusable and legacy entries.
// Register both descriptors at owner binding, retaining them until process exit.
// An old reader's pin prevents a new manager from creating another generation.
int open_generation(int entries, const unsigned char (&generation)[16],
                    bool create, int& lifetime_lease) noexcept;
// Called only after election + manager locks, before publishing a generation.
// Fails if this namespace still has old participants, or cleanup is incomplete.
// Also collects unleased new-protocol generations in historical namespaces.
// Reclaim coordination history locally and in idle namespaces. Legacy flat snapshots
// without participant leases are only collected in the restarting namespace.
// Upgrading from pre-lease binaries requires stopping that whole shard group.
bool prepare_manager(int coordinator_root, int directory, int entries) noexcept;
}
