"""Export localized edit recipes, not complete replacement game modules.

Snapshots define the anchors; runtime transforms edit the actual loaded source.
This generator only writes embedded source and never builds or runs game Lua.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import cold_start_optimizations
import mod_loading_optimizations
import mod_dispatch_optimizations
import script_search_optimizations
import network_mod_optimizations
import stagger_mob_wake_optimizations

ROOT = Path(__file__).resolve().parents[2]
from embed_lua import emit_lua
SOURCE_DIR: Path
OUTPUT = ROOT / "src" / "startup_lua_source.hpp"
DELIMITER = "FL_STARTUP"
RECIPES: list[dict[str, str | int]] | None = None
CURRENT_GROUP = ""


def read_text(path: Path) -> str:
    with path.open("r", encoding="utf-8", newline="") as source:
        return source.read()


def write_text(path: Path, text: str) -> None:
    with path.open("w", encoding="utf-8", newline="") as output:
        output.write(text)


def replace_once(text: str, old: str, new: str, label: str, group: str | None = None) -> str:
    return replace_many(text, old, new, label, 1, group)


def replace_many(text: str, old: str, new: str, label: str, expected: int,
                 group: str | None = None) -> str:
    count = text.count(old)
    if count != expected:
        raise SystemExit(f"{label}: expected {expected} anchors, found {count}")
    if RECIPES is not None:
        recipe_group = group or CURRENT_GROUP
        if not recipe_group:
            raise SystemExit(f"{label}: recipe has no functional group")
        RECIPES.append({
            "label": label,
            "old": old,
            "new": new,
            "count": expected,
            "group": recipe_group,
        })
    return text.replace(old, new, expected)


def collect(group: str, function, *args):
    global CURRENT_GROUP
    previous = CURRENT_GROUP
    CURRENT_GROUP = group
    try:
        return function(*args)
    finally:
        CURRENT_GROUP = previous


def patch_mods_stage(original: str) -> str:
    text = original.replace("\r\n", "\n")
    stage_entry = '''function ModWrangler:LoadMods(worldgen)
    local cache_policy = rawget(_G, "FL_SERVER_PATCH_STARTUP_LUA")
    local cache_stage = cache_policy and cache_policy.cache_stage
    if type(cache_stage) == "function" then cache_stage("native-paths-suspend") end
    local cache_scripts_phase = nil
    if type(cache_stage) == "function" and not worldgen then
        cache_scripts_phase = Settings.reset_action == nil and "frontend-scripts" or "world-scripts"
        cache_stage("before-"..cache_scripts_phase)
    end
'''
    text = replace_once(text, "function ModWrangler:LoadMods(worldgen)\n", stage_entry,
                        "mods cache stage begin")
    text = replace_once(text,
                        stage_entry+"\tif not MODS_ENABLED then\n\t\treturn\n\tend\n",
                        stage_entry+"\tif not MODS_ENABLED then\n"
                        "        if cache_scripts_phase then cache_stage(\"after-\"..cache_scripts_phase) end\n"
                        "\t\treturn\n\tend\n", "mods disabled stage completion")
    ending = (
        "        self.currentlyloadingmod = nil\n"
        "\tend\n"
        "end\n"
        "\n"
        "function ModWrangler:InitializeModMain"
    )
    activation = (
        "        self.currentlyloadingmod = nil\n"
        "\tend\n"
        "\n"
        "    if cache_scripts_phase then cache_stage(\"after-\"..cache_scripts_phase) end\n"
        "end\n"
        "\n"
        "function ModWrangler:InitializeModMain"
    )
    return replace_once(text, ending, activation, "mods stage completion")


def patch_mods_skip(original: str) -> str:
    text = original.replace("\r\n", "\n")
    anchor = "\tself.worldgen = worldgen or false\n"
    inserted = anchor + r'''
	local startup = FL_SERVER_PATCH_STARTUP_LUA
	local startup_skip_scripts = startup ~= nil
		and startup.skip_mod_scripts == true
		and not self.worldgen
		and Settings.reset_action == nil
	local startup_cold_start = startup ~= nil
		and startup.cold_start == true
		and not self.worldgen
		and Settings.reset_action == nil
	if startup_skip_scripts then
-- FL_DEBUG_BEGIN
		print("[fl_server_patch] startup-lua-v1 skipping initial dedicated mod registration and scripts")
-- FL_DEBUG_END
	end
'''
    text = replace_once(text, anchor, inserted, "mods skip predicate")
    text = replace_once(
        text,
        "\tkleiregistermods(self.mods)\n",
        "\tif not startup_skip_scripts then\n"
        "\t\tkleiregistermods(self.mods)\n"
        "\tend\n",
        "mods native registration",
    )
    initialize = (
        "function ModWrangler:InitializeModMain(modname, env, mainfile, safe)\n"
        "\tif not KnownModIndex:IsModCompatibleWithMode(modname) then return end\n"
    )
    replacement = initialize + r'''
	local startup = FL_SERVER_PATCH_STARTUP_LUA
	if startup ~= nil and startup.skip_mod_scripts == true
		and not self.worldgen
		and Settings.reset_action == nil then
		return true
	end
'''
    return replace_once(text, initialize, replacement, "mods script execution")


def patch_gamelogic_stage(original: str) -> str:
    text = original.replace("\r\n", "\n")
    text = replace_once(text,
                        "local function LoadAssets(asset_set, savedata)\n",
                        "local function LoadAssets(asset_set, savedata)\n"
                        "    local cache_policy = rawget(_G, \"FL_SERVER_PATCH_STARTUP_LUA\")\n"
                        "    local cache_stage = cache_policy and cache_policy.cache_stage\n"
                        "    if type(cache_stage) == \"function\" then cache_stage(\"native-paths-suspend\") end\n"
                        "    local cache_backend = asset_set == \"BACKEND\" and type(cache_stage) == \"function\"\n"
                        "    if cache_backend then cache_stage(\"before-backend-assets\") end\n",
                        "backend assets stage begin")
    text = replace_once(text, "    LoadAccessibleKlumpFiles()\n",
                        "    LoadAccessibleKlumpFiles()\n"
                        "    if cache_backend then cache_stage(\"native-paths-begin\") end\n",
                        "native query cache after klump mounts")
    text = replace_once(text,
                        "        ModManager:RegisterPrefabs()\n        return\n",
                        "        ModManager:RegisterPrefabs()\n"
                        "        if cache_backend then cache_stage(\"after-backend-assets\") end\n"
                        "        return\n", "upfront assets stage end")
    shutdown = (
        "\tSettings.last_world_extraevents = Settings.current_world_extraevents\n"
        "end\n"
    )
    shutdown_replacement = (
        "\tSettings.last_world_extraevents = Settings.current_world_extraevents\n"
        "    if cache_backend then cache_stage(\"after-backend-assets\") end\n"
        "end\n"
    )
    text = replace_once(text, shutdown, shutdown_replacement,
                        "backend stage completion")

    return text


def patch_gamelogic_ready(text: str) -> str:
    ready_anchor = (
        "\tif TheNet:GetIsServer() then\n"
        "\t    NotifyLoadingState( LoadingStates.DoneLoading )\n"
        "\t\tShardGameIndex:WriteTimeFile()\n"
        "\tend\n"
    )
    ready_replacement = ready_anchor + (
        "\tlocal policy = FL_SERVER_PATCH_STARTUP_LUA\n"
        '\tif policy and type(policy.cache_stage) == "function" then policy.cache_stage("world-ready") end\n'
    )
    text = replace_once(text, ready_anchor, ready_replacement,
                        "gamelogic world-ready callback")
    return text


def patch_gamelogic_cold(original: str) -> str:
    text = original.replace("\r\n", "\n")
    files_loaded = "local function OnFilesLoaded()\n"
    text = replace_once(text, files_loaded, files_loaded + """    if Settings.fl_refresh_server_tags then
        Settings.fl_refresh_server_tags = nil
        UpdateServerTagsString()
    end
