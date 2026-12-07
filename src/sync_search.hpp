#pragma once

#include "sync_detail.hpp"

namespace fl_server_patch::sync_detail {
inline constexpr Symbol root_symbols[] = {Symbol::query, Symbol::construction, Symbol::destruction,
                                          Symbol::entity_dead, Symbol::server_mode};
struct SearchRoots {
    std::array<Address, 5> sync{};
    std::array<Address, 3> thunks{}; // construction, destruction, entity_dead
    Address sleep_root{}, sleep_check{};
};
void prescan_sync_roots(const dst::Image& image);
bool load_sync_roots(const dst::Image& image);
bool startup_roots(const dst::Image& image, bool need_sync, bool need_awake, bool need_batch, SearchRoots& roots);
bool matches_thunk(const dst::Image& image, Address thunk, Address function);
} // namespace fl_server_patch::sync_detail
