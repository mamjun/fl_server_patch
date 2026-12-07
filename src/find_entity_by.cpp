#include "heap_probe_link.hpp"
#include "diagnostics.hpp"
#include "find_entity_by_detail.hpp"
#include "startup_lua.hpp"
#include "lua_bytecode_cache.hpp"
#include "rpc_sender_details.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <new>
#include <type_traits>

namespace fl_server_patch::find_by_detail {
namespace {
constexpr int globals_index = -10002;
constexpr int context_upvalue = -10003;
constexpr int type_nil = 0, type_table = 5, type_function = 6;
bool query_enabled=false;
constexpr std::uint32_t classified = 840567827;

struct Api {
    int (*gettop)(State*);
    void (*settop)(State*, int);
    int (*checkstack)(State*, int);
    void (*pushvalue)(State*, int);
    int (*type)(State*, int);
    double (*checknumber)(State*, int);
    void (*pushnil)(State*);
    void (*pushnumber)(State*, double);
    void (*pushstring)(State*, const char*);
    void (*pushlightuserdata)(State*, void*);
    void* (*newuserdata)(State*, std::size_t);
    void (*pushcclosure)(State*, CFunction, int);
    void* (*touserdata)(State*, int);
    int (*toboolean)(State*, int);
    void (*getfield)(State*, int, const char*);
    void (*setfield)(State*, int, const char*);
    void (*rawget)(State*, int);
    void (*call)(State*, int, int);
    int (*pcall)(State*, int, int, int);
    int (*error)(State*);
} lua{};

void (*tags_init)(Address) = nullptr;
void (*tags_destroy)(Address) = nullptr;
void (*read_tags)(State*, Address) = nullptr;
void (*tags_add)(Address, const void*) = nullptr;
std::uint8_t (*tags_has)(Address, const void*) = nullptr;
std::uint8_t (*tags_all)(Address, Address) = nullptr;
std::uint8_t (*tags_any)(Address, Address) = nullptr;
Address (*cell_lower)(Address, Address, const std::int32_t*) = nullptr;
CFunction method_thunk = nullptr;

struct alignas(8) Tags { unsigned char bytes[80]; };
static_assert(sizeof(Tags) == 80);
struct Candidate { Address entity; std::uint32_t guid; };
struct Context {
    Address sim;
    Tags tags[3];
    Candidate small[64];
    Candidate seen_small[128];
    Candidate* snapshot;
    std::size_t capacity;
    Candidate* seen;
    std::size_t seen_capacity;
    std::size_t seen_count;
};
static_assert(std::is_trivially_destructible<Context>::value);

// Full userdata is owned by the closure (and pinned on query's Lua stack).
// An escaped closure may outlive Context, but never outlives this tombstone.
struct QueryHandle {
    Context* context;
    bool entered;
};
static_assert(std::is_trivially_destructible<QueryHandle>::value);

Address address(Tags& tags) { return reinterpret_cast<Address>(&tags); }

int fail(State* state, const char* message)
{
    lua.pushstring(state, message);
    return lua.error(state);
}

// Allocations belong to Context outside the protected Lua call. No RAII
// object or native iterator lives across a Lua error/yield/callback boundary.
bool reserve_snapshot(Context& c, std::size_t count)
{
    if (count <= c.capacity) return true;
    if (count > std::numeric_limits<std::size_t>::max()/sizeof(Candidate)) return false;
    auto* replacement = new (std::nothrow) Candidate[count];
    if (replacement == nullptr) return false;
    if (c.snapshot != c.small) delete[] c.snapshot;
    c.snapshot = replacement;
    c.capacity = count;
    return true;
}

std::size_t identity_hash(Candidate key)
{
    std::uint64_t x = key.entity ^ (static_cast<std::uint64_t>(key.guid) << 32);
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return static_cast<std::size_t>(x);
}

// 0 = already offered to the callback, 1 = inserted, -1 = allocation failure.
int remember(Context& c, Candidate key)
{
    std::size_t at = identity_hash(key) & (c.seen_capacity-1);
    while (c.seen[at].entity != 0) {
        if (c.seen[at].entity == key.entity && c.seen[at].guid == key.guid) return 0;
        at = (at+1) & (c.seen_capacity-1);
    }
    if (c.seen_count >= c.seen_capacity/2) {
        if (c.seen_capacity > std::numeric_limits<std::size_t>::max()/2/sizeof(Candidate)) return -1;
        const auto capacity = c.seen_capacity*2;
        auto* replacement = new (std::nothrow) Candidate[capacity]{};
        if (replacement == nullptr) return -1;
        for (std::size_t i=0; i<c.seen_capacity; ++i) {
            if (c.seen[i].entity == 0) continue;
            auto slot = identity_hash(c.seen[i]) & (capacity-1);
            while (replacement[slot].entity != 0) slot = (slot+1) & (capacity-1);
            replacement[slot] = c.seen[i];
        }
        if (c.seen != c.seen_small) delete[] c.seen;
        c.seen = replacement;
        c.seen_capacity = capacity;
        at = identity_hash(key) & (capacity-1);
        while (c.seen[at].entity != 0) at = (at+1) & (capacity-1);
    }
    c.seen[at] = key;
    ++c.seen_count;
    return 1;
}

// Grid reverse map: root +40, node left/right +16/+24, entity key +32.
// Compare addresses without dereferencing a possibly deleted candidate. Native
// removal erases this entry before freeing the entity; GUID guards address reuse.
bool indexed(Address grid, Candidate candidate)
{
    Address node = read<Address>(grid, 40);
    while (node != 0) {
        const auto key = read<Address>(node, 32);
        if (key == candidate.entity) return read<std::uint32_t>(key, 8) == candidate.guid;
        node = read<Address>(node, candidate.entity < key ? 16 : 24);
    }
    return false;
}

bool cell_bound(float center, float delta, float width, std::int32_t& result)
{
    const float bound = std::floor((center+delta)/width);
    if (!std::isfinite(bound) || static_cast<double>(bound) < -2147483648.0
        || static_cast<double>(bound) >= 2147483648.0) return false;
    result = static_cast<std::int32_t>(bound);
    return true;
}

bool intersects(std::int32_t ix, std::int32_t iz, float width, const float* p, float radius, float radius2)
{
    if (width > radius+radius) return true;
    const float left = static_cast<float>(ix)*width;
    const float top = static_cast<float>(iz)*width;
    const float right = left+width, bottom = top+width;
    if ((p[0] < left || right <= p[0]) && (p[2] < top || bottom <= p[2])) {
        const float dx = p[0]-std::fmax(std::fmin(p[0], right), left);
        const float dz = p[2]-std::fmax(std::fmin(p[2], bottom), top);
        return !(radius2 < dx*dx + dz*dz);
    }
    return true;
}

int search(State* state)
{
    auto* handle = static_cast<QueryHandle*>(lua.touserdata(state, context_upvalue));
    if (handle == nullptr || handle->context == nullptr)
        return fail(state, "FindEntityBy: internal query has expired");
    if (handle->entered)
        return fail(state, "FindEntityBy: internal query cannot be entered again");
    handle->entered = true; // Set before any Lua call; never reset for this closure.
    auto& c = *handle->context;
    if (lua.type(state, 8) != type_function) return fail(state, "FindEntityBy: filter must be a function (argument 8)");
    const int context_count = lua.gettop(state) - 8;
    if (!lua.checkstack(state, 16)) return fail(state, "FindEntityBy: cannot grow Lua stack");
    const float p[] = {static_cast<float>(lua.checknumber(state, 1)),
                       static_cast<float>(lua.checknumber(state, 2)),
                       static_cast<float>(lua.checknumber(state, 3))};
    const float radius = static_cast<float>(lua.checknumber(state, 4));
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])
        || !std::isfinite(radius) || radius < 0) {
        return fail(state, "FindEntityBy: coordinates and radius must be finite; radius must be nonnegative");
    }
    for (int i=0; i<3; ++i) {
        lua.pushvalue(state, i+5);
        read_tags(state, address(c.tags[i])); // Native parser consumes the copy.
    }
    const struct { std::uint32_t hash, padding; Address unused; } key{classified, 0, 0};
    if (!tags_has(address(c.tags[0]), &key) && !tags_has(address(c.tags[2]), &key))
        tags_add(address(c.tags[1]), &key);

    // The original Sim method thunk has validated self and removed it. Its
    // object begins with Simulation*, which holds EntityManager* at +160.
    const Address simulation = read<Address>(c.sim);
    if (simulation == 0) return fail(state, "FindEntityBy: simulation is unavailable");
    const Address manager = read<Address>(simulation, 160);
    if (manager == 0) return fail(state, "FindEntityBy: entity manager is unavailable");
    const Address initial_grid = read<Address>(manager, 432);
    if (initial_grid == 0) return fail(state, "FindEntityBy: spatial index is unavailable");
    const float width = read<float>(initial_grid, 72);
    std::int32_t xmin, xmax, zmin, zmax;
    if (!(width > 0) || !std::isfinite(width)
        || !cell_bound(p[0], -radius, width, xmin) || !cell_bound(p[0], radius, width, xmax)
        || !cell_bound(p[2], -radius, width, zmin) || !cell_bound(p[2], radius, width, zmax))
        return fail(state, "FindEntityBy: query is outside the supported spatial index range");
    const float radius2 = radius*radius;
    lua.getfield(state, globals_index, "Ents");
    if (lua.type(state, -1) != type_table) return fail(state, "FindEntityBy: Ents is unavailable");
    const int ents_index = lua.gettop(state);
    for (std::int64_t x=xmin; x<=xmax; ++x) {
        for (std::int64_t z=zmin; z<=zmax; ++z) {
            const std::int32_t cell[] = {static_cast<std::int32_t>(x), static_cast<std::int32_t>(z)};
            if (!intersects(cell[0], cell[1], width, p, radius, radius2)) continue;
            const Address grid = read<Address>(manager, 432);
            if (grid != initial_grid || read<float>(grid, 72) != width)
                return fail(state, "FindEntityBy: spatial index changed during callback");
            const Address end = read<Address>(grid, 8);
            const Address record = cell_lower(read<Address>(grid), end, cell);
            if (record == end || read<std::int32_t>(record) != cell[0]
                || read<std::int32_t>(record, 4) != cell[1]) continue;
            const Address begin = read<Address>(record, 8), last = read<Address>(record, 16);
            if (last < begin || (last-begin)%sizeof(Address) != 0)
                return fail(state, "FindEntityBy: invalid spatial cell layout");
            const auto count = (last-begin)/sizeof(Address);
            if (!reserve_snapshot(c, count)) return fail(state, "FindEntityBy: cannot allocate cell snapshot");
            // Snapshot only THIS cell, before calling any Lua API or callback.
            // Keep identity values, not live native iterators, across callbacks.
            for (std::size_t i=0; i<count; ++i) {
                const Address entity = read<Address>(begin, i*sizeof(Address));
                c.snapshot[i] = Candidate{entity, read<std::uint32_t>(entity, 8)};
            }
            for (std::size_t i=0; i<count; ++i) {
                const Candidate candidate = c.snapshot[i];
                if (read<Address>(manager, 432) != initial_grid)
                    return fail(state, "FindEntityBy: spatial index changed during callback");
                if (!indexed(initial_grid, candidate)) continue;
                const Address entity = candidate.entity;
                if (read<std::uint8_t>(entity, 500) != 0) continue;
                const float dx = p[0]-read<float>(entity, 488);
                const float dy = p[1]-read<float>(entity, 492);
                const float dz = p[2]-read<float>(entity, 496);
                if (!((dx*dx + dy*dy) + dz*dz <= radius2)) continue;
                const Address tags = entity+288;
                if (read<std::uint32_t>(address(c.tags[2]), 64) != 0 && !tags_any(tags, address(c.tags[2]))) continue;
                if (!tags_all(tags, address(c.tags[0])) || tags_any(tags, address(c.tags[1]))) continue;
                lua.pushnumber(state, static_cast<double>(static_cast<std::int32_t>(candidate.guid)));
                lua.rawget(state, ents_index);
                if (lua.type(state, -1) != type_table) { lua.settop(state, ents_index); continue; }
                const int fresh = remember(c, candidate);
                if (fresh < 0) return fail(state, "FindEntityBy: cannot allocate callback identity set");
                if (fresh == 0) { lua.settop(state, ents_index); continue; }
                lua.pushvalue(state, 8);
                lua.pushvalue(state, ents_index+1);
                // Context stays rooted in this search frame, including nested queries.
                for (int j=0; j<context_count; ++j) lua.pushvalue(state, 9+j);
                lua.call(state, 1+context_count, 1); // Protected by query()'s outer pcall.
                const bool accepted = lua.toboolean(state, -1) != 0;
                lua.settop(state, ents_index+1); // Keep exactly the offered Lua entity.
                if (accepted) return 1; // No later candidate/cell work, no sorting.
                lua.settop(state, ents_index);
            }
        }
    }
    lua.pushnil(state);
    return 1;
}

