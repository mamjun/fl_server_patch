#include "lua_source_transform.hpp"

#include <cstdio>
#include <map>
#include <string>
#include <string_view>

namespace fl_server_patch::lua_source_transform {
namespace {
constexpr int registry_index = -10000;
constexpr int callback_upvalue = -10003;
constexpr int failure_upvalue = -10004;
constexpr int type_string = 4;
constexpr int syntax_error = 3; // LUA_ERRSYNTAX in the target VM.

struct Api {
    int (*gettop)(State*);
    void (*settop)(State*, int);
    void (*remove)(State*, int);
    int (*type)(State*, int);
    int (*toboolean)(State*, int);
    const char* (*tolstring)(State*, int, std::size_t*);
    void (*pushvalue)(State*, int);
    void (*pushnil)(State*);
    void (*pushstring)(State*, const char*);
    void (*pushlstring)(State*, const char*, std::size_t);
    void (*pushcclosure)(State*, find_by_detail::CFunction, int);
    void (*rawgeti)(State*, int, int);
    find_by_detail::CFunction (*tocfunction)(State*, int);
    int (*ref)(State*, int);
    void (*call)(State*, int, int);
    int (*pcall)(State*, int, int, int);
} lua{};
LoadBuffer original_load = nullptr;

char separator(char c) { return c == '\\' ? '/' : c; }

// Compare without allocating a normalized string on every file load.
struct PathLess {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const {
        const auto count = a.size() < b.size() ? a.size() : b.size();
        for (std::size_t i = 0; i < count; ++i) {
            const char x = separator(a[i]), y = separator(b[i]);
            if (x != y) return x < y;
        }
        return a.size() < b.size();
    }
};

const char* module_path(const char* name)
{
    if (*name == '@') ++name;
    const std::string_view path(name);
    if (path.size() >= 8 && path.substr(0, 7) == "scripts"
        && separator(path[7]) == '/') name += 8;
    return name;
}

// The engine activates each VM through Sim registration. A new batch replaces
// the previous VM's native lookup; Lua owns the callback and its lifetime.
std::map<std::string, bool, PathLess> pending;
int dispatcher_ref = -1;

struct Context {
    const char* source;
    std::size_t size;
    const char* name;
    const char* failure = nullptr;
};
thread_local const Context* current = nullptr;

int dispatch(State* state)
{
    if (!current) return 0;
    const Context context = *current;
    if (context.failure) {
        lua.pushvalue(state, failure_upvalue);
        lua.pushstring(state, context.name);
        lua.pushstring(state, context.failure);
        if (!context.source) {
            lua.call(state, 2, 0);
            return 0;
        }
        lua.pushlstring(state, context.source, context.size);
        lua.call(state, 3, 1); // Recover independent groups after a syntax error.
    } else {
        lua.pushvalue(state, callback_upvalue);
        lua.pushstring(state, context.name);
        lua.pushlstring(state, context.source, context.size);
        lua.call(state, 2, 1);
    }
    // MULTRET grows the original caller's result area to two slots. Retain the
    // source in one while luaL_loadbuffer writes its chunk/error into the other.
    lua.pushnil(state);
    return 2;
}

void report(const char* name, const char* reason)
{
    std::fprintf(stderr, "[fl_server_patch] lua-source-transform skipped %s: %s\n",
                 name, reason ? reason : "Lua error");
}

void failed(State* state, const char* name, const char* reason)
{
    // Called after restoring the caller's stack, with the same single spare
    // result slot used by dispatch. All notification allocations are protected.
    const int top = lua.gettop(state);
    lua.rawgeti(state, registry_index, dispatcher_ref);
    const Context context{nullptr, 0, name, reason};
    const Context* previous = current;
    current = &context;
    const int result = lua.pcall(state, 0, 0, 0);
    current = previous;
    if (result != 0) report(name, "failure notification failed");
    lua.settop(state, top);
}
// On success the compiled chunk occupies the caller's result slot. On failure
// report the actual error before restoring the stack for recovery or fallback.
bool compile_transform(State* state, int top, const Context& context, int& status, bool& failed_transform)
{
    const Context* previous = current;
    current = &context;
    const int result = lua.pcall(state, 0, -1, 0);
    current = previous;
    failed_transform = result != 0;
    if (result == 0) {
        lua.settop(state, top + 1);
        if (lua.type(state, -1) == type_string) {
            std::size_t length = 0;
            const char* modified = lua.tolstring(state, -1, &length);
            status = original_load(state, modified, length, context.name);
            lua.remove(state, top + 1);
            if (status == 0) return true;
            failed_transform = true;
        }
    }
    if (failed_transform) report(context.name, lua.type(state, -1) == type_string
        ? lua.tolstring(state, -1, nullptr) : nullptr);
    lua.settop(state, top);
    return false;
}
} // namespace

void configure(const find_by_detail::Targets& targets, find_by_detail::Address rawgeti,
               find_by_detail::Address ref, find_by_detail::Address tocfunction, LoadBuffer loader)
{
    using find_by_detail::Symbol;
#define BIND(field, symbol) lua.field = reinterpret_cast<decltype(lua.field)>(targets.get(Symbol::symbol))
    BIND(gettop, lua_gettop); BIND(settop, lua_settop); BIND(remove, ref_41fa30);
    BIND(type, lua_type); BIND(tolstring, ref_41fec0);
    BIND(toboolean, lua_toboolean);
    BIND(pushvalue, lua_pushvalue); BIND(pushstring, lua_pushstring);
    BIND(pushnil, lua_pushnil);
    BIND(pushlstring, ref_420120); BIND(pushcclosure, lua_pushcclosure);
    BIND(call, lua_call); BIND(pcall, lua_pcall);
#undef BIND
    lua.rawgeti = reinterpret_cast<decltype(lua.rawgeti)>(rawgeti);
    lua.ref = reinterpret_cast<decltype(lua.ref)>(ref);
    lua.tocfunction = reinterpret_cast<decltype(lua.tocfunction)>(tocfunction);
    original_load = loader;
}

bool available() { return original_load != nullptr; }

int bind(State* state)
{
    const int count = lua.gettop(state);
    pending.clear();
    dispatcher_ref = -1;
    // All arguments have been assembled by the internal Lua batch installer.
    // Root an allocation-free entry before native loading starts. Allocations
    // while preparing transform arguments happen inside this entry's pcall.
    lua.pushvalue(state, 1);
    lua.pushvalue(state, 2);
    lua.pushcclosure(state, &dispatch, 2);
    dispatcher_ref = lua.ref(state, registry_index);
    for (int i = 3; i <= count; i += 2) {
        const char* name = lua.tolstring(state, i, nullptr);
        pending.emplace(module_path(name), lua.toboolean(state, i + 1) != 0);
    }
    return 0;
}

bool load(State* state, const char* source, std::size_t size, const char* name, int& status)
{
    if (pending.empty() || !name || !source || size == 0) return false;
    const auto target = pending.find(std::string_view(module_path(name)));
    if (target == pending.end()) return false;
    const int top = lua.gettop(state);
    // Coroutines share the registry. Do not compare lua_State pointers: a
    // coroutine can be the first caller to require a registered module.
    // Only use the preallocated dispatcher in a VM that registered this batch.
    lua.rawgeti(state, registry_index, dispatcher_ref);
    if (lua.tocfunction(state, -1) != &dispatch) {
        lua.settop(state, top);
        return false;
    }
    // One-shot entries are consumed before calling Lua. Startup entries retain
    // their previous behavior of patching every explicit same-VM module reload.
    if (!target->second) pending.erase(target);
    if (static_cast<unsigned char>(source[0]) == 0x1b) {
        report(name, "binary input has no source text");
        lua.settop(state, top);
        failed(state, name, "binary input has no source text");
        status = original_load(state, source, size, name);
        return true;
    }

    // luaL_loadbuffer's caller already reserves the single result slot. rawgeti
    // does not allocate; pcall supplies the C callback's working stack.
    Context context{source, size, name};
    bool failure = false;
    status = 0;
    if (compile_transform(state, top, context, status, failure)) return true;
    if (status == syntax_error) {
        // Only syntax failures retry. An unavailable transform, binary input or
        // allocation error cannot be diagnosed by repeatedly compiling groups.
        context.failure = "modified source did not compile";
        lua.rawgeti(state, registry_index, dispatcher_ref);
        bool retry_failed = false;
        if (compile_transform(state, top, context, status, retry_failed)) return true;
    }
    if (failure) failed(state, name, "source transform or compilation failed");
    status = original_load(state, source, size, name);
    return true;
}
} // namespace fl_server_patch::lua_source_transform
