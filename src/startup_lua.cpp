#include "diagnostics.hpp"
#include "startup_lua.hpp"
#include "cache_coordinator.hpp"
#include "native_path_cache.hpp"
#include "startup_lua_source.hpp"
#include "runtime_lua_source.hpp"
#include "lua_source_transform.hpp"
#include "lua_bytecode_cache.hpp"
#include "po_cache.hpp"

#include <cstdio>
#include <cstdint>
#include <cstring>

namespace fl_server_patch::startup_lua {
namespace {
using find_by_detail::Address;
using find_by_detail::State;
using find_by_detail::Symbol;
using find_by_detail::Targets;

constexpr int lua_globals = -10002;
constexpr int lua_type_function = 6;
bool enabled = false;
bool startup_enabled = false;
bool stagger_mob_wake = false;
bool skip_brain_snapshot = false;
bool empty_armor = false;
bool cache_fan_angles = false;
bool optimize_locomotor = false;
bool throttle_queries = false;
bool register_query_tags = false;
bool platform_lookup = false;
bool skip_frontend = false;
bool skip_mod_scripts = false;
bool optimize_mod_loading = false;
bool stage_hooks = false;

// Failure during registration or module compilation precedes LoadMods, where
// the game identifies the actual phase. Remember a missing producer until a
// later manager milestone proves its stage is past. Readers have no work to
// do for a VM without callbacks and keep future waits intact.
bool missing_mods_hook = false;
bool missing_backend_hook = false;

void note_missing_vm_hooks()
{
    if (!cache_coordinator::is_manager()) return;
    missing_mods_hook = true;
    missing_backend_hook = true;
}

void release_missed_stages(cache_coordinator::Stage reached)
{
    using cache_coordinator::Stage;
    const bool past_scripts = reached == Stage::backend_assets || reached == Stage::world_ready;
    if (missing_mods_hook && (reached == Stage::world_scripts || past_scripts)) {
        cache_coordinator::skip_stage(Stage::frontend_scripts, "manager passed missing frontend hook");
        if (past_scripts) {
            cache_coordinator::skip_stage(Stage::world_scripts, "manager passed missing world scripts hook");
            missing_mods_hook = false;
        }
    }
    if (missing_backend_hook && reached == Stage::world_ready) {
        cache_coordinator::skip_stage(Stage::backend_assets, "manager passed missing backend hook");
        missing_backend_hook = false;
    }
}

struct Api {
    int (*gettop)(State*);
    void (*settop)(State*, int);
    int (*checkstack)(State*, int);
    int (*type)(State*, int);
    int (*toboolean)(State*, int);
    const char* (*tolstring)(State*, int, std::size_t*);
    void (*pushnil)(State*);
    void (*pushstring)(State*, const char*);
    void (*pushcclosure)(State*, find_by_detail::CFunction, int);
    void (*getfield)(State*, int, const char*);
    void (*call)(State*, int, int);
    int (*pcall)(State*, int, int, int);
    int (*error)(State*);
} lua{};

bool executable_target(const dst::Image& image, Address target)
{
    return target >= image.base
        && dst::mapped(image, target-image.base, 4, PF_R | PF_X, PF_W)
        && find_by_detail::read<std::uint32_t>(target) == 0xfa1e0ff3U;
}

void push_switch(State* state, bool value)
{
    // Lua zero is truthy. Use an already verified string for true and nil for false.
    if (value) lua.pushstring(state, "1");
    else lua.pushnil(state);
}

int notify_cache_stage(State* state)
{
    if (lua.type(state,1)!=4) return 0;
    const char* event=lua.tolstring(state,1,nullptr);
    if (!event) return 0;
    if (!std::strcmp(event,"native-paths-suspend")) { native_path_cache::suspend(); return 0; }
    if (!std::strcmp(event,"native-paths-begin")) { native_path_cache::begin(); return 0; }
    using cache_coordinator::Stage;
    struct Event { const char* name; Stage stage; bool before; };
    constexpr Event events[]={
        {"before-frontend-scripts",Stage::frontend_scripts,true},
        {"after-frontend-scripts",Stage::frontend_scripts,false},
        {"before-world-scripts",Stage::world_scripts,true},
        {"after-world-scripts",Stage::world_scripts,false},
        {"before-backend-assets",Stage::backend_assets,true},
        {"after-backend-assets",Stage::backend_assets,false},
        {"world-ready",Stage::world_ready,false},
    };
    for (const auto& item:events) if (!std::strcmp(event,item.name)) {
        release_missed_stages(item.stage);
        if (item.before) {
            native_path_cache::suspend();
            cache_coordinator::before_lua_stage(item.stage, lua_bytecode_cache::ready_for_scripts());
        } else {
            if (item.stage==Stage::backend_assets) native_path_cache::seal();
            cache_coordinator::complete(item.stage);
        }
        return 0;
    }
    if (!std::strcmp(event,"mods-unavailable")) {
        native_path_cache::invalidate();
        if (cache_coordinator::is_manager()) missing_mods_hook = true;
    } else if (!std::strcmp(event,"gamelogic-unavailable")) {
        native_path_cache::invalidate();
        if (cache_coordinator::is_manager()) missing_backend_hook = true;
    }
    return 0;
}

void compile_chunk(State* state, const char* source, const char* name)
{
    lua.getfield(state, lua_globals, "loadstring");
    lua.pushstring(state, source);
    lua.pushstring(state, name);
    lua.call(state, 2, 2);
    // loadstring reports syntax errors as nil, message rather than throwing.
    if (lua.type(state, -2) != lua_type_function) lua.error(state);
    lua.settop(state, -2); // Keep the compiled chunk, discard the extra result.
}

template<bool QueryRegistered>
int install_bootstrap(State* state)
{
    compile_chunk(state, startup_source::bootstrap, "@fl_server_patch/startup_lua.lua");
    // One registry binding for startup, runtime and PO targets. Builders return
    // entries; only the startup collector calls install.
    compile_chunk(state, runtime_source::injector, "@fl_server_patch/lua_module_injector.lua");
    lua.pushcclosure(state, &lua_source_transform::bind, 0);
    compile_chunk(state, runtime_source::bootstrap, "@fl_server_patch/runtime_lua.lua");
    push_switch(state, QueryRegistered);
    push_switch(state, cache_fan_angles);
    push_switch(state, skip_brain_snapshot);
    push_switch(state, empty_armor);
    push_switch(state, optimize_locomotor);
    push_switch(state, throttle_queries);
    push_switch(state, register_query_tags);
    push_switch(state, platform_lookup);
    lua.call(state, 8, 1);
    compile_chunk(state, startup_source::edits, "@fl_server_patch/startup_edits.lua");
    lua.call(state, 0, 1);
    push_switch(state, skip_frontend);
    push_switch(state, skip_mod_scripts);
    push_switch(state, optimize_mod_loading);
    if (stage_hooks) lua.pushcclosure(state,&notify_cache_stage,0);
    else lua.pushnil(state);
    if (const auto po_builder = po_cache::patch_builder()) {
        lua.pushcclosure(state, po_builder, 0);
        lua.call(state, 0, 1);
    } else {
        lua.pushnil(state);
    }
    push_switch(state, stagger_mob_wake);
    lua.call(state, 10, 1);
    return 1;
}
} // namespace

bool configure(const dst::Image& image, const Targets& targets, const Config& config,
               bool find_entity_by_ready)
{
    if (cache_coordinator::enabled() && !cache_coordinator::is_manager()
        && !cache_coordinator::scan_available()) {
        cache_coordinator::skip_lua_stages("reader has no shared scan");
        std::fprintf(stderr,
            "[fl_server_patch] startup-lua-v1 skipped: reader has no shared scan; dependent hooks skipped\n");
        return false;
    }
    const bool requested_frontend = config.startup_skip_frontend;
    const bool requested_mods = config.startup_skip_mod_scripts;
    optimize_mod_loading = config.mod_loading_optimizations;
    stage_hooks=cache_coordinator::needs_stage_hooks() || native_path_cache::enabled();
    startup_enabled = requested_frontend || requested_mods || optimize_mod_loading
        || stage_hooks;
    const bool replace_find_entity = config.find_entity_by && find_entity_by_ready;
    stagger_mob_wake = config.stagger_mob_wake;
    skip_brain_snapshot = config.skip_brain_debug_snapshot;
    empty_armor = config.inventory_empty_armor_opt;
    cache_fan_angles = config.fan_angle_cache;
    optimize_locomotor = config.locomotor_update_opt;
    throttle_queries = config.lua_query_throttle;
    register_query_tags = config.lua_query_tags;
    platform_lookup = config.lua_platform_lookup;
    if (!startup_enabled && !replace_find_entity && !skip_brain_snapshot
        && !empty_armor && !cache_fan_angles && !optimize_locomotor && !throttle_queries
        && !register_query_tags && !platform_lookup
        && !stagger_mob_wake && po_cache::patch_builder() == nullptr) {
        FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] startup-lua-v1 disabled by feature switches\n");
        return false;
    }

