#include "patch_locator.hpp"
#include "diagnostics.hpp"
#include "lua_bytecode_cache.hpp"

#include "animation_cache_detail.hpp"
#include "cache_coordinator.hpp"
#include "file_metadata_key.hpp"
#include "lua_bytecode_cache_profile.hpp"
#include "lua_bytecode_resource.hpp"
#include "lua_bytecode_protection_profile.hpp"
#include "lua_bytecode_native_gate_profile.hpp"
#include "lua_bytecode_cache_source.hpp"
#include "lua_source_transform.hpp"
#include "native_call_relay.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <type_traits>
#include <sys/mman.h>
#include <unistd.h>
#include <time.h>

namespace fl_server_patch::lua_bytecode_cache {
namespace {
using Address = std::uintptr_t;
using find_by_detail::CFunction;
using find_by_detail::State;
using find_by_detail::Symbol;
using find_by_detail::read;

constexpr int globals_index = -10002;
constexpr int registry_index = -10000;
constexpr int type_function = 6;
constexpr int type_lightuserdata = 2;
constexpr int multret = -1;
constexpr int dump_slots = 6;
constexpr std::uint32_t blob_kind = 3;
constexpr std::size_t max_call_sites = 32;
constexpr std::size_t relay_stride = 512;
constexpr char state_marker_key[] = "__fl_server_patch_lua_bytecode_state_v1";
static_assert(relay_stride * max_call_sites <= 32768);

struct Api {
    int (*gettop)(State*) = nullptr;
    void (*settop)(State*, int) = nullptr;
    void (*remove)(State*, int) = nullptr;
    int (*checkstack)(State*, int) = nullptr;
    int (*type)(State*, int) = nullptr;
    int (*toboolean)(State*, int) = nullptr;
    const char* (*tolstring)(State*, int, std::size_t*) = nullptr;
    void* (*touserdata)(State*, int) = nullptr;
    void* (*newuserdata)(State*, std::size_t) = nullptr;
    void (*pushstring)(State*, const char*) = nullptr;
    void (*pushlstring)(State*, const char*, std::size_t) = nullptr;
    void (*pushlightuserdata)(State*, void*) = nullptr;
    void (*pushnil)(State*) = nullptr;
    void (*pushvalue)(State*, int) = nullptr;
    void (*pushcclosure)(State*, CFunction, int) = nullptr;
    void (*getfield)(State*, int, const char*) = nullptr;
    void (*setfield)(State*, int, const char*) = nullptr;
    void (*rawget)(State*, int) = nullptr;
    void (*rawgeti)(State*, int, int) = nullptr;
    CFunction (*tocfunction)(State*, int) = nullptr;
    int (*ref)(State*, int) = nullptr;
    int (*pcall)(State*, int, int, int) = nullptr;
    void (*call)(State*, int, int) = nullptr;
    int (*error)(State*) = nullptr;
} lua{};

int (*loadbuffer)(State*, const char*, std::size_t, const char*) = nullptr;
int (*dump)(State*, int (*)(State*, const void*, std::size_t, void*), void*) = nullptr;

unsigned char* vm_identity = nullptr;
std::size_t vm_identity_size = 0;
std::atomic<State*> vm_state{nullptr};
std::atomic<bool> vm_ready{false};

#if FL_SERVER_PATCH_DIAGNOSTICS
std::atomic<std::uint64_t> hits{0}, misses{0}, stores{0}, bypasses{0};
std::atomic<std::uint64_t> bytes_read{0}, bytes_written{0}, fallbacks{0};
std::atomic<std::uint64_t> source_compiles{0}, bytecode_failures{0};
std::atomic<std::uint64_t> source_load_ns{0}, bytecode_load_ns{0};
std::atomic<std::uint64_t> bound_local{0}, bound_archive{0}, source_unbound{0};
#endif
resource::Layout resource_layout{};
Address native_buffer_reader = 0;
int state_marker = 0;
int prepare_reference = -1;

bool same(const char* value, const char* expected)
{
    return value != nullptr && std::strcmp(value, expected) == 0;
}

bool main_chunk(const char* name)
{
    return same(name, profile::main_name) || same(name, profile::main_name_legacy);
}

bool is_binary_chunk(const char* source, std::size_t size)
{
    return source != nullptr && size >= 4 && static_cast<unsigned char>(source[0]) == 0x1b
        && ((source[1] == 'L' && source[2] == 'u' && source[3] == 'a')
            || (source[1] == 'L' && source[2] == 'J'));
}

bool make_key(const char* source, std::size_t size, const char* name,
              unsigned char (&key)[32], void* native_resource)
{
    if (!native_resource || !name) return false;
    file_metadata_key::Key identity;
    const auto kind=resource_layout.begin(native_resource,source,size,identity);
    if (kind==resource::Kind::unsupported) {
        FL_PATCH_DEBUG_ONLY(source_unbound.fetch_add(1,std::memory_order_relaxed));
        return false;
    }
    FL_PATCH_DEBUG_ONLY((kind==resource::Kind::local ? bound_local:bound_archive).fetch_add(1,std::memory_order_relaxed));
    identity.field(name,std::strlen(name));
    identity.field(vm_identity,vm_identity_size);
    identity.finish(key);
    return true;
}

struct DumpBuffer {
    unsigned char* data = nullptr;
    std::size_t size = 0;
    std::size_t capacity = 0;
    bool failed = false;
};
static_assert(std::is_trivially_destructible<DumpBuffer>::value);

enum class PrepareStep { lookup, writeback };

struct PrepareContext {
    State* state;
    const char* source;
    std::size_t size;
    const char* name;
    unsigned char key[32]{};
    void* payload = nullptr;
    std::size_t payload_size = 0;
    void* dump_token = nullptr;
    PrepareStep step = PrepareStep::lookup;
    bool has_bytecode = false;
    bool entered = false;
    bool ready = false;
    void* native_resource = nullptr;
};
static_assert(std::is_trivially_destructible<PrepareContext>::value);

struct DumpContext {
    State* state;
    void* token;
    DumpBuffer output;
    int status;
    bool entered;
};
static_assert(std::is_trivially_destructible<DumpContext>::value);
thread_local PrepareContext* active_prepare_context = nullptr;
thread_local DumpContext* active_dump_context = nullptr;

// The gate is one-use and bound to the exact private input buffer, not a Lua
// name, public flag or just the current thread. No Lua API runs in the gate.
struct LoadPermit {
    State* state;
    const char* bytes;
    std::size_t size;
    bool consumed = false;
};
thread_local LoadPermit* active_load_permit = nullptr;

struct ProbeContext {
    State* state;
    DumpBuffer original{}, restored{};
    bool entered = false;
    bool validated = false;
    bool identity_set = false;
};
static_assert(std::is_trivially_destructible<ProbeContext>::value);
thread_local ProbeContext* active_probe_context = nullptr;

int allow_cached_undump(void* load_state)
{
    auto* permit = active_load_permit;
    if (permit == nullptr || permit->consumed || load_state == nullptr) return 0;
    const auto ls = reinterpret_cast<Address>(load_state);
    if (read<State*>(ls) != permit->state) return 0;
    const auto zio = read<Address>(ls, 8);
    // Layout is checked by the undump/lua_load/ZIO-init/reader profiles.
    // luaZ_lookahead leaves the entire input, including the ESC, unread.
    if (zio == 0 || read<State*>(zio, 32) != permit->state
        || read<Address>(zio, 16) != native_buffer_reader
        || read<const char*>(zio, 8) != permit->bytes
        || read<std::size_t>(zio) != permit->size) return 0;
    permit->consumed = true;
    return 1;
}

int load_cached_chunk(State* state, const char* bytes, std::size_t size, const char* name)
{
    LoadPermit permit{state, bytes, size};
    auto* previous = active_load_permit;
    active_load_permit = &permit;
    // The matched luaL_loadbuffer -> lua_load protects parsing and returns an
    // error status even for undump errors/OOM. Keep the caller's Lua environment:
    // do not add a C closure around the actual load. No RAII spans Lua longjmp.
    const int status = loadbuffer(state, bytes, size, name);
    active_load_permit = previous;
    return status;
}

#if FL_SERVER_PATCH_DIAGNOSTICS
std::uint64_t monotonic_ns()
{
    timespec stamp{};
    if (clock_gettime(CLOCK_MONOTONIC, &stamp) != 0) return 0;
    return static_cast<std::uint64_t>(stamp.tv_sec)*1000000000ULL+stamp.tv_nsec;
}

void record_duration(std::atomic<std::uint64_t>& total, std::uint64_t start)
{
    const auto end = monotonic_ns();
    if (start != 0 && end >= start) total.fetch_add(end-start, std::memory_order_relaxed);
}
#endif

int dump_writer(State*, const void* data, std::size_t size, void* user)
{
    auto& output = *static_cast<DumpBuffer*>(user);
    if (size == 0) return 0;
    if (size > std::numeric_limits<std::size_t>::max()-output.size) {
        output.failed = true;
        return 1;
    }
    const std::size_t needed = output.size+size;
    if (needed > output.capacity) {
        std::size_t capacity = output.capacity != 0 ? output.capacity : 4096;
        while (capacity < needed) {
            const std::size_t next = capacity <= std::numeric_limits<std::size_t>::max()/2
                ? capacity*2 : needed;
            if (next <= capacity) {
                output.failed = true;
                return 1;
            }
            capacity = next;
        }
        void* replacement = std::realloc(output.data, capacity);
        if (replacement == nullptr) {
            output.failed = true;
            return 1;
        }
        output.data = static_cast<unsigned char*>(replacement);
        output.capacity = capacity;
    }
    std::memcpy(output.data+output.size, data, size);
    output.size = needed;
    return 0;
}

int probe_bytecode(State* state)
{
    auto* context = active_probe_context;
    if (context == nullptr || context->state != state || context->entered) return 0;
    context->entered = true;
    const int top = lua.gettop(state);
    if (!lua.checkstack(state, 4)) return 0;
    // Compile our own fixed sample; never grant permission to a byte string
    // supplied by Lua. Nested prototypes, upvalues, constants and debug data
    // must survive a dump/load/dump roundtrip before enabling the cache.
    constexpr char sample[] =
        "local n, s = 1.25, 'fl_bytecode_probe'\n"
        "return function(x, ...)\n"
        "  local t = {x, n, s, ...}\n"
        "  return function(y) return t[1], y, n, s end\n"
        "end\n";
    if (loadbuffer(state, sample, sizeof(sample)-1, profile::probe_name) != 0
        || lua.type(state, -1) != type_function) {
        lua.settop(state, top);
        return 0;
    }
    if (dump(state, dump_writer, &context->original) != 0 || context->original.failed
        || !is_binary_chunk(reinterpret_cast<const char*>(context->original.data), context->original.size)) {
        lua.settop(state, top);
        return 0;
    }
    lua.settop(state, top);
    const int status = load_cached_chunk(state, reinterpret_cast<const char*>(context->original.data),
                                         context->original.size, profile::probe_name);
    if (status != 0 || lua.type(state, -1) != type_function) {
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: private bytecode probe rejected (%d)\n",
                     status);
        lua.settop(state, top);
        return 0;
    }
    if (dump(state, dump_writer, &context->restored) != 0 || context->restored.failed
        || context->original.size != context->restored.size
        || std::memcmp(context->original.data, context->restored.data, context->original.size) != 0) {
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: bytecode roundtrip mismatch\n");
        lua.settop(state, top);
        return 0;
    }
    lua.settop(state, top);
    // Root the result in Lua only after permission has been restored. If this
    // allocation fails, register_bootstrap frees both buffers after its pcall.
    lua.pushlstring(state, reinterpret_cast<const char*>(context->original.data), context->original.size);
    context->validated = true;
    return 1;
}

int protected_dump(State* state)
{
    void* argument = lua.touserdata(state, 1);
    auto* context = active_dump_context;
    if (context == nullptr || state != context->state || argument != context->token
        || lua.type(state, 2) != type_function) return 0;
    if (context->entered) return 0;
    context->entered = true;
    context->status = dump(state, dump_writer, &context->output);
    return 0;
}

bool state_has_marker(State* state)
{
    const int top = lua.gettop(state);
    lua.pushstring(state, state_marker_key);
    lua.rawget(state, registry_index);
    const bool present = lua.type(state, -1) == type_lightuserdata
        && lua.touserdata(state, -1) == &state_marker;
    lua.settop(state, top);
    return present;
}

int prepare_dump(State* state, PrepareContext& context)
{
    if (!lua.checkstack(state, dump_slots)) return 0;
    lua.pushcclosure(state, &protected_dump, 0);
    context.dump_token = lua.newuserdata(state, 1);
    // MULTRET reserves room in the caller for the source result and three dump arguments.
    for (int i=2; i<dump_slots; ++i) lua.pushnil(state);
    return dump_slots;
}

int prepare_cache(State* state)
{
    auto* context = active_prepare_context;
    // This persistent dispatcher captures no Context pointer. Only the live
    // synchronous pcall owns the TLS pointer; retained/debug calls outside it
    // do nothing, and recursive calls cannot enter the same preparation twice.
    if (context == nullptr || context->state != state || context->entered) return 0;
    context->entered = true;
    if (context->step == PrepareStep::writeback) return prepare_dump(state, *context);
    if (!state_has_marker(state)) {
        vm_ready.store(false, std::memory_order_release);
        return 0;
    }
    if (!make_key(context->source, context->size, context->name, context->key, context->native_resource)) return 0;
    context->has_bytecode = animation_cache::read_blob(
        context->key, sizeof(context->key), blob_kind, context->payload, context->payload_size)
        && is_binary_chunk(static_cast<const char*>(context->payload), context->payload_size);

    context->ready = true;
    return 0;
}

bool push_dispatcher(State* state)
{
    lua.rawgeti(state, registry_index, prepare_reference);
    if (lua.tocfunction(state, -1) == &prepare_cache) return true;
    lua.settop(state, -2);
    vm_ready.store(false, std::memory_order_release);
    return false;
}

int call_preparation(PrepareContext& context, PrepareStep step)
{
    auto* previous = active_prepare_context;
    context.step = step;
    context.entered = false;
    active_prepare_context = &context;
    const int results = step == PrepareStep::lookup ? 0 : multret;
    const int status = lua.pcall(context.state, 0, results, 0);
    active_prepare_context = previous;
    return status;
}

void remove_preparation(State* state, int top)
{
    // [original stack, dump closure, token, chunk/error] -> one result.
    lua.remove(state, top+1);
    lua.remove(state, top+1);
}

int cache_loadbuffer_impl(State* state, const char* source, std::size_t size, const char* name, void* native_resource)
{
    int transformed_status = 0;
    if (lua_source_transform::load(state, source, size, name, transformed_status))
        return transformed_status; // Target loads never read or write bytecode cache.
    if (!vm_ready.load(std::memory_order_acquire)
        || state != vm_state.load(std::memory_order_relaxed)
        || !native_resource || source == nullptr || size == 0
        || main_chunk(name) || same(name, profile::probe_name)
        || is_binary_chunk(source, size)) {
        FL_PATCH_DEBUG_ONLY(bypasses.fetch_add(1, std::memory_order_relaxed));
        return loadbuffer(state, source, size, name);
    }
    const int top = lua.gettop(state);
    // These APIs neither allocate nor invoke metamethods. Use only the one
    // result slot already required by luaL_loadbuffer until pcall protects us.
    if (!push_dispatcher(state)) {
        FL_PATCH_DEBUG_ONLY(bypasses.fetch_add(1, std::memory_order_relaxed));
        return loadbuffer(state, source, size, name);
    }

    PrepareContext prepared{state, source, size, name};
    prepared.native_resource=native_resource;
    const int prepare_status = call_preparation(prepared, PrepareStep::lookup);
    if (prepare_status != 0) {
        std::free(prepared.payload);
        FL_PATCH_DEBUG_ONLY(fallbacks.fetch_add(1, std::memory_order_relaxed));
        return prepare_status; // Protected error object stays on the caller's stack.
    }
    if (!prepared.ready) {
        std::free(prepared.payload);
        lua.settop(state, top);
        FL_PATCH_DEBUG_ONLY(bypasses.fetch_add(1, std::memory_order_relaxed));
        return loadbuffer(state, source, size, name);
    }
    if (prepared.has_bytecode) {
        // Keep compilation in the original C caller's environment. luaL_loadbuffer
        // already protects parsing and returns its status, so no new C frame is needed.
#if FL_SERVER_PATCH_DIAGNOSTICS
        const auto started = monotonic_ns();
#endif
        const int hit_status = load_cached_chunk(state, static_cast<const char*>(prepared.payload),
                                                prepared.payload_size, name);
#if FL_SERVER_PATCH_DIAGNOSTICS
        record_duration(bytecode_load_ns, started);
#endif
        std::free(prepared.payload);
        if (hit_status == 0) {
            FL_PATCH_DEBUG_ONLY(hits.fetch_add(1, std::memory_order_relaxed));
            FL_PATCH_DEBUG_ONLY(bytes_read.fetch_add(prepared.payload_size, std::memory_order_relaxed));
            return 0;
        }
        FL_PATCH_DEBUG_ONLY(bytecode_failures.fetch_add(1, std::memory_order_relaxed));
        lua.settop(state, top); // Discard the bytecode error before loading the original source.
    } else {
        std::free(prepared.payload);
    }
    prepared.payload = nullptr;
#if FL_SERVER_PATCH_DIAGNOSTICS
    if (prepared.payload_size != 0) fallbacks.fetch_add(1, std::memory_order_relaxed);
    else misses.fetch_add(1, std::memory_order_relaxed);
    source_compiles.fetch_add(1, std::memory_order_relaxed);
#endif
    if (animation_cache::manager_role() && push_dispatcher(state)) {
        const int setup_status = call_preparation(prepared, PrepareStep::writeback);
        if (setup_status == 0 && prepared.dump_token && lua.gettop(state) == top+dump_slots) {
            lua.settop(state, top+2);
        } else {
            prepared.dump_token = nullptr;
            lua.settop(state, top);
        }
    }
#if FL_SERVER_PATCH_DIAGNOSTICS
    const auto started = monotonic_ns();
#endif
    const int status = loadbuffer(state, source, size, name);
#if FL_SERVER_PATCH_DIAGNOSTICS
    record_duration(source_load_ns, started);
#endif
    if (prepared.dump_token == nullptr) return status;
    if (status != 0) {
        remove_preparation(state, top);
        return status;
    }

    const int dump_top = top+3; // Preserve the successfully compiled chunk below pcall.
    DumpContext dump_context{state, prepared.dump_token, {}, 1, false};
    lua.pushvalue(state, top+1);
    lua.pushvalue(state, top+2);
    lua.pushvalue(state, dump_top);
    DumpContext* previous_dump_context = active_dump_context;
    active_dump_context = &dump_context;
    const int dump_status = lua.pcall(state, 2, 0, 0);
    active_dump_context = previous_dump_context;
    dump_context.entered = false;
    lua.settop(state, dump_top);
    remove_preparation(state, top);
    if (dump_status != 0 || dump_context.status != 0 || dump_context.output.failed) {
        std::free(dump_context.output.data);
        return status;
    }
    if (dump_context.output.size != 0 && animation_cache::write_blob(
            prepared.key, sizeof(prepared.key), blob_kind, dump_context.output.data, dump_context.output.size)) {
        FL_PATCH_DEBUG_ONLY(stores.fetch_add(1, std::memory_order_relaxed));
        FL_PATCH_DEBUG_ONLY(bytes_written.fetch_add(dump_context.output.size, std::memory_order_relaxed));
    }
    std::free(dump_context.output.data);
    return status;
}

int cache_loadbuffer(State* state,const char* source,std::size_t size,const char* name)
{
    return cache_loadbuffer_impl(state,source,size,name,nullptr);
}
int cache_file_loadbuffer(State* state,const char* source,std::size_t size,const char* name,void* native_resource)
{
    return cache_loadbuffer_impl(state,source,size,name,native_resource);
}

Address find_unique(const dst::Image& image, const profile::Pattern& pattern, const char* feature)
{
    const auto result = dst::locator::scan(image, dst::locator::prepare(pattern.bytes, pattern.size));
    if (result.status != dst::locator::Status::matched)
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: %s %s signature (%zu candidates)\n",
                     dst::locator::status_name(result.status), feature, result.addresses.size());
    return result.unique();
}

