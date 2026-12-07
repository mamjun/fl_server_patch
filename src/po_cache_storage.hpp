#pragma once
#include <cstddef>
#include <cstdint>

namespace fl_server_patch::po_cache::storage {
struct Stamp {
    std::uint64_t size;
    std::int64_t seconds, nanoseconds;
};
struct Ticket { Stamp stamp; unsigned char key[32]; };
struct View {
    const unsigned char* data{};
    std::size_t size{};
    std::uint32_t count{};
    void* owner{};
};
// A true result identifies the PO path/version. Only the manager exposes a miss ticket to Lua.
// Views pin immutable mmap snapshots across protected Lua calls, including GC.
bool lookup(const char* path, Ticket& ticket, View& view) noexcept;
void release(View& view) noexcept;
// Payload: repeated native uint64 key/value lengths followed by their bytes.
// Only one current file per PO path; scripts.zip size/mtime controls freshness.
bool publish(const Ticket& ticket, const void* data, std::size_t size,
             std::uint32_t count) noexcept;
}
