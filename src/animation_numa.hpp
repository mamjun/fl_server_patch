#pragma once

#include <cstddef>
#include <cstdint>

namespace fl_server_patch::animation_numa {
// Startup main thread must already be confined to CPUs in one NUMA node.
// A negative node disables replication, retaining the original shared cache.
void configure(bool requested) noexcept;
int node() noexcept;

// A new MAP_SHARED tmpfs range, still PROT_NONE and unlocked. Installs the
// inode's strict node policy BEFORE fallocate creates any backing pages.
bool preallocate(int fd, void* mapping, std::size_t bytes,
                 std::uint64_t offset, int target_node) noexcept;

// Called only for immutable published ranges, under the snapshot storage lock.
// Returns an owned read-only fd for this node's range (file offset zero).
// -1 means use the original source. Source-node readers need no second copy.
int replica(int directory, const char* prefix, std::uint32_t segment,
            int source_fd, std::uint64_t offset, std::size_t bytes,
            int source_node) noexcept;
void report() noexcept;
} // namespace fl_server_patch::animation_numa
