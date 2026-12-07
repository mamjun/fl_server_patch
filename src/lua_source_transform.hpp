#pragma once
#include "find_entity_by_detail.hpp"

namespace fl_server_patch::lua_source_transform {
using State = find_by_detail::State;
using LoadBuffer = int (*)(State*, const char*, std::size_t, const char*);

// Uses the shared native loader relay, including when bytecode caching is off.
void configure(const find_by_detail::Targets& targets, find_by_detail::Address rawgeti,
               find_by_detail::Address ref, find_by_detail::Address tocfunction, LoadBuffer loader);
bool available();

// Internal Lua binding: bind(dispatch, failed, filename, reload, ...). One batch per active VM,
// before loading targets; dispatch(filename, original_source) returns text or nil.
int bind(State* state);

// Called before cache lookup. True means a target was consumed and status is the
// loader result. Ordinary loads do not enter Lua; once-only targets are removed,
// while reload targets remain. An empty batch skips lookup.
bool load(State* state, const char* source, std::size_t size, const char* name, int& status);
} // namespace fl_server_patch::lua_source_transform