// Native member-pointer encoding uses bit 0 for virtual dispatch. Require a
// suitably aligned real function address for the original Sim method thunk.
__attribute__((aligned(16))) int query(Address sim, State* state)
{
    // Preserve up to two optional filter context values, including explicit nils.
    // Eight-argument callers still invoke their filter with only the candidate.
    const int top = lua.gettop(state);
    const int argument_count = top < 8 ? 8 : (top > 10 ? 10 : top);
    // Missing required arguments are padded to eight before copying into search.
    // Reserve enough even when the caller supplied no arguments at all.
    if (!lua.checkstack(state, 24)) return fail(state, "FindEntityBy: cannot grow Lua stack");
    lua.settop(state, argument_count); // Ignore arguments beyond the two context slots.
    Context c{};
    c.sim = sim;
    c.snapshot = c.small;
    c.capacity = 64;
    c.seen = c.seen_small;
    c.seen_capacity = 128;
    for (auto& tags : c.tags) tags_init(address(tags)); // Allocation-free init.
    auto* handle = ::new (lua.newuserdata(state, sizeof(QueryHandle))) QueryHandle{nullptr, false};
    lua.pushvalue(state, -1); // Keep the userdata pinned below pcall's function.
    lua.pushcclosure(state, &search, 1);
    for (int i=1; i<=argument_count; ++i) lua.pushvalue(state, i);
    handle->context = &c; // Publish only when setup has finished successfully.
    const int status = lua.pcall(state, argument_count, 1, 0);
    handle->context = nullptr; // Invalidate before cleanup on BOTH success/error.
    for (auto& tags : c.tags) tags_destroy(address(tags));
    if (c.snapshot != c.small) delete[] c.snapshot;
    if (c.seen != c.seen_small) delete[] c.seen;
    if (status != 0) return lua.error(state); // Preserve the original Lua error object.
    return 1;
}

