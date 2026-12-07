#pragma once

#include "find_entities_profile.hpp"
#include "rpc_locator.hpp"

#include <array>
#include <cstring>

namespace fl_server_patch::find_detail {

using Address = std::uintptr_t;
using Symbol = find_profile::Symbol;
using Query = std::uintptr_t (*)(Address manager, const float* position,
    Address must, Address cant, Address oneof, Address output, float radius);
using RegisteredQuery = std::uintptr_t (*)(Address manager, const float* position,
    std::uint32_t tag_id, Address output, float radius);
using LightQuery = std::uintptr_t (*)(Address manager, const float* position,
    float* accumulated, const float* threshold);
using Allocate = void* (*)(std::size_t);
using Release = void (*)(void*);
using SortPartition = void (*)(Address*, Address*, std::size_t, const float*);
using SortFinish = void (*)(Address*, Address*, const float*);

struct Targets {
    std::array<Address, static_cast<std::size_t>(Symbol::count)> addresses{};
    Address get(Symbol symbol) const { return addresses[static_cast<std::size_t>(symbol)]; }
};

struct ApiTargets {
    Address count_wrapper = 0;
    bool tags = false;
    Address client_list = 0, client_record = 0, create_table = 0;
    Address path_wrapper = 0, path_fetch = 0, path_copy = 0;
};

template <typename T>
T read(Address address, std::size_t offset = 0)
{
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address + offset), sizeof(value));
    return value;
}

bool locate(const dst::Image& image, Targets& result);
Address locate_registered(const dst::Image& image, const Targets& targets);
Address locate_light(const dst::Image& image, const Targets& targets);
ApiTargets locate_apis(const dst::Image& image, const Targets& targets);
bool locate_first(const dst::Image& image, Address& wrapper, Address& query);
bool locate_tag_mutation(const dst::Image& image, bool adding, Address& wrapper, Address& operation);
void configure(Query original, Allocate allocate, Release release,
               SortPartition partition, SortFinish finish);
void configure_registered(RegisteredQuery original);
void configure_count(Query query);
void configure_light(LightQuery original);
std::uintptr_t query(Address manager, const float* position, Address must,
                     Address cant, Address oneof, Address output, float radius);
std::uintptr_t query_count(Address manager, const float* position, Address must,
                           Address cant, Address oneof, Address output, float radius);
std::uintptr_t query_registered(Address manager, const float* position,
                                std::uint32_t tag_id, Address output, float radius);
Address first_with_tag(Address manager, Address tag);
std::uintptr_t query_light(Address manager, const float* position,
                           float* accumulated, const float* threshold);
void* allocate_snapshot(std::size_t bytes);
void release_snapshot(void* pointer);
// Borrow the inactive cell buffer; nullptr requests native sort fallback.
// Return successful loans with release_snapshot after writing sorted results.
void* acquire_sort_cache(std::size_t bytes);
void configure_path(Address fetch, Address copy);
std::uint8_t fetch_path(Address pathfinder, unsigned int handle, Address output);
Address copy_path(Address output, Address source);
void release_path(void* pointer);
void sort_partition(Address* first, Address* last, std::size_t depth, const float* position);
void sort_finish(Address* first, Address* last, const float* position);
// False leaves the native pointer array untouched, ready for both native stages.
bool cached_distance_sort(Address* first, Address* last, std::size_t depth, const float* position);

} // namespace fl_server_patch::find_detail
