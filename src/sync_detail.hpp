#pragma once

#include "rpc_locator.hpp"
#include "sync_profile.hpp"

#include <array>
#include <cstring>
#include <vector>

namespace fl_server_patch::sync_detail {

using Address = std::uintptr_t;
using Symbol = sync_profile::Symbol;

struct Targets {
    std::array<Address, static_cast<std::size_t>(Symbol::count)> addresses{};
    Address construction_thunk = 0;
    Address destruction_thunk = 0;
    Address dead_thunk = 0;
    struct {
        unsigned int profile_enter, construction_to_active, construction_to_other, destruction;
    } source_lines{};

    Address get(Symbol symbol) const { return addresses[static_cast<std::size_t>(symbol)]; }
};

template <typename T>
T read(Address base, std::size_t offset = 0)
{
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(value));
    return value;
}

template <typename T>
void write(Address base, std::size_t offset, T value)
{
    std::memcpy(reinterpret_cast<void*>(base + offset), &value, sizeof(value));
}

struct SearchRoots;
bool locate(const dst::Image& image, const SearchRoots& roots, Targets& targets);

using Query = void (*)(Address connection, Address constructions, Address destructions);
void configure_map_api(const Targets& targets);
bool candidate_present(Address map, Address key);
void apply_candidate_changes(Address map, const std::vector<Address>& removed,
                             const std::vector<Address>& added, bool erased);
void configure(const Targets& targets, Query original, bool cache_client, bool batch_erase, bool batch_insert);
void query(Address connection, Address constructions, Address destructions);

} // namespace fl_server_patch::sync_detail
