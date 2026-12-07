#pragma once
#include <cstddef>
#include <cstdint>

namespace fl_server_patch::animation_cache {

struct Buffer { unsigned char* begin; unsigned char* end; unsigned char* capacity; };
static_assert(sizeof(Buffer) == 24);

struct Native {
    void* (*open_archive)(const void*, std::uint32_t);
    int (*close_archive)(void*);
    std::uint32_t (*extract)(void*, const char*, Buffer*);
    int (*locate)(void*, const char*, int);
    int (*info)(void*, void*, void*, unsigned long, void*, unsigned long, void*, unsigned long);
    int (*open_member)(void*);
    int (*read_member)(void*, void*, unsigned int);
    int (*close_member)(void*);
    void (*grow)(Buffer*, std::size_t);
};

enum class LoadResult { hit, clean_miss, dirty_miss };
// Caller-owned scope state. Every LoadFile pushes one, including nested loads
// that cannot stage, so an inner scope can never inherit outer write authority.
struct SnapshotPublication {
    void* pending{};
    SnapshotPublication* previous{};
    bool staging{};
};

// All addresses are resolved and checked before any call is patched.
bool configure(const Native& native, bool animation_cache_enabled, bool buffer_fill_enabled);
bool initialize_storage();
bool manager_role();
// A LoadFile scope can stage newly decompressed members without making them
// visible to readers. Finishing publishes a staged member only when its
// snapshot result was not adopted; failed loads retain both fallback members.
// A successfully adopted member's private temporary is removed.
void begin_snapshot_publication(SnapshotPublication& publication,
                                bool snapshot_candidate) noexcept;
void finish_snapshot_publication(SnapshotPublication& publication,
                                 bool publish_anim, bool publish_build) noexcept;
// Manager publication writes a private temporary inode and atomically replaces
// its final name. Published inodes are never opened for writing or truncated.
// Blob source arguments are precomputed 32-byte file-metadata keys.
// Published payloads are trusted without content hashing.
// Generic manager/reader-only blobs for Lua bytecode and other derived data.
// kind>=3 keeps their namespace separate from animation and legacy PO entries.
// Caller owns and frees a successful payload with std::free.
bool read_blob(const void* source, std::size_t size, std::uint32_t kind,
               void*& payload, std::size_t& length);
// True only after the complete read-only inode has been published successfully.
bool write_blob(const void* source, std::size_t size, std::uint32_t kind,
                const void* payload, std::size_t length);
void cancel_configuration();
void* open_archive(const void* data, std::uint32_t size, const char* path);
int close_archive(void* archive);
std::uint32_t extract(void* archive, const char* member, Buffer* output);

} // namespace fl_server_patch::animation_cache
