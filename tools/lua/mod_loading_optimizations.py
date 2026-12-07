"""Source-only transforms for the fixed game-script sample; no runtime I/O."""

COMMON = '''
-- fl_server_patch: Mod indexes follow the manager's loading lifecycle.
local fl_policy = rawget(_G, "FL_SERVER_PATCH_STARTUP_LUA") or {}
'''

POSTINIT_STATE = '''
-- Private execution snapshots. Invalidation never mutates an active list.
local fl_component_callbacks, fl_any_callbacks, fl_player_callbacks = {}, nil, nil
local fl_queries = {postinitfns = {}, postinitdata = {}}
local function fl_clear_postinit_cache()
    fl_component_callbacks, fl_any_callbacks, fl_player_callbacks = {}, nil, nil
    fl_queries.postinitfns, fl_queries.postinitdata = {}, {}
end
local function fl_query_changed(field, kind, id)
    local by_id = fl_queries[field][kind]
    if by_id then
        if id then
            by_id[id], by_id[false] = nil, nil
        else
            fl_queries[field][kind] = nil
        end
    end
end
fl_policy.postinit_query_changed = fl_query_changed

local function fl_cached_query(collect, field)
    return function(manager, kind, id)
        if not fl_policy.postinit_cache or not fl_policy.postinit_writes_tracked or kind == nil then
            return collect(manager, kind, id)
        end
        local by_id = fl_queries[field][kind]
        if not by_id then
            by_id = {}
            fl_queries[field][kind] = by_id
        end
        local key = id or false
        local snapshot = by_id[key]
        if snapshot == nil then
            snapshot = collect(manager, kind, id)
            if #snapshot == 0 then
                by_id[key] = false
                return snapshot
            end
            by_id[key] = snapshot
        elseif snapshot == false then
            return {}
        end
        -- Callers own the outer array. Preserve the identity of each underlying data table.
        local result = {}
        for i = 1, #snapshot do result[i] = snapshot[i] end
        return result
    end
end
'''

POSTINIT_METHODS = '''
fl_policy.run_component_postinit = function(manager, name, component, inst)
    local callbacks = fl_component_callbacks[name]
    if callbacks == nil then
        callbacks = {}
        -- Copy the active public query result; another wrapper may retain it.
        for _, fn in ipairs(manager:GetPostInitFns("ComponentPostInit", name)) do
            callbacks[#callbacks + 1] = fn
        end
        fl_component_callbacks[name] = callbacks
    end
    for i = 1, #callbacks do callbacks[i](component, inst) end
end
fl_policy.run_prefab_postinit_any = function(manager, inst)
    local callbacks = fl_any_callbacks
    if callbacks == nil then
        callbacks = {}
        for _, fn in pairs(manager:GetPostInitFns("PrefabPostInitAny")) do
            callbacks[#callbacks + 1] = fn
        end
        fl_any_callbacks = callbacks
    end
    for i = 1, #callbacks do callbacks[i](inst) end
    -- Ordinary Any callbacks finish before the single player-tag decision.
    if inst:HasTag("player") then
        local player_callbacks = fl_player_callbacks
        if player_callbacks == nil then
            player_callbacks = {}
            for _, fn in ipairs(manager:GetPostInitFns("PlayerPostInit")) do
                player_callbacks[#player_callbacks + 1] = fn
            end
            fl_player_callbacks = player_callbacks
        end
        -- Registration invalidates the cache, never this active snapshot.
        for i = 1, #player_callbacks do player_callbacks[i](inst) end
    end
end
'''

MAINFUNCTIONS_STATE = '''
local fl_any_policy = rawget(_G, "FL_SERVER_PATCH_STARTUP_LUA")
'''

MODS_LOG_FRAGMENTS = (
    '"modimport: "',
    '"  Registering prefab file:',
    '"    "..prefab.name',
    '"Loading "..mainfile',
    '". Skipping."',
)

MODINDEX_LOG_FRAGMENTS = (
    "GetModsToLoad inserting moddir",
    "GetModsToLoad inserting forcedmoddir",
    "GetModsToLoad inserting modname",
    "Overriding mod ",
)

def remove_log_line(text, fragment, replace_once):
    lines = [line for line in text.splitlines() if fragment in line
             and line.lstrip().startswith("print(")]
    if len(lines) != 1:
        raise SystemExit(f"log anchor {fragment!r}: expected 1, found {len(lines)}")
    line = lines[0]
    return replace_once(text, line + "\n", "", "remove log " + fragment)


