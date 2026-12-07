-- Collect all source transforms into one registration before main.lua.
local install, bind, patches, edits, skip_frontend, skip_mods, optimize_mod_loading,
      cache_stage_callback, po_patch, stagger_mob_wake = ...
local find, sub, concat = string.find, string.sub, table.concat
local policy = {
    skip_frontend = not not skip_frontend,
    skip_mod_scripts = not not (skip_frontend and skip_mods),
    optimize_mod_loading = not not optimize_mod_loading,
    cold_start = false,
    postinit_cache = false,
    cache_stage = cache_stage_callback,
}
FL_SERVER_PATCH_STARTUP_LUA = policy
FL_SERVER_PATCH_POSTINIT_CACHE = nil

-- Each rule belongs to one functional group. A group is atomic inside a
-- module: a failed anchor or generated syntax error drops the whole group, not
-- the independent groups in that module.
local module_rules, module_groups, group_modules = {}, {}, {}
local cold_candidate = policy.skip_mod_scripts and rawget(_G, "RUN_GLOBAL_INIT") == true
local function index_rules(source)
    for key, rules in pairs(source) do
        local indexed = module_rules[key] or {}
        local groups = module_groups[key] or {}
        local seen = {}
        for i = 1, #groups do seen[groups[i]] = true end
        for i = 1, #rules do
            local group = rules[i].group
            if type(group) ~= "string" then
                error("startup Lua rule without group: "..tostring(rules[i].label))
            end
            indexed[#indexed + 1] = rules[i]
            if not seen[group] then
                groups[#groups + 1] = group
                seen[group] = true
                local modules = group_modules[group]
                if modules == nil then
                    modules = {}
                    group_modules[group] = modules
                end
                if modules[#modules] ~= key then modules[#modules + 1] = key end
            end
        end
        module_rules[key], module_groups[key] = indexed, groups
    end
end
index_rules(edits.rules or {})
if cold_candidate then index_rules(edits.cold_start()) end

local cold_requested = false
local function requested(group)
    if group == "postinit_declaration" then
        return true
    elseif group == "refresh_server_tags" then
        return not not (skip_frontend and skip_mods)
    elseif group == "startup_stage_mods" or group == "startup_stage_gamelogic"
        or group == "startup_world_ready" then
        return cache_stage_callback ~= nil
    elseif group == "startup_skip_frontend" then
        return not not skip_frontend
    elseif group == "startup_skip_mods" then
        return not not (skip_frontend and skip_mods)
    elseif group == "cold_start" then
        return cold_requested
    elseif group == "stagger_mob_wake" then
        return not not stagger_mob_wake
    end
    return not not optimize_mod_loading
end

local group_specs = {
    startup_stage_mods = { failure = "mods_stage" },
    startup_stage_gamelogic = { failure = "gamelogic_stage" },
    startup_skip_frontend = { failure = "skip_frontend" },
    startup_skip_mods = {
        requires = { "startup_skip_frontend" },
        failure = "skip_mods",
    },
    cold_start = {
        requires = { "startup_skip_mods", "refresh_server_tags" },
        prepared_activation = "cold_start",
        failure = "cold",
    },
    postinit_query_writes = { failure = "query_writes" },
    postinit_cache = {
        requires = { "postinit_declaration" },
        callback_activation = "postinit_cache",
        failure = "postinit",
    },
}
local group_state = {}
for group, modules in pairs(group_modules) do
    group_state[group] = {
        modules = modules,
        prepared = {},
        disabled = false,
    }
end

local function log_group(group, message)
    print("[fl_server_patch] Lua group "..group..": "..tostring(message))
end

local function notify_group_failure(group, action)
    if action == "mods_stage" then
        if cache_stage_callback then cache_stage_callback("mods-unavailable") end
    elseif action == "gamelogic_stage" then
        if cache_stage_callback then cache_stage_callback("gamelogic-unavailable") end
    elseif action == "skip_frontend" then
        policy.skip_frontend = false
        policy.skip_mod_scripts = false
    elseif action == "skip_mods" then
        policy.skip_mod_scripts = false
    elseif action == "cold" then
        policy.cold_start = false
    elseif action == "query_writes" then
        policy.postinit_writes_tracked = false
    elseif action == "postinit" then
        policy.postinit_cache = false
        FL_SERVER_PATCH_POSTINIT_CACHE = nil
    end
end

local function fail_group(group, reason)
    local state = group_state[group]
    if state == nil or state.disabled then return end
    state.disabled = true
    local spec = group_specs[group] or {}
    if spec.prepared_activation then policy[spec.prepared_activation] = false end
    if spec.callback_activation then policy[spec.callback_activation] = false end
    log_group(group, "skipped: "..tostring(reason))
    notify_group_failure(group, spec.failure)
    for dependent, dependent_spec in pairs(group_specs) do
        local requires = dependent_spec.requires
        if requires then
            for i = 1, #requires do
                if requires[i] == group then
                    fail_group(dependent, "dependency "..group.." unavailable")
                    break
                end
            end
        end
    end
end

local function dependency_ok(group)
    local spec = group_specs[group] or {}
    local requires = spec.requires
    if not requires then return true end
    for i = 1, #requires do
        local state = group_state[requires[i]]
        if state == nil or state.disabled then
            fail_group(group, "dependency "..requires[i].." unavailable")
            return false
        end
    end
    return true
end

local function group_prepared(group)
    local state = group_state[group]
    if state == nil then return false end
    for i = 1, #state.modules do
        if not state.prepared[state.modules[i]] then return false end
    end
    return true
end

local function mark_prepared(group, key)
    local state = group_state[group]
    if state == nil or state.disabled then return end
    state.prepared[key] = true
    local spec = group_specs[group] or {}
    if spec.prepared_activation and group_prepared(group) then
        policy[spec.prepared_activation] = true
    end
end

-- Freeze the cross-module decision before main replaces the stock catalogs.
policy.finish_cold_preload = function(mods, language, gamelogic)
    if policy.cold_start and type(mods) == "function" and type(language) == "function"
        and type(gamelogic) == "function" and group_prepared("startup_skip_frontend")
        and group_prepared("startup_skip_mods") and group_prepared("refresh_server_tags") then
        return true
    end
    fail_group("cold_start", "required startup modules unavailable")
    return false
end

local postinit_modules, postinit_required = {}, {
    strict = true,
    mods = true,
    mainfunctions = true,
    entityscript = true,
}
policy.postinit_cache_installed = function(key)
    local state = group_state.postinit_cache
    if not optimize_mod_loading or state == nil or state.disabled
        or not postinit_required[key] then
        return
    end
    postinit_modules[key] = true
    if not group_prepared("postinit_cache") then return end
    for module in pairs(postinit_required) do
        if not postinit_modules[module] then return end
    end
    policy.postinit_cache = true
    FL_SERVER_PATCH_POSTINIT_CACHE = true
end

local function apply(source, rules, first_rule, last_rule)
    for i = first_rule, last_rule do
        local rule = rules[i]
        if rule.append then
            source = source..rule.new
        else
            local pieces, cursor, count = {}, 1, 0
            while true do
                local first, last = find(source, rule.old, cursor, true)
                if first == nil then break end
                count = count + 1
                pieces[#pieces + 1] = sub(source, cursor, first - 1)
                pieces[#pieces + 1] = rule.new
                cursor = last + 1
            end
            if count ~= rule.count then
                error("startup Lua edit "..rule.label..": expected "..rule.count..", found "..count)
            end
            pieces[#pieces + 1] = sub(source, cursor)
            source = concat(pieces)
        end
    end
    return source
end

local function syntax_ok(source, key)
    local loader = rawget(_G, "loadstring")
    if type(loader) ~= "function" then return false, "loadstring unavailable" end
    local ok, compiled, reason = pcall(loader, source, "@fl_server_patch/retry/"..key..".lua")
    if not ok then return false, compiled end
    if type(compiled) ~= "function" then return false, reason or "syntax error" end
    return true
end

local function apply_group(source, rules, key, group, check_syntax, first_rule, last_rule)
    local ok, result = pcall(apply, source, rules, first_rule, last_rule)
    if not ok then
        fail_group(group, key..".lua: "..tostring(result))
        return source, false
    end
    if check_syntax then
        local valid, reason = syntax_ok(result, key)
        if not valid then
            fail_group(group, key..".lua generated invalid syntax: "..tostring(reason))
            return source, false
        end
    end
    mark_prepared(group, key)
    return result, true
end

local function transform_rules(key, source, check_syntax)
    source = source:gsub("\r\n", "\n")
    local rules = module_rules[key] or {}
    local i = 1
    while i <= #rules do
        local group = rules[i].group
        local stop = i
        while stop < #rules and rules[stop + 1].group == group do stop = stop + 1 end
        local state = group_state[group]
        if requested(group) and state and not state.disabled and dependency_ok(group) then
            source = apply_group(source, rules, key, group, check_syntax, i, stop)
        end
        i = stop + 1
    end
    return source
end

local function fail_module_groups(key, reason)
    local groups = module_groups[key] or {}
    for i = 1, #groups do
        if requested(groups[i]) then fail_group(groups[i], reason) end
    end
    print("[fl_server_patch] "..key..".lua whole-module fallback: "..tostring(reason))
end

local function retry_module(key, reason, source)
    local original_ok, original_reason = syntax_ok(source:gsub("\r\n", "\n"), key)
    if not original_ok then
        fail_module_groups(key, "original source syntax check failed: "..tostring(original_reason))
        return nil
    end
    print("[fl_server_patch] "..key..".lua compile retry: isolating functional groups")
    local candidate = transform_rules(key, source, true)
    local valid, detail = syntax_ok(candidate, key)
    if not valid then
        fail_module_groups(key, "no valid group combination: "..tostring(detail))
        return nil
    end
    return candidate
end

-- RUN_GLOBAL_INIT is published before this Sim registration. The instance
-- parameters and TheNet are inspected later, when the engine loads main.
local function no_custom_commands()
    -- Use the same persistent namespace as stock Start. Only a completed
    -- negative lookup selects the smaller environment for this VM.
    local exists
    TheSim:CheckPersistentStringExists("../customcommands.lua", function(found) exists = found end)
    return exists == false
end

local function add(key)
    patches[#patches + 1] = {
        filename = "scripts/"..key..".lua",
        reload = true, -- Preserve these modules' existing same-VM reload behavior.
        transform = function(source)
            if key == "main" then
                local params = rawget(_G, "json_settings")
                local net = rawget(_G, "TheNet")
                local platform = rawget(_G, "PLATFORM")
                cold_requested = cold_candidate and (params == "" or params == "{}")
                    and not rawget(_G, "PRINT_TEXTURE_INFO") and net and net:IsDedicated()
                    and (platform == "LINUX" or platform == "LINUX_STEAM")
                    and rawget(_G, "CONFIGURATION") == "PRODUCTION"
                    and no_custom_commands()
                if not cold_requested then
                    local state = group_state.cold_start
                    if state then state.disabled = true end
                    policy.cold_start = false
                end
            end
            return transform_rules(key, source, false)
        end,
        on_failure = function(reason, filename, original_source)
            if type(original_source) == "string" then
                return retry_module(key, reason, original_source)
            end
            fail_module_groups(key, reason or "whole-module failure")
            return nil
        end,
    }
end

if skip_frontend or cache_stage_callback or cold_candidate then add("gamelogic") end
if policy.skip_mod_scripts or optimize_mod_loading or cache_stage_callback then add("mods") end
if cold_candidate then add("languages/language") end
if cold_candidate or optimize_mod_loading then add("main") end
add("strict")
if optimize_mod_loading then
    add("modutil")
    add("componentactions")
    add("modindex")
    add("entityscript")
end
if optimize_mod_loading or stagger_mob_wake then add("mainfunctions") end
if po_patch then patches[#patches + 1] = po_patch end
return install(bind, patches)