using NativeGateTargets = std::array<Address,native_gate_profile::function_count>;

bool locate_native_gate(const dst::Image& image, Address loader, Address pushlstring,
                        NativeGateTargets& resolved)
{
    namespace gate = native_gate_profile;
    const auto& loader_shape = dst::locator::prepare(profile::patterns[0].bytes, profile::patterns[0].size);
    if (!dst::locator::matches(image, loader, loader_shape)) return false;
    Address reader = 0, lua_load = 0;
    if (!dst::locator::reference(image, loader, loader_shape, {0x1f, 0x23}, reader)
        || !dst::locator::reference(image, loader, loader_shape, {0x2c, 0x30}, lua_load)) return false;
    std::vector<dst::locator::Node> nodes;
    nodes.reserve(gate::function_count);
    for (std::size_t i = 0; i < gate::function_count; ++i) {
        const auto& function = gate::functions[i];
        dst::locator::Node node{&dst::locator::prepare(function.shape.bytes, function.shape.size), {}};
        if (i == gate::buffer_reader_index) node.seed = reader;
        if (i == gate::lua_load_index) node.seed = lua_load;
        if (i == gate::pushlstring_index) node.seed = pushlstring;
        for (std::size_t j = 0; j < function.count; ++j) {
            const auto& ref = function.refs[j];
            node.refs.push_back({ref.displacement, ref.next, 4, ref.target,
                static_cast<ElfW(Word)>(ref.code ? PF_R | PF_X : PF_R),
                static_cast<ElfW(Word)>(ref.code ? PF_W : 0), 1});
        }
        nodes.push_back(std::move(node));
    }
    std::vector<Address> bound;
    dst::locator::Failure failure;
    if (!dst::locator::resolve(image, nodes, bound, failure)) {
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: gate %s %s at +0x%zx\n",
                     gate::functions[failure.node].shape.name, dst::locator::status_name(failure.status), failure.displacement);
        return false;
    }
    for (std::size_t i = 0; i < resolved.size(); ++i) resolved[i] = bound[i];
    const auto undump = resolved[gate::undump_index];
    const auto reason = static_cast<Address>(static_cast<std::int64_t>(undump+gate::reason_next)
                                              +read<std::int32_t>(undump, gate::reason_displacement));
    if (reader != resolved[gate::buffer_reader_index] || lua_load != resolved[gate::lua_load_index]
        || pushlstring != resolved[gate::pushlstring_index]
        || reason < image.base || !dst::mapped(image, reason-image.base, sizeof(gate::reason), PF_R, PF_W)
        || std::memcmp(reinterpret_cast<const void*>(reason), gate::reason, sizeof(gate::reason)) != 0) {
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: native loader/gate identity changed\n");
        return false;
    }
    return true;
}

