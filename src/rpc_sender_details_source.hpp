#pragma once
namespace fl_server_patch::rpc_sender_source {
inline constexpr char bootstrap[]=R"FLRPCDETAILS(-- Runs before main.lua; the returned reporter is private to the Lua registry.
local kind, raw, iterate = type, rawget, next
local stringify, lower = tostring, string.lower
local sub, format, concat = string.sub, string.format, table.concat
local getinfo = debug and debug.getinfo
local globals = _G

local function scalar(value)
    local t = kind(value)
    if t == "string" then
        local text = format("%q", sub(value, 1, 160))
        return #value > 160 and text .. "(truncated)" or text
    end
    if t == "number" or t == "boolean" or t == "nil" then
        return stringify(value)
    end
    -- Do not invoke a target's __tostring or recurse into arbitrary tables.
    return "<" .. t .. ">"
end

local function targets(value)
    if kind(value) ~= "table" then return scalar(value) end
    local parts, key = {}, nil
    for i = 1, 16 do
        local entry
        key, entry = iterate(value, key)
        if key == nil then return "{" .. concat(parts, ", ") .. "}" end
        parts[i] = "[" .. scalar(key) .. "]=" .. scalar(entry)
    end
    local more = iterate(value, key)
    return "{" .. concat(parts, ", ") .. (more ~= nil and ", ...(truncated)" or "") .. "}"
end

local function rpcname(channel, ismod, namespace, code)
    local name = channel == 0 and (ismod and "CLIENT_MOD_RPC" or "CLIENT_RPC")
        or (ismod and "SHARD_MOD_RPC" or "SHARD_RPC")
    local definitions = raw(globals, name)
    if kind(definitions) ~= "table" then return "<unavailable>" end
    if ismod then
        if kind(namespace) ~= "string" then return "<unknown>" end
        definitions = raw(definitions, namespace) or raw(definitions, lower(namespace))
        if kind(definitions) ~= "table" then return "<unknown>" end
    end
    local key = nil
    for _ = 1, 512 do
        local value
        key, value = iterate(definitions, key)
        if key == nil then break end
        if (ismod and kind(value) == "table" and raw(value, "id") == code)
            or (not ismod and value == code) then
            return scalar(key)
        end
    end
    return "<unknown>"
end

local function callerstack()
    if kind(getinfo) ~= "function" then return "Lua traceback unavailable" end
    -- DST's traceback registers a global Lua error; collect frame data directly.
    local frames = {"RPC caller", "stack traceback:"}
    -- Skip this helper and the reporter, retaining the original RPC C frame.
    for level = 3, 34 do
        local info = getinfo(level, "Sln")
        if info == nil then return sub(concat(frames, "\n"), 1, 3000) end
        local source = info.short_src or info.source or "?"
        local name = kind(info.name) == "string" and " in function " .. scalar(info.name) or ""
        frames[#frames + 1] = format("\t%s:%d%s", sub(source, 1, 160), info.currentline or -1, name)
    end
    frames[#frames + 1] = "\t...(truncated)"
    return sub(concat(frames, "\n"), 1, 3000)
end

return function(channel, modflag, a1, a2, a3)
    local ismod = modflag ~= 0
    -- Preserve malformed nil/false arguments in the diagnostic as well.
    local namespace, code, destination
    if ismod then
        namespace, code, destination = a1, a2, a3
    else
        code, destination = a1, a2
    end
    local text = "channel=" .. (channel == 0 and "ClientRPC" or "ShardRPC")
        .. " variant=" .. (ismod and "mod" or "builtin")
        .. " namespace=" .. scalar(namespace)
        .. " rpc_name=" .. rpcname(channel, ismod, namespace, code)
        .. " requested_code=" .. scalar(code)
        .. " target_type=" .. kind(destination)
        .. " targets=" .. targets(destination)
        .. " resolved_targets=0"
    if destination == nil then text = text .. " target_mode=broadcast" end
    text = text .. "\n" .. callerstack()
    return sub(text, 1, 6144)
end
)FLRPCDETAILS";
}