struct Method {
    const char* name;
    int (*function)(Address, State*);
    std::ptrdiff_t adjustment;
    CFunction direct;
};
static_assert(sizeof(Method) == 32);
static_assert(offsetof(Method, function) == 8 && offsetof(Method, adjustment) == 16
              && offsetof(Method, direct) == 24);
const Method method{"FindEntityBy", &query, 0, nullptr};

int add_method(State* state)
{
    lua.getfield(state, globals_index, "Sim");
    if (lua.type(state, -1) != type_table) return fail(state, "FindEntityBy: Sim method table is unavailable");
    lua.getfield(state, -1, method.name);
    if (lua.type(state, -1) != type_nil) {
        std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 skipped registration: Sim.FindEntityBy already exists\n");
        return 0;
    }
    lua.settop(state, -2);
    lua.pushlightuserdata(state, const_cast<Method*>(&method));
    lua.pushcclosure(state, method_thunk, 1);
    lua.setfield(state, -2, method.name);
    lua.getfield(state, -1, method.name);
    if (lua.type(state, -1) != type_function) return fail(state, "FindEntityBy: method registration failed");
    fl_server_patch::log_install("[fl_server_patch] registered TheSim:FindEntityBy\n");
    return 1;
}

bool register_query(State* state)
{
    if (!query_enabled) return false;
    const int top = lua.gettop(state);
    if (!lua.checkstack(state, 4)) {
        std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 skipped registration: Lua stack unavailable\n");
        return false;
    }
    lua.pushcclosure(state, &add_method, 0);
    const int status = lua.pcall(state, 0, 1, 0);
    const bool registered = status == 0 && lua.type(state, -1) == type_function;
    lua.settop(state, top);
    if (status != 0)
        std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 skipped registration: Lua error status=%d\n", status);
    return registered;
}
} // namespace

