#pragma once

#include "find_entity_by_detail.hpp"
#include "patch_config.hpp"
#include "rpc_locator.hpp"

namespace fl_server_patch::startup_lua {

// Binds the verified Lua API and records startup and runtime Lua features.
// Returns false when none can be enabled or the native API graph is unusable.
bool configure(const dst::Image& image, const find_by_detail::Targets& targets,
               const Config& config, bool find_entity_by_ready);

// Called from the existing TheSim registration relay, before scripts/main.lua.
// Registers startup and runtime source transforms in one batch as requested.
void register_loader(find_by_detail::State* state, bool query_registered);

} // namespace fl_server_patch::startup_lua