def modutil_query_edits():
    # Invalidate at the actual write, before RecipePostInit can invoke user code.
    anchor = 'local function InsertPostInitFunctions(env, isworldgen, isfrontend)'
    yield ('postinit query policy', anchor,
           'local fl_query_policy = FL_SERVER_PATCH_STARTUP_LUA\n' + anchor, 1)
    for field, entries in (
        ('postinitfns', (
            ('LevelPreInit', 'levelid'), ('LevelPreInitAny', ''), ('TaskSetPreInit', 'tasksetname'),
            ('TaskSetPreInitAny', ''), ('TaskPreInit', 'taskname'), ('RoomPreInit', 'roomname'),
            ('GamePostInit', ''), ('SimPostInit', ''), ('ModShadersInit', ''),
            ('ModShadersSortAndEnable', ''), ('StategraphPostInit', 'stategraph'),
            ('ComponentPostInit', 'component'), ('PrefabPostInitAny', ''), ('PrefabPostInit', 'prefab'),
            ('RecipePostInitAny', ''), ('RecipePostInit', 'recipename'))),
        ('postinitdata', (('MinimapAtlases', ''), ('StategraphActionHandler', 'stategraph'),
                          ('StategraphState', 'stategraph'), ('StategraphEvent', 'stategraph'))),
    ):
        for kind, key in entries:
            value = {'MinimapAtlases': 'atlaspath', 'StategraphActionHandler': 'handler',
                     'StategraphState': 'state', 'StategraphEvent': 'event'}.get(kind, 'fn')
            subscript = f'[{key}]' if key else ''
            write = f'table.insert(env.{field}.{kind}{subscript}, {value})'
            args = f'"{field}", "{kind}"' + (f', {key}' if key else '')
            changed = f'if fl_query_policy.postinit_query_changed then fl_query_policy.postinit_query_changed({args}) end'
            yield (f'invalidate {kind} query', write, write + '\n\t\t' + changed, 1)
    anchor = 'return {\n\tInsertPostInitFunctions = InsertPostInitFunctions,'
    yield ('postinit registration tracking ready', anchor,
           'fl_query_policy.postinit_writes_tracked = true\n'
           + anchor, 1)


def patch_modindex_log(text, fragment, replace_once):
    text = text.replace("\r\n", "\n")
    return remove_log_line(text, fragment, replace_once)


def patch_modindex_empty_loop(text, replace_once):
    text = text.replace("\r\n", "\n")
    old = '\tfor i,v in pairs(self.savedata.known_mods[modname].modinfo) do\n\t\t-- print(i,v)\n\tend\n'
    return replace_once(text, old, "", "empty modinfo loop")


def patch_mods_context(text, replace_once):
    return replace_once(text, 'require "prefabs"\n',
                        'require "prefabs"\n' + COMMON + POSTINIT_STATE, "postinit helpers")


def patch_mods_log(text, fragment, replace_once):
    return remove_log_line(text, fragment, replace_once)


def patch_mods_lookup_index(text, replace_once):
    anchor = 'function ModWrangler:GetMod(modname)\n'
    text = replace_once(text, anchor, anchor + '''    if self.fl_mods_by_name ~= nil then
        local mod = self.fl_mods_by_name[modname]
        if mod ~= nil then return mod end
        return
    end
''', "persistent mod name lookup")
    anchor = '\ttable.sort(self.mods, modPrioritySort)\n'
    text = replace_once(text, anchor, anchor + '''    do
        local index = {}
        for _, mod in ipairs(self.mods) do
            -- Preserve GetMod's first match in the sorted array.
            if index[mod.modname] == nil then index[mod.modname] = mod end
        end
        self.fl_mods_by_name = index
    end
''', "build mod name index after sorting")
    anchor = 'function ModWrangler:LoadMods(worldgen)\n'
    text = replace_once(text, anchor,
                        anchor + '    self.fl_mods_by_name = nil\n',
                        "clear mod index on mod load")
    return text


