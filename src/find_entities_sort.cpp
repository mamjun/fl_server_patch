#include "find_entities_detail.hpp"

#include <new>
#include <xmmintrin.h>

namespace fl_server_patch::find_detail {
namespace {

struct Entry {
    Address entity;
    float distance;
};
static_assert(sizeof(Entry) == 16);

constexpr std::size_t insertion_threshold = 16;
constexpr std::size_t inline_count = 64;
constexpr std::size_t max_cache_bytes = 4 * 1024 * 1024;

// Normal game coordinates and finite squared distances are assumed. The branch
// and movement order follows the native sort, including choices for equal keys.
// Do not replace it with std::sort/stable_sort or add an ID tie breaker.
void exchange(Entry& left, Entry& right)
{
    const Entry saved = left;
    left = right;
    right = saved;
}

// Native 0x1BD8D0: move median(first+1, middle, last-1) to first.
void median_to_first(Entry* first, Entry* middle, Entry* end)
{
    Entry* a = first + 1;
    if (a->distance < middle->distance) {
        if (middle->distance < end->distance) exchange(*first, *middle);
        else if (a->distance < end->distance) exchange(*first, *end);
        else exchange(*first, *a);
    } else {
        if (a->distance < end->distance) exchange(*first, *a);
        else if (middle->distance < end->distance) exchange(*first, *end);
        else exchange(*first, *middle);
    }
}

Entry* partition(Entry* first, Entry* last)
{
    median_to_first(first, first + (last-first)/2, last-1);
    const float pivot = first->distance;
    Entry* left = first+1;
    Entry* right = last;
    for (;;) {
        while (left->distance < pivot) ++left;
        --right;
        while (pivot < right->distance) --right;
        if (left >= right) return left;
        exchange(*left, *right);
        ++left;
    }
}

// Native 0x1BD680: descend to a leaf, then push the saved value up.
// Equal children select the RIGHT child; equal parents stop upward movement.
void adjust_heap(Entry* first, std::size_t hole, std::size_t count, Entry value)
{
    const std::size_t top = hole;
    std::size_t child = hole;
    while (child < (count-1)/2) {
        child = 2*(child+1);
        if (first[child].distance < first[child-1].distance) --child;
        first[hole] = first[child];
        hole = child;
    }
    if ((count & 1) == 0 && child == (count-2)/2) {
        child = 2*(child+1);
        first[hole] = first[child-1];
        hole = child-1;
    }
    while (hole > top) {
        const auto parent = (hole-1)/2;
        if (!(first[parent].distance < value.distance)) break;
        first[hole] = first[parent];
        hole = parent;
    }
    first[hole] = value;
}

void heap_sort(Entry* first, Entry* last)
{
    const auto count = static_cast<std::size_t>(last-first);
    auto parent = (count-2)/2;
    for (;;) {
        adjust_heap(first, parent, count, first[parent]);
        if (parent == 0) break;
        --parent;
    }
    while (last-first > 1) {
        --last;
        const Entry saved = *last;
        *last = *first;
        adjust_heap(first, 0, static_cast<std::size_t>(last-first), saved);
    }
}

void introsort(Entry* first, Entry* last, std::size_t depth)
{
    while (static_cast<std::size_t>(last-first) > insertion_threshold) {
        if (depth == 0) {
            heap_sort(first, last);
            return;
        }
        --depth;
        Entry* cut = partition(first, last);
        introsort(cut, last, depth); // Native recurses right, then iterates left.
        last = cut;
    }
}

// Native 0x1BA620. The guarded prefix establishes a minimum sentinel.
void insert_unguarded(Entry* at)
{
    const Entry saved = *at;
    Entry* previous = at-1;
    while (saved.distance < previous->distance) {
        *at = *previous;
        at = previous;
        --previous;
    }
    *at = saved;
}

// Native 0x1BA6D0: new minima move to front; other items use linear insertion.
void insertion_sort(Entry* first, Entry* last)
{
    if (first == last) return;
    for (Entry* at = first+1; at != last; ++at) {
        if (at->distance < first->distance) {
            const Entry saved = *at;
            for (Entry* slot = at; slot != first; --slot) *slot = *(slot-1);
            *first = saved;
        } else {
            insert_unguarded(at);
        }
    }
}

// Native 0x1BA810: guarded first 16, then unguarded remaining entries.
void finish_sort(Entry* first, Entry* last)
{
    if (static_cast<std::size_t>(last-first) <= insertion_threshold) {
        insertion_sort(first, last);
        return;
    }
    Entry* prefix_end = first+insertion_threshold;
    insertion_sort(first, prefix_end);
    for (Entry* at = prefix_end; at != last; ++at) insert_unguarded(at);
}

float squared_distance(float x, float y, float z, const float* position)
{
    // SSE scalar subtract/multiply/add with the native (x*x+y*y)+z*z
    // grouping. This source is compiled without fast-math or FMA contraction.
    const __m128 dx = _mm_sub_ss(_mm_set_ss(x), _mm_load_ss(position));
    const __m128 dy = _mm_sub_ss(_mm_set_ss(y), _mm_load_ss(position+1));
    const __m128 dz = _mm_sub_ss(_mm_set_ss(z), _mm_load_ss(position+2));
    const __m128 xy = _mm_add_ss(_mm_mul_ss(dx, dx), _mm_mul_ss(dy, dy));
    return _mm_cvtss_f32(_mm_add_ss(xy, _mm_mul_ss(dz, dz)));
}

} // namespace

bool cached_distance_sort(Address* first, Address* last, std::size_t depth, const float* position)
{
    const auto begin_address = reinterpret_cast<Address>(first);
    const auto end_address = reinterpret_cast<Address>(last);
    const auto count = (end_address-begin_address)/sizeof(Address);
    if (count < 2) return true; // Like native, don't inspect coordinates here.
    if (count > max_cache_bytes/sizeof(Entry)) return false;

    Entry small[inline_count];
    void* storage = count > inline_count ? acquire_sort_cache(count * sizeof(Entry)) : nullptr;
    if (count > inline_count && storage == nullptr) return false;
    Entry* entries = storage == nullptr ? small : static_cast<Entry*>(storage);
    for (std::size_t i = 0; i < count; ++i) {
        // Validated sort functions read inline position fields +488/+492/+496.
        const Address entity = first[i];
        const float x = read<float>(entity, 488);
        const float y = read<float>(entity, 492);
        const float z = read<float>(entity, 496);
        const float distance = squared_distance(x, y, z, position);
        // The shared heap previously held cell pointers. Start each trivial
        // Entry's lifetime explicitly before reading it as sorting storage.
        ::new (static_cast<void*>(entries + i)) Entry{entity, distance};
    }
    introsort(entries, entries+count, depth);
    finish_sort(entries, entries+count);
    // All fallback checks precede sorting and changes to the native array.
    for (std::size_t i = 0; i < count; ++i) first[i] = entries[i].entity;
    if (storage != nullptr) release_snapshot(storage);
    return true;
}

} // namespace fl_server_patch::find_detail