    const struct {
        const char* name;
        Symbol symbol;
    } required[] = {
        {"lua_gettop", Symbol::lua_gettop},
        {"lua_settop", Symbol::lua_settop},
        {"lua_checkstack", Symbol::lua_checkstack},
        {"lua_type", Symbol::lua_type},
        {"lua_toboolean", Symbol::lua_toboolean},
        {"lua_tolstring", Symbol::ref_41fec0},
        {"lua_pushnil", Symbol::lua_pushnil},
        {"lua_pushstring", Symbol::lua_pushstring},
        {"lua_pushcclosure", Symbol::lua_pushcclosure},
        {"lua_getfield", Symbol::lua_getfield},
        {"lua_call", Symbol::lua_call},
        {"lua_pcall", Symbol::lua_pcall},
        {"lua_error", Symbol::lua_error},
    };
    for (const auto& api : required) {
        if (!executable_target(image, targets.get(api.symbol))) {
            cache_coordinator::skip_lua_stages("startup Lua API unavailable");
            std::fprintf(stderr,
                "[fl_server_patch] startup-lua-v1 skipped: Lua API %s shape mismatch\n",
                api.name);
            return false;
        }
    }

#define BIND(field, symbol) lua.field = reinterpret_cast<decltype(lua.field)>(targets.get(Symbol::symbol))
    BIND(gettop, lua_gettop);
    BIND(settop, lua_settop);
    BIND(checkstack, lua_checkstack);
    BIND(type, lua_type);
    BIND(toboolean, lua_toboolean);
    BIND(tolstring, ref_41fec0);
    BIND(pushnil, lua_pushnil);
    BIND(pushstring, lua_pushstring);
    BIND(pushcclosure, lua_pushcclosure);
    BIND(getfield, lua_getfield);
    BIND(call, lua_call);
    BIND(pcall, lua_pcall);
    BIND(error, lua_error);
#undef BIND