def patch_mods_postinit(text, replace_once):
    anchor = 'function ModWrangler:GetPostInitFns(type, id)\n'
    text = replace_once(text, anchor, anchor + '''    local fl_direct = fl_policy.postinit_cache
        and (type == "ComponentPostInit" or type == "PrefabPostInitAny" or type == "PrefabPostInit" or type == "PlayerPostInit")
''', "direct cached callback selection")
    anchor = '\t\t\t\t\ttable.insert(retfns, runmodfn(modfn, mod, id and type..": "..id or type))\n'
    text = replace_once(text, anchor, '''                    if fl_direct then
                        retfns[#retfns + 1] = modfn
                    else
''' + anchor + '                    end\n', "direct component and prefab callbacks")
    anchor = '\tmodutil.InsertPostInitFunctions(env, isworldgen, isfrontend)\n'
    text = replace_once(text, anchor, anchor + '''
    if fl_policy.postinit_cache and not isworldgen then
        env.postinitfns.PlayerPostInit = {}
        env.AddPlayerPostInit = function(fn)
            table.insert(env.postinitfns.PlayerPostInit, fn)
            fl_player_callbacks = nil
            fl_query_changed("postinitfns", "PlayerPostInit")
        end
        local add_component = env.AddComponentPostInit
        env.AddComponentPostInit = function(name, fn)
            add_component(name, fn)
            fl_component_callbacks[name] = nil
        end
        local add_any = env.AddPrefabPostInitAny
        env.AddPrefabPostInitAny = function(fn)
            add_any(fn)
            fl_any_callbacks = nil
        end
    end
''', "postinit registration invalidation")
    text = replace_once(text, 'function ModWrangler:GetPostInitData(type, id)\n',
                        POSTINIT_METHODS + '\nfunction ModWrangler:GetPostInitData(type, id)\n',
                        "cached postinit dispatch")
    anchor = 'function ModWrangler:GetVoteCommands()\n'
    text = replace_once(text, anchor, '''ModWrangler.GetPostInitFns = fl_cached_query(ModWrangler.GetPostInitFns, "postinitfns")
ModWrangler.GetPostInitData = fl_cached_query(ModWrangler.GetPostInitData, "postinitdata")
''' + anchor, "cache public postinit queries")
    anchor = 'function ModWrangler:LoadMods(worldgen)\n'
    text = replace_once(text, anchor,
                        anchor + '    fl_clear_postinit_cache()\n',
                        "clear postinit cache on mod load")
    anchor = '\t\ttable.insert(self.enabledmods, mod.modname)\n'
    text = replace_once(text, anchor, anchor + '        fl_clear_postinit_cache()\n',
                        "clear postinit cache on enabled mod addition")
    anchor = 'ModManager = ModWrangler()\n'
    text = replace_once(text, anchor,
                        anchor + 'fl_policy.postinit_cache_installed("mods")\n',
                        "postinit cache manager installed")
    return text


def patch_mainfunctions_postinit(text, replace_once):
    text = text.replace("\r\n", "\n")
    text = replace_once(text, 'function SpawnPrefabFromSim(name)\n',
                        MAINFUNCTIONS_STATE + '\nfunction SpawnPrefabFromSim(name)\n',
                        "prefab postinit cache policy")
    original = '''            for k,prefabpostinitany in pairs(ModManager:GetPostInitFns("PrefabPostInitAny")) do
                prefabpostinitany(inst)
            end
'''
    text = replace_once(text, original, '''            if fl_any_policy.postinit_cache then
                fl_any_policy.run_prefab_postinit_any(ModManager, inst)
            else
''' + original + '            end\n', "cached any dispatch")
    anchor = 'function PrefabExists(name)\n'
    text = replace_once(text, anchor,
                        'fl_any_policy.postinit_cache_installed("mainfunctions")\n\n' + anchor,
                        "postinit cache prefab entry installed")
    return text


def patch_entityscript_postinit(text, replace_once):
    text = text.replace("\r\n", "\n")
    anchor = 'function EntityScript:AddComponent(name)\n'
    text = replace_once(text, anchor,
                        'local fl_component_policy = rawget(_G, "FL_SERVER_PATCH_STARTUP_LUA")\n'
                        + anchor, "component postinit cache policy")
    original = '''    local postinitfns = ModManager:GetPostInitFns("ComponentPostInit", name)

    for _, fn in ipairs(postinitfns) do
        fn(loadedcmp, self)
    end
'''
    text = replace_once(text, original, '''    if fl_component_policy.postinit_cache then
        fl_component_policy.run_component_postinit(ModManager, name, loadedcmp, self)
    else
''' + original + '    end\n', "cached component dispatch")
    anchor = '\treturn loadedcmp\nend\n'
    text = replace_once(text, anchor,
                        anchor + 'fl_component_policy.postinit_cache_installed("entityscript")\n',
                        "postinit cache component entry installed")
    return text
