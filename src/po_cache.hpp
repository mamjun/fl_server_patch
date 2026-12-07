#pragma once
#include "find_entity_by_detail.hpp"
#include "rpc_locator.hpp"
namespace fl_server_patch::po_cache {
bool configure(const dst::Image& image, const find_by_detail::Targets& targets);
// Returns a Lua C function that builds one source-transform entry, or null when disabled.
find_by_detail::CFunction patch_builder();
}
