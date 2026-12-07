#pragma once
#include "find_entity_by_detail.hpp"
#include "rpc_locator.hpp"

namespace fl_server_patch::lua_bytecode_cache {

// Locates known luaL_loadbuffer callers and the stock undump rejection call.
// Only exact private cache/probe inputs may pass the latter; Lua API entries
// and all subsequent native bytecode validation remain untouched.
// The shared source-transform relay remains usable with enable_cache=false;
// cache-only discovery failures also leave source transformation available.
bool install(const dst::Image& image, const find_by_detail::Targets& targets, bool enable_cache);

// Called from the existing Sim-registration relay before scripts/main.lua.
// Probes dump/load/dump compatibility and binds the active VM identity.
// It does not wrap kleiloadlua or execute the probe's compiled script.
void register_bootstrap(find_by_detail::State* state);
// Availability after probing the currently registered VM.
bool ready_for_scripts();

} // namespace fl_server_patch::lua_bytecode_cache