""", "refresh localized server tags after minimal main")
    return text


def patch_gamelogic_frontend(original: str) -> str:
    text = original.replace("\r\n", "\n")
    anchor = "local start_game_time = nil\n"
    helper = anchor + r'''
local STARTUP_SKIPPED_FRONTEND = "FL_SERVER_PATCH_SKIPPED_FRONTEND"
local function StartupSkipDedicatedFrontend()
    local startup = FL_SERVER_PATCH_STARTUP_LUA
    if not startup or startup.skip_frontend ~= true then return false end
    if Settings.reset_action ~= nil then return false end
    -- Preserve the asset transition marker without pretending FRONTEND/BACKEND
    -- resources exist. SimReset rebuilds the VM and the marker suppresses only
    -- the next frontend unload; the complete backend path still executes.
    Settings.current_asset_set = STARTUP_SKIPPED_FRONTEND
    Settings.current_world_asset = nil
    Settings.current_world_specialevent = nil
    Settings.current_world_extraevents = nil
    Print(VERBOSITY.DEBUG,
        "[fl_server_patch] startup-lua-v1 skipped initial dedicated frontend assets")
    return true
end
'''
    text = replace_once(text, anchor, helper, "gamelogic helper insertion")
    unload = (
        "\t\telse\n"
        "\t\t\tprint(\"\\tUnload FE\")\n"
        "\t\t\tTheSim:UnloadPrefabs(FRONTEND_PREFABS)\n"
        "            TheSim:UnloadPrefabs(SPECIAL_EVENT_FRONTEND_PREFABS)\n"
        "            TheSim:UnloadPrefabs(FESTIVAL_EVENT_FRONTEND_PREFABS)\n"
        "\t\t\tprint(\"\\tUnload FE done\")\n"
        "\t\t\tKeepAlive()\n"
    )
    unload_replacement = (
        "\t\telse\n"
        "\t\t\tif Settings.last_asset_set == STARTUP_SKIPPED_FRONTEND then\n"
        "-- FL_DEBUG_BEGIN\n"
        "\t\t\t\tprint(\"\\tStartup skipped FE; no FE assets to unload\")\n"
        "-- FL_DEBUG_END\n"
        "\t\t\telse\n"
        "\t\t\t\tprint(\"\\tUnload FE\")\n"
        "\t\t\t\tTheSim:UnloadPrefabs(FRONTEND_PREFABS)\n"
        "                TheSim:UnloadPrefabs(SPECIAL_EVENT_FRONTEND_PREFABS)\n"
        "                TheSim:UnloadPrefabs(FESTIVAL_EVENT_FRONTEND_PREFABS)\n"
        "\t\t\t\tprint(\"\\tUnload FE done\")\n"
        "\t\t\t\tKeepAlive()\n"
        "\t\t\tend\n"
    )
    text = replace_once(text, unload, unload_replacement,
                        "gamelogic skipped-frontend unload")

    initial = (
        "\t\telse\n"
        "\t\t\tLoadAssets(\"FRONTEND\")\n"
        "\t\t\tif MainScreen then\n"
        "\t\t\t\tTheFrontEnd:ShowScreen(MainScreen(Profile))\n"
        "\t\t\t\tif PLATFORM == \"WIN32_RAIL\" and TheSim:IsDemoExpired() then\n"
        "\t\t\t\t\tShowDemoExpiredDialog()\n"
        "\t\t\t\tend\n"
        "\t\t\tend\n"
        "\t\tend\n"
    )
    initial_replacement = (
        "\t\telse\n"
        "\t\t\tif not StartupSkipDedicatedFrontend() then\n"
        "\t\t\t\tLoadAssets(\"FRONTEND\")\n"
        "\t\t\tend\n"
        "\t\t\tif MainScreen then\n"
        "\t\t\t\tTheFrontEnd:ShowScreen(MainScreen(Profile))\n"
        "\t\t\t\tif PLATFORM == \"WIN32_RAIL\" and TheSim:IsDemoExpired() then\n"
        "\t\t\t\t\tShowDemoExpiredDialog()\n"
        "\t\t\t\tend\n"
        "\t\t\tend\n"
        "\t\tend\n"
    )
    return replace_once(text, initial, initial_replacement,
                        "gamelogic initial frontend branch")


def emit(name: str, text: str) -> str:
    return emit_lua(name, text, DELIMITER)


def main() -> None:
    global SOURCE_DIR, OUTPUT
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scripts-dir", required=True, type=Path,
                        help="Locally obtained game scripts directory; never redistributed")
    parser.add_argument("--output", type=Path, default=OUTPUT,
                        help="Generated C++ header (default: src/startup_lua_source.hpp)")
    args = parser.parse_args()
    SOURCE_DIR = args.scripts_dir.resolve()
    OUTPUT = args.output.resolve()
    global RECIPES
    edits = [
        "-- Generated localized rules grouped by independently fallible feature.\n",
        "return {\n",
        "    rules = {\n",
    ]

    def literal(value: str) -> str:
        # Lua discards the first newline after a long-string opener. Add one
        # explicitly so any leading newline in the actual anchor survives.
        delimiter = "="
        while "]" + delimiter + "]" in value:
            delimiter += "="
        return "[" + delimiter + "[\n" + value + "]" + delimiter + "]"

    def add_recipe(label: str, old: str, new: str, count: int, group: str) -> None:
        if RECIPES is None:
            return
        RECIPES.append({
            "label": label,
            "old": old,
            "new": new,
            "count": count,
            "group": group,
        })

    def validate_group_blocks(name: str, recipes: list[dict]) -> None:
        closed: set[str] = set()
        previous = None
        for recipe in recipes:
            group = recipe["group"]
            if group != previous:
                if group in closed:
                    raise SystemExit(
                        f"{name}: functional group {group!r} is not contiguous"
                    )
                if previous is not None:
                    closed.add(previous)
                previous = group

    modules = (
        "mods", "gamelogic", "modindex", "modutil", "strict",
        "mainfunctions", "entityscript", "componentactions", "main",
    )
    for name in modules:
        RECIPES = []
        # Component-action recipes already carry their exact localized anchors;
        # do not require a second full game-script snapshot just to emit them.
        if name == "strict":
            # Strict is append-only, so it has no shared anchor to validate.
            RECIPES = [{
                "label": "declare postinit capability",
                "new": "\nglobal(\"FL_SERVER_PATCH_POSTINIT_CACHE\")\n",
                "group": "postinit_declaration",
                "append": True,
            }, {
                "label": "postinit strict ready",
                "new": "\nif FL_SERVER_PATCH_STARTUP_LUA then "
                       "FL_SERVER_PATCH_STARTUP_LUA.postinit_cache_installed(\"strict\") end\n",
                "group": "postinit_cache",
                "append": True,
            }]
        elif name == "modutil":
            for label, old, new, count in mod_loading_optimizations.modutil_query_edits():
                add_recipe(label, old, new, count, "postinit_query_writes")
        elif name == "componentactions":
            for edit in mod_dispatch_optimizations.EDITS[name]:
                add_recipe(edit["label"], edit["old"], edit["new"],
                           edit["count"], "component_actions")
        else:
            original = read_text(SOURCE_DIR / f"{name}.lua").replace("\r\n", "\n")
        if name == "mods":
            text = collect("startup_stage_mods", patch_mods_stage, original)
            text = collect("startup_skip_mods", patch_mods_skip, text)
            for index, fragment in enumerate(mod_loading_optimizations.MODS_LOG_FRAGMENTS, 1):
                text = collect(f"mods_log_{index}",
                               mod_loading_optimizations.patch_mods_log,
                               text, fragment, replace_once)
            text = collect("mod_lookup_index",
                           mod_loading_optimizations.patch_mods_lookup_index,
                           text, replace_once)
            text = collect("postinit_cache",
                           mod_loading_optimizations.patch_mods_context,
                           text, replace_once)
            text = collect("postinit_cache",
                           mod_loading_optimizations.patch_mods_postinit,
                           text, replace_once)
            collect("network_mod_filter", network_mod_optimizations.patch_mods,
                    text, replace_once)
        elif name == "gamelogic":
            text = collect("startup_stage_gamelogic", patch_gamelogic_stage, original)
            text = collect("startup_world_ready", patch_gamelogic_ready, text)
            text = collect("refresh_server_tags", patch_gamelogic_cold, text)
            collect("startup_skip_frontend", patch_gamelogic_frontend, text)
        elif name == "modindex":
            text = original
            for index, fragment in enumerate(mod_loading_optimizations.MODINDEX_LOG_FRAGMENTS, 1):
                text = collect(f"modindex_log_{index}",
                               mod_loading_optimizations.patch_modindex_log,
                               text, fragment, replace_once)
            collect("modindex_empty_loop",
                    mod_loading_optimizations.patch_modindex_empty_loop,
                    text, replace_once)
        elif name == "mainfunctions":
            text = collect("postinit_cache",
                           mod_loading_optimizations.patch_mainfunctions_postinit,
                           original, replace_once)
            collect("stagger_mob_wake", stagger_mob_wake_optimizations.patch,
                    text, replace_once)
        elif name == "entityscript":
            text = collect("postinit_cache",
                           mod_loading_optimizations.patch_entityscript_postinit,
                           original, replace_once)
            collect("event_snapshot", mod_dispatch_optimizations.patch,
                    name, text, replace_once)
        elif name == "main":
            text = original
            for group in script_search_optimizations.GROUPS:
                text = collect(group, script_search_optimizations.patch_group,
                               group, text, replace_once)
        validate_group_blocks(name, RECIPES)
        edits.append("        " + name + " = {\n")
        for recipe in RECIPES:
            if recipe.get("append"):
                edits.append(
                    "            {group = " + literal(recipe["group"])
                    + ", label = " + literal(recipe["label"])
                    + ", append = true"
                    + ", new = " + literal(recipe["new"]) + "},\n"
                )
            else:
                edits.append(
                    "            {group = " + literal(recipe["group"])
                    + ", label = " + literal(recipe["label"])
                    + ", old = " + literal(recipe["old"])
                    + ", new = " + literal(recipe["new"])
                    + ", count = " + str(recipe["count"]) + "},\n"
                )
        edits.append("        },\n")
    RECIPES = None
    cold = cold_start_optimizations.edits(
        read_text(SOURCE_DIR / "mods.lua").replace("\r\n", "\n"),
        (ROOT / "src" / "startup_minimal_main.lua").read_text(encoding="utf-8"),
        (ROOT / "src" / "startup_minimal_data.lua").read_text(encoding="utf-8"),
    )
    edits.append("    },\n")
    edits.append("    cold_start = function() return {\n")
    for name, rules in cold.items():
        edits.append(f'        ["{name}"] = {{\n')
        sample = SOURCE_DIR / f"{name}.lua"
        original = read_text(sample).replace("\r\n", "\n")
        for label, old, new in rules:
            original = collect("cold_start", replace_once, original, old, new, label)
            edits.append(
                "            {group = " + literal("cold_start")
                + ", label = " + literal(label)
                + ", old = " + literal(old)
                + ", new = " + literal(new)
                + ", count = 1},\n"
            )
        edits.append("        },\n")
    edits.append("    } end,\n}\n")
    bootstrap = read_text(ROOT / "src" / "startup_lua_bootstrap.lua").replace(
        "\r\n", "\n"
    )

    lines = [
        "// Generated by tools/lua/export_startup.py using local game scripts.",
        "#pragma once",
        '#include "diagnostics.hpp"',
        "namespace fl_server_patch::startup_source {",
        emit("bootstrap", bootstrap),
        emit("edits", "".join(edits)),
        "} // namespace fl_server_patch::startup_source",
        "",
    ]
    write_text(OUTPUT, "\n".join(lines))

    print(f"generated {OUTPUT}")


if __name__ == "__main__":
    main()
