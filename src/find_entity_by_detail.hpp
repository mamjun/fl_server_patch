#pragma once
#include "find_entity_by_profile.hpp"
#include <array>
#include <cstring>

namespace fl_server_patch::find_by_detail {
using Address = std::uintptr_t;
using Symbol = find_by_profile::Symbol;
struct State;
using CFunction = int (*)(State*);
struct Targets {
    std::array<Address, static_cast<std::size_t>(Symbol::count)> addresses{};
    Address get(Symbol s) const { return addresses[static_cast<std::size_t>(s)]; }
};
template<class T> T read(Address at, std::size_t offset=0)
{
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(at+offset), sizeof(value));
    return value;
}
bool configure(const Targets& targets, bool enable_query);
void register_method(State* state, int index, const char* name);
} // namespace fl_server_patch::find_by_detail