bool locate_callers(const dst::Image& image, Address target,
                    std::array<Address,max_call_sites>& sites, std::size_t& count)
{
    count = 0;
    for (const auto& caller : profile::callers) {
        if (caller.call_position+5 > caller.shape_size) {
            std::fprintf(stderr,
                "[fl_server_patch] lua-bytecode-cache-v1 skipped: invalid %s metadata\n",
                caller.name);
            return false;
        }
        const profile::Pattern shape_pattern{
            caller.name, caller.shape, caller.shape_size};
        const Address entry = find_unique(image, shape_pattern, caller.name);
        if (entry == 0) return false;
        const Address site = entry+caller.call_position;
        if (read<unsigned char>(site) != 0xe8) {
            std::fprintf(stderr,
                "[fl_server_patch] lua-bytecode-cache-v1 skipped: %s call shape mismatch\n",
                caller.name);
            return false;
        }
        const auto displacement = read<std::int32_t>(site, 1);
        const Address callee = static_cast<Address>(
            static_cast<std::int64_t>(site+5)+displacement);
        if (callee != target) {
            std::fprintf(stderr,
                "[fl_server_patch] lua-bytecode-cache-v1 skipped: %s no longer calls luaL_loadbuffer\n",
                caller.name);
            return false;
        }
        sites[count++] = site;
    }
    return true;
}

