#pragma once

namespace fl_server_patch::lua_bytecode_cache {

inline constexpr char bootstrap_source[] = R"FLBC(-- Runs from the existing Sim registration relay, before scripts/main.lua.
-- It records the active VM's real binary-chunk format. Cache hits are handled
-- natively at luaL_loadbuffer call sites, after outer kleiloadlua wrappers.
local set_identity, probe = ...
if type(set_identity) ~= "function" or type(probe) ~= "function" then
    return false
end

-- Native code compiles its own fixed sample, dumps it, loads it using a
-- one-use private permit, and verifies a second dump. This callback accepts
-- no caller-provided bytecode and cannot be retained as a public binary loader.
local bytes = probe()
if type(bytes) ~= "string" or #bytes == 0 then return false end

-- Lua 5.1 and LuaJIT dumps encode their real VM bytecode format. Including
-- _VERSION makes accidental identity reuse across unrelated VMs explicit.
-- The callback returns a non-nil sentinel only after identity setup succeeds.
-- Lua's type() intentionally does not distinguish light and full userdata.
return set_identity("FLBCV2-private-undump-v1\0" .. _VERSION .. "\0" .. bytes) ~= nil
)FLBC";

} // namespace fl_server_patch::lua_bytecode_cache