    skip_frontend = requested_frontend;
    // The screenshot implementation makes mod-script skipping depend on the
    // frontend-resource optimization. Enforce that dependency transactionally.
    skip_mod_scripts = requested_frontend && requested_mods;
    if (requested_mods && !requested_frontend) {
        std::fprintf(stderr,
            "[fl_server_patch] startup-lua-v1 mod-script skip ignored: "
            "startup_skip_frontend is false\n");
    }
    enabled = true;
    FL_PATCH_DEBUG_LOG(stderr,
        "[fl_server_patch] configured startup-lua-v1: skip_frontend=%s "
        "skip_mod_scripts=%s mod_loading_optimizations=%s; "
        "source transforms; no source fingerprint checks\n",
        skip_frontend ? "true" : "false",
        skip_mod_scripts ? "true" : "false",
        optimize_mod_loading ? "true" : "false");
    return true;
}

void register_loader(State* state, bool query_registered)
{
    if (!enabled) return;
    native_path_cache::reset();
    if (!lua_source_transform::available()) {
        cache_coordinator::skip_lua_stages("Lua source transform relay unavailable");
        return;
    }
    const int top = lua.gettop(state);
    if (!lua.checkstack(state, 20)) {
        note_missing_vm_hooks();
        std::fprintf(stderr,
            "[fl_server_patch] startup-lua-v1 skipped: Lua stack unavailable\n");
        return;
    }

    lua.pushcclosure(state, query_registered ? &install_bootstrap<true> : &install_bootstrap<false>, 0);
    const int status = lua.pcall(state, 0, 1, 0);
    const bool installed = status == 0 && lua.toboolean(state, -1) != 0;
    if (!installed) {
        note_missing_vm_hooks();
        const char* reason = status == 0 ? "installer returned false"
            : (lua.type(state, -1) == 4 ? lua.tolstring(state, -1, nullptr) : "non-string Lua error");
        std::fprintf(stderr, "[fl_server_patch] startup-runtime-lua initialization failed: %s\n", reason);
    }
    if (installed) fl_server_patch::log_install("[fl_server_patch] startup-runtime-lua registered source transforms\n");
    lua.settop(state, top);
}

} // namespace fl_server_patch::startup_lua