bool displacement(Address site, Address target, std::int32_t& delta)
{
    const auto value = static_cast<std::int64_t>(target)-static_cast<std::int64_t>(site+5);
    if (value < std::numeric_limits<std::int32_t>::min()
        || value > std::numeric_limits<std::int32_t>::max()) return false;
    delta = static_cast<std::int32_t>(value);
    return true;
}

unsigned char* allocate_relay(Address site, std::size_t size)
{
    constexpr Address step = 16*1024*1024;
    const long page_query = sysconf(_SC_PAGESIZE);
    if (page_query <= 0 || size == 0) return nullptr;
    const auto page_size = static_cast<std::size_t>(page_query);
    if (size > std::numeric_limits<std::size_t>::max()-(page_size-1)) return nullptr;
    const auto reservation = (size+page_size-1)/page_size*page_size;
    const auto aligned = site-site%page_size;
    for (Address i=1; i<=64; ++i) {
        for (unsigned int direction=0; direction<2; ++direction) {
            const auto distance = i*step;
            if ((!direction && aligned > std::numeric_limits<Address>::max()-distance)
                || (direction && aligned < distance+reservation)) continue;
            auto hint = direction ? aligned-distance : aligned+distance;
            hint -= hint%page_size;
            void* memory = mmap(reinterpret_cast<void*>(hint), reservation,
                                PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (memory == MAP_FAILED) continue;
            std::int32_t unused;
            if (displacement(site, reinterpret_cast<Address>(memory), unused))
                return static_cast<unsigned char*>(memory);
            munmap(memory, reservation);
        }
    }
    return nullptr;
}

std::size_t tail_jump_relay(unsigned char* output, Address target, profile::ResourceRegister resource_register)
{
    unsigned char* cursor = output;
    const unsigned char endbr[] = {0xf3,0x0f,0x1e,0xfa};
    std::memcpy(cursor, endbr, sizeof(endbr)); cursor += sizeof(endbr);
    // SysV's fifth argument is R8. The caller keeps the live resource in a
    // callee-saved register, so no TLS scope or extra return frame is needed.
    if (resource_register!=profile::ResourceRegister::none) {
        const unsigned char argument[]={
            static_cast<unsigned char>(resource_register==profile::ResourceRegister::rbp ? 0x49:0x4d),
            0x89,0xe8}; // mov r8,rbp / mov r8,r13
        std::memcpy(cursor,argument,sizeof(argument)); cursor+=sizeof(argument);
    }
    const unsigned char jump[] = {0x49,0xbb};
    std::memcpy(cursor, jump, sizeof(jump)); cursor += sizeof(jump);
    std::memcpy(cursor, &target, sizeof(target)); cursor += sizeof(target);
    const unsigned char dispatch[] = {0x41,0xff,0xe3}; // jmp r11
    std::memcpy(cursor, dispatch, sizeof(dispatch)); cursor += sizeof(dispatch);
    return static_cast<std::size_t>(cursor-output);
}

std::size_t native_gate_relay(unsigned char* output, Address original_error)
{
    const auto size = native_patch::preserving_relay(output, reinterpret_cast<Address>(&allow_cached_undump));
    if (size == 0 || size+9 > relay_stride || output[size-1] != 0xc3) return 0;
    auto* tail = output+size-1;
    // Registers used by the original rejection call are restored. On refusal,
    // tail-jump DIRECTLY to the internal error function (no ENDBR64 there).
    // On permission, return to the untouched LoadHeader/LoadFunction path.
    const unsigned char branch[] = {0x85,0xc0,0x75,0x05,0xe9,0,0,0,0,0xc3};
    std::memcpy(tail, branch, sizeof(branch));
    std::int32_t delta;
    if (!displacement(reinterpret_cast<Address>(tail+4), original_error, delta)) return 0;
    std::memcpy(tail+5, &delta, sizeof(delta));
    return size+9;
}

#if FL_SERVER_PATCH_DIAGNOSTICS
void report_stats()
{
    if (!vm_ready.load(std::memory_order_relaxed)) return;
    FL_PATCH_DEBUG_LOG(stderr,
        "[fl_server_patch] lua-bytecode-cache-v1 hits=%llu misses=%llu stores=%llu "
        "bypasses=%llu fallbacks=%llu read_bytes=%llu written_bytes=%llu "
        "source_compiles=%llu bytecode_failures=%llu source_load_ns=%llu bytecode_load_ns=%llu "
        "bound_local=%llu bound_archive=%llu source_unbound=%llu\n",
        static_cast<unsigned long long>(hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(misses.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(stores.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(bypasses.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(fallbacks.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(bytes_read.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(bytes_written.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(source_compiles.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(bytecode_failures.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(source_load_ns.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(bytecode_load_ns.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(bound_local.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(bound_archive.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(source_unbound.load(std::memory_order_relaxed)));
}
#endif

__attribute__((destructor)) void shutdown_stats()
{
    FL_PATCH_DEBUG_ONLY(report_stats());
    // The LD_PRELOAD object is NODELETE and late Lua-API teardown may still
    // reach the relay. Disable cache access, but leave identity storage to the
    // OS rather than risking a use-after-free during unordered exit teardown.
    vm_ready.store(false, std::memory_order_release);
    vm_state.store(nullptr, std::memory_order_relaxed);
    prepare_reference = -1;
}

int set_vm_identity(State* state)
{
    if (active_probe_context == nullptr || active_probe_context->state != state
        || !active_probe_context->validated || active_probe_context->identity_set
        || lua.type(state, 1) != 4
        || !lua.checkstack(state, 4)) return 0;
    std::size_t size = 0;
    const char* value = lua.tolstring(state, 1, &size);
    if (value == nullptr || size == 0) return 0;

    // The marker prevents lua_State address reuse from inheriting an old VM
    // identity. Its lightuserdata value must equal this process-local sentinel;
    // unlike a function-valued registry key it cannot be replaced by a mod
    // with an arbitrary callable that this module would later trust.
    lua.pushlightuserdata(state, &state_marker);
    lua.setfield(state, registry_index, state_marker_key);

    auto* copy = static_cast<unsigned char*>(std::malloc(size));
    if (copy == nullptr) return 0;
    std::memcpy(copy, value, size);
    std::free(vm_identity);
    vm_identity = copy;
    vm_identity_size = size;

#if FL_SERVER_PATCH_DIAGNOSTICS
    unsigned char sha[32];
    file_metadata_key::Key log_identity;
    log_identity.field(value,size);
    log_identity.finish(sha);
    FL_PATCH_DEBUG_LOG(stderr,
        "[fl_server_patch] lua-bytecode-cache-v1 VM identity=%02x%02x%02x%02x%02x%02x%02x%02x "
        "manager=%s\n", sha[0],sha[1],sha[2],sha[3],sha[4],sha[5],sha[6],sha[7],
        animation_cache::manager_role() ? "true" : "false");
#endif
    lua.pushlightuserdata(state, &state_marker);
    active_probe_context->identity_set = true;
    return 1;
}

int install_bootstrap(State* state)
{
    if (!lua.checkstack(state, 8)) {
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: Lua stack unavailable\n");
        return 0;
    }
    lua.getfield(state, globals_index, "loadstring");
    lua.pushstring(state, bootstrap_source);
    lua.pushstring(state, "@fl_server_patch/lua_bytecode_cache.lua");
    lua.call(state, 2, 2);
    if (lua.type(state, -2) != type_function) return lua.error(state);
    lua.settop(state, -2);
    lua.pushcclosure(state, &set_vm_identity, 0);
    lua.pushcclosure(state, &probe_bytecode, 0);
    auto* previous_permit = active_load_permit;
    lua.call(state, 2, 1);
    active_load_permit = previous_permit;
    const bool installed = lua.toboolean(state, -1) != 0
        && active_probe_context != nullptr && active_probe_context->state == state
        && active_probe_context->validated && active_probe_context->identity_set;
    if (!installed) {
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: VM identity unavailable\n");
        return 0;
    }
    // install_bootstrap is already inside the registration pcall. Allocate and
    // root this dispatcher here; the hot loader retrieves it without allocating.
    lua.pushcclosure(state, &prepare_cache, 0);
    prepare_reference = lua.ref(state, registry_index);
    if (prepare_reference < 0) return 0;
    vm_state.store(state, std::memory_order_relaxed);
    vm_ready.store(true, std::memory_order_release);
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] lua-bytecode-cache-v1 prepared native loadbuffer relay\n");
    return 1;
}

}

bool install(const dst::Image& image, const find_by_detail::Targets& targets, bool enable_cache)
{
    const Address loadbuffer_address =
        find_unique(image, profile::patterns[0], "luaL_loadbuffer");
    if (loadbuffer_address == 0) return false;
    Address dump_address = 0;
    NativeGateTargets gate_targets{};
    std::array<Address,3> protection_api{};
    for (std::size_t i=0; i<protection_api.size(); ++i) {
        const auto& pattern = protection_profile::patterns[i];
        protection_api[i] = find_unique(image, pattern, pattern.name);
        if (protection_api[i] == 0) return false;
    }
    const auto call_target = [](Address site) {
        return static_cast<Address>(static_cast<std::int64_t>(site+5)
                                    +read<std::int32_t>(site, 1));
    };
    if (call_target(protection_api[0]+0x0b) != call_target(protection_api[1]+0x04)
        || call_target(protection_api[2]+0x42) != protection_api[0]
        || call_target(protection_api[2]+0xa8) != protection_api[0]) {
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: protection API graph changed\n");
        return false;
    }

    std::array<Address,max_call_sites> sites{};
    std::array<Address,max_call_sites> expected_targets{};
    std::size_t site_count = 0;
    if (!locate_callers(image, loadbuffer_address, sites, site_count)) return false;
    if (enable_cache) {
        dump_address = find_unique(image, profile::patterns[1], "lua_dump");
        if (!dump_address
            || !locate_native_gate(image, loadbuffer_address, targets.get(Symbol::ref_420120), gate_targets)
            || site_count < 2 || !resource_layout.locate(image,
                sites[0]-profile::callers[0].call_position, sites[1]-profile::callers[1].call_position)) {
            std::fprintf(stderr, "[fl_server_patch] bytecode cache unavailable; retaining source-transform relay\n");
            enable_cache = false;
            dump_address = 0;
            cache_coordinator::disable_bytecode_stages();
        }
    }
    if (site_count >= max_call_sites) return false;
    for (std::size_t i=0; i<site_count; ++i) expected_targets[i] = loadbuffer_address;
    const std::size_t gate_site_index = site_count;
    if (enable_cache) {
        ++site_count;
        sites[gate_site_index] = gate_targets[native_gate_profile::undump_index]+native_gate_profile::reject_call;
        expected_targets[gate_site_index] = gate_targets[native_gate_profile::reject_error_index];
    }

    const long page_query = sysconf(_SC_PAGESIZE);
    if (page_query <= 0) {
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: invalid page size\n");
        return false;
    }
    const auto page_size = static_cast<std::size_t>(page_query);
    const std::size_t relay_size = site_count*relay_stride;
    auto* relay = allocate_relay(sites[0], relay_size);
    if (relay == nullptr) {
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: cannot allocate relay\n");
        return false;
    }

    std::array<std::int32_t,max_call_sites> displacements{};
    for (std::size_t i=0; i<site_count; ++i) {
        // The patched site already uses the C ABI. A tail jump avoids creating
        // a temporary native frame that a Lua OOM longjmp would skip.
        const auto resource_register=i<gate_site_index
            ? profile::callers[i].resource_register : profile::ResourceRegister::none;
        const auto size = i == gate_site_index
            ? native_gate_relay(relay+i*relay_stride, expected_targets[i])
            : tail_jump_relay(relay+i*relay_stride, resource_register!=profile::ResourceRegister::none
                ? reinterpret_cast<Address>(&cache_file_loadbuffer)
                : reinterpret_cast<Address>(&cache_loadbuffer),resource_register);
        if (size == 0 || size > relay_stride) {
            std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: native gate relay unavailable\n");
            munmap(relay, relay_size);
            return false;
        }
        if (!displacement(sites[i], reinterpret_cast<Address>(relay+i*relay_stride), displacements[i])) {
            std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: relay out of range\n");
            munmap(relay, relay_size);
            return false;
        }
    }
    __builtin___clear_cache(reinterpret_cast<char*>(relay), reinterpret_cast<char*>(relay+relay_size));
    if (mprotect(relay, relay_size, PROT_READ | PROT_EXEC) != 0) {
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: cannot seal relay: %s\n",
                     std::strerror(errno));
        munmap(relay, relay_size);
        return false;
    }

    std::array<Address,max_call_sites*2> pages{};
    std::size_t page_count = 0;
    for (std::size_t i=0; i<site_count; ++i) {
        const auto add_page = [&](Address address) {
            const auto page = address-address%page_size;
            bool seen = false;
            for (std::size_t j=0; j<page_count; ++j) seen = seen || pages[j] == page;
            if (!seen) pages[page_count++] = page;
        };
        add_page(sites[i]);
        add_page(sites[i]+4);
    }
    std::size_t opened = 0;
    for (; opened<page_count; ++opened) {
        if (!dst::mapped(image, pages[opened]-image.base, page_size, PF_R | PF_X, PF_W)
            || mprotect(reinterpret_cast<void*>(pages[opened]), page_size,
                        PROT_READ | PROT_WRITE | PROT_EXEC) != 0) break;
    }
    if (opened != page_count) {
        for (std::size_t i=0; i<opened; ++i)
            mprotect(reinterpret_cast<void*>(pages[i]), page_size, PROT_READ | PROT_EXEC);
        munmap(relay, relay_size);
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: cannot patch call sites\n");
        return false;
    }

    std::array<std::array<unsigned char,5>,max_call_sites> before{};
    for (std::size_t i=0; i<site_count; ++i) {
        std::memcpy(before[i].data(), reinterpret_cast<void*>(sites[i]), sizeof(before[i]));
        const auto target = static_cast<Address>(
            static_cast<std::int64_t>(sites[i]+5)+read<std::int32_t>(sites[i], 1));
        if (before[i][0] != 0xe8 || target != expected_targets[i]) {
            for (std::size_t j=0; j<site_count; ++j) {
                if (j < i) std::memcpy(reinterpret_cast<void*>(sites[j]), before[j].data(), 5);
            }
            for (std::size_t j=0; j<page_count; ++j)
                mprotect(reinterpret_cast<void*>(pages[j]), page_size, PROT_READ | PROT_EXEC);
            munmap(relay, relay_size);
            std::fprintf(stderr,
                "[fl_server_patch] lua-bytecode-cache-v1 skipped: call site changed during startup\n");
            return false;
        }
    }

    for (std::size_t i=0; i<site_count; ++i) {
        unsigned char patched[5] = {0xe8};
        std::memcpy(patched+1, &displacements[i], sizeof(displacements[i]));
        std::memcpy(reinterpret_cast<void*>(sites[i]), patched, sizeof(patched));
        __builtin___clear_cache(reinterpret_cast<char*>(sites[i]),
                                reinterpret_cast<char*>(sites[i]+sizeof(patched)));
    }
    for (std::size_t i=0; i<page_count; ++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]), page_size, PROT_READ | PROT_EXEC) != 0) {
            std::fprintf(stderr,
                "[fl_server_patch] lua-bytecode-cache-v1 cannot restore RX: %s; aborting startup\n",
                std::strerror(errno));
            _exit(EXIT_FAILURE);
        }
    }

    loadbuffer = reinterpret_cast<decltype(loadbuffer)>(loadbuffer_address);
    dump = reinterpret_cast<decltype(dump)>(dump_address);
    native_buffer_reader = gate_targets[native_gate_profile::buffer_reader_index];
    lua.pushlstring = reinterpret_cast<decltype(lua.pushlstring)>(targets.get(Symbol::ref_420120));
    lua.rawgeti = reinterpret_cast<decltype(lua.rawgeti)>(protection_api[0]);
    lua.tocfunction = reinterpret_cast<decltype(lua.tocfunction)>(protection_api[1]);
    lua.ref = reinterpret_cast<decltype(lua.ref)>(protection_api[2]);
#define BIND(field,symbol) lua.field = reinterpret_cast<decltype(lua.field)>(targets.get(Symbol::symbol))
    BIND(gettop,lua_gettop); BIND(settop,lua_settop); BIND(checkstack,lua_checkstack); BIND(type,lua_type);
    BIND(remove,ref_41fa30); BIND(pushnil,lua_pushnil);
    BIND(toboolean,lua_toboolean); BIND(tolstring,ref_41fec0); BIND(touserdata,lua_touserdata);
    BIND(newuserdata,ref_420e30);
    BIND(pushstring,lua_pushstring); BIND(pushlightuserdata,lua_pushlightuserdata);
    BIND(pushvalue,lua_pushvalue); BIND(pushcclosure,lua_pushcclosure);
    BIND(getfield,lua_getfield); BIND(setfield,lua_setfield); BIND(rawget,lua_rawget);
    BIND(call,lua_call); BIND(error,lua_error); BIND(pcall,lua_pcall);
#undef BIND
    lua_source_transform::configure(targets, protection_api[0], protection_api[2], protection_api[1], loadbuffer);
    fl_server_patch::log_install(
        "[fl_server_patch] installed Lua loadbuffer relay: call_sites=%zu "
        "bytecode_cache=%s source_transform=available\n",
        gate_site_index,
        enable_cache ? "true" : "false");
    return true;
}

bool ready_for_scripts()
{
    return vm_ready.load(std::memory_order_acquire);
}

void register_bootstrap(State* state)
{
    // A state switch must never reuse the previous VM's bytecode identity.
    vm_ready.store(false, std::memory_order_release);
    vm_state.store(nullptr, std::memory_order_relaxed);
    prepare_reference = -1;
    if (!state || !loadbuffer || !dump || !lua.gettop || !lua.settop || !lua.remove
        || !lua.checkstack || !lua.type || !lua.toboolean || !lua.tolstring || !lua.touserdata
        || !lua.newuserdata || !lua.pushstring || !lua.pushlstring || !lua.pushlightuserdata
        || !lua.pushnil || !lua.pushvalue || !lua.pushcclosure || !lua.getfield || !lua.setfield
        || !lua.rawget || !lua.rawgeti || !lua.tocfunction || !lua.ref || !lua.pcall
        || !lua.call || !lua.error) return;
    if (!animation_cache::initialize_storage()) {
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: shared storage unavailable\n");
        return;
    }
    const int top = lua.gettop(state);
    if (!lua.checkstack(state, 4)) {
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 skipped: Lua stack unavailable\n");
        return;
    }
    // Match the established PO bootstrap pattern: reserve stack first, then
    // enter pcall before loading source or pushing bootstrap arguments.
    lua.pushcclosure(state, &install_bootstrap, 0);
    ProbeContext probe{state};
    auto* previous_probe = active_probe_context;
    auto* previous_permit = active_load_permit;
    active_probe_context = &probe;
    const int status = lua.pcall(state, 0, 1, 0);
    active_load_permit = previous_permit;
    active_probe_context = previous_probe;
    std::free(probe.original.data);
    std::free(probe.restored.data);
    const bool installed = status == 0 && lua.toboolean(state, -1) != 0;
    if (!installed) {
        const char* reason = status == 0 ? "installer returned false"
            : (lua.type(state, -1) == 4 ? lua.tolstring(state, -1, nullptr) : "non-string Lua error");
        std::fprintf(stderr, "[fl_server_patch] lua-bytecode-cache-v1 initialization failed: %s\n", reason);
    } else {
        FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] lua-bytecode-cache-v1 prepared Lua bootstrap\n");
    }
    lua.settop(state, top);
}

} // namespace fl_server_patch::lua_bytecode_cache
