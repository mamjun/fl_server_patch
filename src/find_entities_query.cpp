#include "find_entities_detail.hpp"
#include "find_entities_extra_profile.hpp"

#include <new>

namespace fl_server_patch::find_detail {
namespace {

Query original_query = nullptr;
Query count_query = nullptr;
RegisteredQuery original_registered = nullptr;
LightQuery original_light = nullptr;
Allocate game_allocate = nullptr;
Release game_release = nullptr;
SortPartition original_partition = nullptr;
SortFinish original_finish = nullptr;

struct Scratch;
thread_local Scratch* current_scratch = nullptr;

// One heap buffer per thread, borrowed by its outermost query and returned
// afterward. Cells and the final sort reuse storage, never cached contents.
struct RetainedScratch {
    void* heap = nullptr;
    std::size_t capacity = 0;

    ~RetainedScratch()
    {
        ::operator delete(heap);
    }
};
thread_local RetainedScratch retained_scratch;

// Only one cell snapshot is live at a time in the validated native query. A
// nested ordinary/registered/light query gets a separate scope and restores its parent.
struct Scratch {
    static constexpr std::size_t inline_bytes = 64 * sizeof(Address);
    static constexpr std::size_t initial_heap_bytes = 1024 * 1024;
    static constexpr std::size_t retained_limit = 32 * initial_heap_bytes;

    alignas(std::max_align_t) unsigned char small[inline_bytes];
    void* heap = nullptr;
    std::size_t capacity = inline_bytes;
    bool busy = false;
    bool sorted = false;
    Scratch* previous;