bool configure(const Targets& targets, bool enable_query)
{
    query_enabled=false;
    constexpr Symbol common[] = {
        Symbol::lua_gettop, Symbol::lua_settop, Symbol::lua_checkstack,
        Symbol::lua_pushstring, Symbol::lua_pushcclosure, Symbol::lua_setfield,
        Symbol::lua_pcall, Symbol::lua_error,
    };
    for (const auto symbol : common) {
        const auto address = targets.get(symbol);
        if (address == 0 || read<std::uint32_t>(address) != 0xfa1e0ff3U) return false;
    }
#define BIND(field, symbol) field = reinterpret_cast<decltype(field)>(targets.get(Symbol::symbol))
    BIND(lua.gettop, lua_gettop); BIND(lua.settop, lua_settop); BIND(lua.checkstack, lua_checkstack);
    BIND(lua.pushstring, lua_pushstring); BIND(lua.pushcclosure, lua_pushcclosure);
    BIND(lua.setfield, lua_setfield); BIND(lua.pcall, lua_pcall); BIND(lua.error, lua_error);
    if (!enable_query) return true;

    constexpr Symbol query_api[] = {
        Symbol::lua_gettop, Symbol::lua_settop, Symbol::lua_checkstack, Symbol::lua_pushvalue,
        Symbol::lua_type, Symbol::lua_checknumber, Symbol::lua_pushnil, Symbol::lua_pushnumber,
        Symbol::lua_pushstring, Symbol::lua_pushlightuserdata, Symbol::lua_pushcclosure,
        Symbol::ref_420e30, Symbol::lua_touserdata, Symbol::lua_toboolean, Symbol::lua_getfield,
        Symbol::lua_setfield, Symbol::lua_rawget, Symbol::lua_call, Symbol::lua_pcall,
        Symbol::lua_error, Symbol::tags_init, Symbol::tags_destroy, Symbol::read_tags,
        Symbol::tags_add, Symbol::tags_has, Symbol::tags_all, Symbol::tags_any,
        Symbol::cell_lower, Symbol::sim_thunk,
    };
    for (const auto symbol : query_api) {
        const auto address = targets.get(symbol);
        if (address == 0 || read<std::uint32_t>(address) != 0xfa1e0ff3U) return false;
    }
    BIND(lua.pushvalue, lua_pushvalue); BIND(lua.type, lua_type); BIND(lua.checknumber, lua_checknumber);
    BIND(lua.pushnil, lua_pushnil); BIND(lua.pushnumber, lua_pushnumber);
    BIND(lua.pushlightuserdata, lua_pushlightuserdata); BIND(lua.newuserdata, ref_420e30);
    BIND(lua.touserdata, lua_touserdata); BIND(lua.toboolean, lua_toboolean);
    BIND(lua.getfield, lua_getfield); BIND(lua.rawget, lua_rawget);
    BIND(lua.call, lua_call);
    BIND(tags_init, tags_init); BIND(tags_destroy, tags_destroy); BIND(read_tags, read_tags);
    BIND(tags_add, tags_add); BIND(tags_has, tags_has); BIND(tags_all, tags_all); BIND(tags_any, tags_any);
    BIND(cell_lower, cell_lower); BIND(method_thunk, sim_thunk);
#undef BIND
    query_enabled=true;
    return true;
}

void register_method(State* state, int index, const char* name)
{
    lua.setfield(state, index, name); // Complete the original TheSim assignment first.
    if (fl_heap_probe_entry_v1) {
        if (auto capture = fl_heap_probe_entry_v1(lua.pushstring)) {
            lua.pushcclosure(state, capture, 0);
            lua.setfield(state, globals_index, "FL_LuaHeapSnapshot");
        }
    }
    rpc_sender_details::register_reporter(state);
    lua_bytecode_cache::register_bootstrap(state);
    const bool query_registered = register_query(state);
    startup_lua::register_loader(state, query_registered);
}
} // namespace fl_server_patch::find_by_detail
