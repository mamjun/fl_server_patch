#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace fl_server_patch::netvar_dirty {
using Address = std::uintptr_t;
using Setter = Address (*)(Address, Address);
constexpr std::size_t type_count = 15;
enum class Hook : std::size_t { encode, post, pristine, mark_all, registration, destroy, retire, local_events, count };
constexpr std::size_t hook_count = static_cast<std::size_t>(Hook::count);

struct Native {
    std::array<Address, hook_count> original{};
    std::array<Setter, type_count> setters{}; // Native set (vtable+64) for each type.
    Address tree_next = 0;
    Address reserve_bits = 0;
    Address set_used = 0;
    Address logger = 0;
    Address logger_slot = 0;
    Address event_insert = 0;
    Address event_emit = 0;
    Address event_destroy = 0;
};

// Installed at startup, before native NetVar objects exist. Everything below
// runs on the simulation thread; callbacks never read another shard's objects.
void configure(const Native& native);
const std::array<Setter, type_count>& setter_callbacks();
const std::array<Address, hook_count>& hook_callbacks();
} // namespace fl_server_patch::netvar_dirty