    Scratch() : previous(current_scratch)
    {
        if (previous == nullptr && retained_scratch.heap != nullptr) {
            heap = retained_scratch.heap;
            capacity = retained_scratch.capacity;
            retained_scratch.heap = nullptr;
        }
        current_scratch = this;
    }
    ~Scratch()
    {
        // Keep this scope active while releasing storage; allocator-triggered
        // nested queries, if any, must still restore this scope, not its parent.
        if (previous == nullptr) {
            retained_scratch.heap = heap;
            retained_scratch.capacity = capacity;
        } else if (heap != nullptr) {
            ::operator delete(heap);
        }
        current_scratch = previous;
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;

    void* buffer() { return heap != nullptr ? heap : small; }

    void* acquire(std::size_t bytes, bool optional = false)
    {
        // Sort storage is optional; snapshots must keep native allocation
        // behavior when the shared buffer cannot service the request.
        if (busy || bytes > retained_limit) return optional ? nullptr : game_allocate(bytes);
        if (bytes > capacity) {
            // Outermost queries retain 1/2/4/8/16/32 MiB across calls. Nested
            // scopes keep independent, exactly-sized temporary storage.
            std::size_t next_capacity = bytes;
            if (previous == nullptr) {
                next_capacity = capacity < initial_heap_bytes ? initial_heap_bytes : capacity;
                while (next_capacity < bytes) next_capacity *= 2;
            }
            // The previous cell has been consumed: no old contents need copying.
            // Keep the previous buffer until the replacement has been obtained.
            void* replacement = ::operator new(next_capacity, std::nothrow);
            if (replacement == nullptr) return optional ? nullptr : game_allocate(bytes);
            ::operator delete(heap);
            heap = replacement;
            capacity = next_capacity;
        }
        busy = true;
        return buffer();
    }

    bool release(void* pointer)
    {
        if (!busy || pointer != buffer()) return false;
        busy = false;
        return true;
    }
};

} // namespace

void configure(Query original, Allocate allocate, Release release,
               SortPartition partition, SortFinish finish)
{
    original_query = original;
    game_allocate = allocate;
    game_release = release;
    original_partition = partition;
    original_finish = finish;
}

void configure_registered(RegisteredQuery original)
{
    original_registered = original;
}

void configure_count(Query query)
{
    count_query = query;
}

void configure_light(LightQuery original)
{
    original_light = original;
}

std::uintptr_t query(Address manager, const float* position, Address must,
                     Address cant, Address oneof, Address output, float radius)
{
    Scratch scratch;
    // Keep native filtering and enumeration. Selected internal calls use our
    // scratch helpers and cached-distance sort, with both native sort stages
    // retained as the fallback for unsupported inputs or unavailable storage.
    return original_query(manager, position, must, cant, oneof, output, radius);
}

std::uintptr_t query_count(Address manager, const float* position, Address must,
                           Address cant, Address oneof, Address, float radius)
{
    Scratch scratch;
    std::size_t matches = 0;
    // The private native copy increments this scalar instead of appending to
    // a vector, and returns before either sorting stage. Lua is called later,
    // after both the counter and Scratch scope have finished.
    count_query(manager, position, must, cant, oneof,
                reinterpret_cast<Address>(&matches), radius);
    return matches;
}

std::uintptr_t query_registered(Address manager, const float* position,
                                std::uint32_t tag_id, Address output, float radius)
{
    Scratch scratch;
    // Preserve the native ID validation, filtering, enumeration and warnings.
    // Radius is a float in XMM0 (Hex-Rays' inferred double is not the ABI).
    return original_registered(manager, position, tag_id, output, radius);
}

std::uintptr_t query_light(Address manager, const float* position,
                           float* accumulated, const float* threshold)
{
    Scratch scratch;
    // Enter only after the native ambient-light threshold check. Both native
    // delete sites release snapshots into this scope, including early return.
    // The result is written through accumulated; preserve the native RAX too.
    return original_light(manager, position, accumulated, threshold);
}

Address first_with_tag(Address manager, Address tag)
{
    namespace extra = find_extra_profile;
    // Keep all three native lists and their order. No allocation, callbacks or
    // persistent result cache: tag changes and entity lifetimes remain native.
    // The wrapper already hashed the string; don't copy its string metadata
    // or call the generic contains helper for every candidate entity.
    std::uint32_t key = 0;
    bool have_key = false;
    for (const auto list : extra::first_list_offsets) {
        for (auto at = read<Address>(manager, list);
             at != read<Address>(manager, list + sizeof(Address)); at += sizeof(Address)) {
            if (!have_key) { key = read<std::uint32_t>(tag); have_key = true; }
            const auto entity = read<Address>(at);
            const auto set = entity + extra::entity_tag_set;
            const auto count = read<std::uint32_t>(set, extra::tag_count);
            if (count == 0) continue;
            const auto data = read<Address>(set, extra::tag_data);
            std::size_t first = 0;
            std::size_t remaining = count;
            while (remaining != 0) {
                const auto half = remaining / 2;
                const auto middle = first + half;
                if (read<std::uint32_t>(data, middle * sizeof(std::uint32_t)) < key) {
                    first = middle + 1;
                    remaining -= half + 1;
                } else {
                    remaining = half;
                }
            }
            if (first != count && read<std::uint32_t>(data, first * sizeof(std::uint32_t)) == key)
                return entity;
        }
    }
    return 0;
}

void* allocate_snapshot(std::size_t bytes)
{
    return current_scratch != nullptr ? current_scratch->acquire(bytes) : game_allocate(bytes);
}

void release_snapshot(void* pointer)
{
    if (current_scratch == nullptr || !current_scratch->release(pointer)) game_release(pointer);
}

void* acquire_sort_cache(std::size_t bytes)
{
    // Both native queries release their final cell before sorting. Optional
    // acquisition preserves native-sort fallback without enabling exceptions.
    return current_scratch != nullptr ? current_scratch->acquire(bytes, true) : nullptr;
}

namespace {
using FetchPath = std::uint8_t (*)(Address, unsigned int, Address);
using CopyPath = Address (*)(Address, Address);
FetchPath original_path_fetch = nullptr;
CopyPath original_path_copy = nullptr;

// Fixed storage survives Lua non-local exits. An abandoned busy slot is NEVER
// reused: after four such exits this thread falls back to native allocations.
// No TLS pointer to a C++ stack frame remains live while Lua constructs tables.
struct PathSlot {
    alignas(std::max_align_t) unsigned char bytes[64 * 12];
    bool busy = false;
};
thread_local PathSlot path_slots[4]{};
struct PathScope;
thread_local PathScope* current_path = nullptr;
struct PathScope {
    Address output;
    PathSlot* slot;
    bool copied = false;
    PathScope* previous;
    PathScope(Address out, PathSlot* storage)
        : output(out), slot(storage), previous(current_path) { current_path = this; }
    ~PathScope() { current_path = previous; }
};
} // namespace

void configure_path(Address fetch, Address copy)
{
    original_path_fetch = reinterpret_cast<FetchPath>(fetch);
    original_path_copy = reinterpret_cast<CopyPath>(copy);
}

std::uint8_t fetch_path(Address pathfinder, unsigned int handle, Address output)
{
    PathSlot* slot = nullptr;
    for (auto& candidate : path_slots) {
        if (!candidate.busy) { slot = &candidate; break; }
    }
    // Scope ends before the native Lua wrapper constructs any tables. Its
    // snapshot stays reserved until the wrapper's specific delete CALL.
    PathScope scope(output, slot);
    return original_path_fetch(pathfinder, handle, output);
}

Address copy_path(Address output, Address source)
{
    auto* scope = current_path;
    const auto first = read<Address>(source);
    const auto last = read<Address>(source, sizeof(Address));
    if (scope != nullptr && scope->output == output && scope->slot != nullptr
        && !scope->slot->busy && !scope->copied && last >= first && last != first
        && last-first <= sizeof(scope->slot->bytes) && (last-first)%12 == 0
        && read<Address>(output) == 0 && read<Address>(output, sizeof(Address)) == 0
        && read<Address>(output, 2*sizeof(Address)) == 0) {
        auto* slot = scope->slot;
        slot->busy = true;
        scope->copied = true;
        std::memcpy(slot->bytes, reinterpret_cast<const void*>(first), last-first);
        const auto begin = reinterpret_cast<Address>(slot->bytes);
        const Address vector[] = {begin, begin+(last-first), begin+(last-first)};
        std::memcpy(reinterpret_cast<void*>(output), vector, sizeof(vector));
        return output;
    }
    return original_path_copy(output, source);
}

void release_path(void* pointer)
{
    for (auto& slot : path_slots) {
        if (pointer == slot.bytes && slot.busy) { slot.busy = false; return; }
    }
    game_release(pointer);
}

void sort_partition(Address* first, Address* last, std::size_t depth, const float* position)
{
    auto* scratch = current_scratch;
    if (scratch != nullptr) {
        scratch->sorted = false;
        // Complete both stages here. The immediately following finish call
        // consumes this marker. Nested queries have their own Scratch scope.
        if (cached_distance_sort(first, last, depth, position)) {
            scratch->sorted = true;
            return;
        }
    }
    original_partition(first, last, depth, position);
}

void sort_finish(Address* first, Address* last, const float* position)
{
    auto* scratch = current_scratch;
    if (scratch != nullptr) {
        const bool done = scratch->sorted;
        scratch->sorted = false;
        if (done) return;
    }
    original_finish(first, last, position);
}

} // namespace fl_server_patch::find_detail
