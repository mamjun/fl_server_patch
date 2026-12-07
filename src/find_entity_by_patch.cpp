#include "heap_probe_link.hpp"
#include "patch_locator.hpp"
#include "diagnostics.hpp"
#include "find_entity_by.hpp"
#include "find_entity_by_detail.hpp"
#include "native_call_relay.hpp"
#include "po_cache.hpp"
#include "po_cache_source.hpp"
#include "startup_lua.hpp"
#include "cache_coordinator.hpp"
#include "lua_bytecode_cache.hpp"
#include "rpc_sender_details.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {
using find_by_detail::Address;
using find_by_detail::Symbol;
using find_by_detail::Targets;
using find_by_detail::read;
namespace profile = find_by_profile;

bool matches(const dst::Image& image, Address address, const profile::Pattern& p)
{
    return dst::locator::matches(image, address, dst::locator::prepare(p.bytes, p.size));
}

bool api_target(const dst::Image& image, Address address)
{
    return address >= image.base
        && dst::mapped(image, address-image.base, 4, PF_R | PF_X, PF_W)
        && read<std::uint32_t>(address) == 0xfa1e0ff3U;
}

bool query_root(Symbol symbol)
{
    return symbol == Symbol::find_wrapper || symbol == Symbol::manager_update
        || symbol == Symbol::server_mode;
}

bool locate(const dst::Image& image, Targets& targets, bool include_query)
{
    if (image.headers == nullptr) return false;
    for (const auto& p : profile::patterns) {
        if (!p.root || (query_root(p.symbol) && !include_query)) continue;
        if (targets.get(p.symbol) != 0) continue;
        const auto found = dst::locator::unique(image, dst::locator::prepare(p.bytes, p.size));
        if (!found) {
            std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 skipped: %s signature missing/ambiguous\n", p.name);
            return false;
        }
        targets.addresses[static_cast<std::size_t>(p.symbol)] = found;
    }
    constexpr auto count = sizeof(profile::patterns)/sizeof(profile::patterns[0]);
    bool checked[count]{};
    for (;;) {
        bool progress = false;
        for (std::size_t i=0; i<count; ++i) {
            const auto& p = profile::patterns[i];
            const auto address = targets.get(p.symbol);
            if (checked[i] || address == 0) continue;
            if (!matches(image, address, p)) {
                std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 skipped: %s shape/layout mismatch\n", p.name);
                return false;
            }
            for (std::size_t j=0; j<p.ref_count; ++j) {
                const auto& r = p.refs[j];
                const auto at = address+r.at;
                const std::int64_t delta = r.width == 1 ? read<std::int8_t>(at, r.displacement)
                                                       : read<std::int32_t>(at, r.displacement);
                const auto target = static_cast<Address>(static_cast<std::int64_t>(at+r.size)+delta);
                auto& bound = targets.addresses[static_cast<std::size_t>(r.target)];
                const bool executable = r.kind == profile::Kind::Executable;
                if (target < image.base || !dst::mapped(image, target-image.base, 1,
                        executable ? PF_R | PF_X : PF_R, executable ? PF_W : 0)
                    || (bound != 0 && bound != target)) {
                    std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 skipped: %s reference mismatch at +0x%zx\n", p.name, r.at);
                    return false;
                }
                bound = target;
            }
            checked[i] = true;
            progress = true;
        }
        if (!progress) break;
    }
    const auto slot = targets.get(Symbol::sim_name_slot);
    if (slot < image.base || !dst::mapped(image, slot-image.base, sizeof(Address), PF_R)) return false;
    const auto name = read<Address>(slot);
    if (name < image.base || !dst::mapped(image, name-image.base, 4, PF_R)
        || std::memcmp(reinterpret_cast<const void*>(name), "Sim", 4) != 0) {
        std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 skipped: unexpected Sim class name\n");
        return false;
    }
    const auto global_name = targets.get(Symbol::ref_44956d);
    if (global_name < image.base || !dst::mapped(image, global_name-image.base, 7, PF_R)
        || std::memcmp(reinterpret_cast<const void*>(global_name), "TheSim", 7) != 0) {
        std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 skipped: unexpected Sim global assignment\n");
        return false;
    }
    if (include_query) {
        // Tie the independently matched query wrapper to this class's real
        // method descriptor, including its this adjustment and member-call form.
        bool query_bound = false;
        const Address table = targets.get(Symbol::ref_52ab40);
        for (std::size_t i=0; i<4096; ++i) {
            const auto entry = table+i*32;
            if (entry < image.base || !dst::mapped(image, entry-image.base, 32, PF_R)) break;
            const auto method_name = read<Address>(entry);
            if (method_name == 0) break;
            if (method_name >= image.base && dst::mapped(image, method_name-image.base, 13, PF_R)
                && std::memcmp(reinterpret_cast<const void*>(method_name), "FindEntities", 13) == 0) {
                query_bound = read<Address>(entry, 8) == targets.get(Symbol::find_wrapper)
                    && read<Address>(entry, 16) == 0 && read<Address>(entry, 24) == 0;
                break;
            }
        }
        if (!query_bound) {
            std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 query disabled: native FindEntities binding changed\n");
            return false;
        }
        const auto manager_slot = targets.get(Symbol::manager_slot);
        if (manager_slot < image.base || !dst::mapped(image, manager_slot-image.base, sizeof(Address), PF_R | PF_W)
            || read<Address>(manager_slot) != 0) {
            std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 query disabled: startup loading required\n");
            return false;
        }
    }
    // Every callable in the selected graph must have an IBT landing pad. Calls
    // keep going to game entry addresses if a VM injector redirects them later.
    for (const auto& p : profile::patterns) {
        const auto address = targets.get(p.symbol);
        if (address != 0 && read<std::uint32_t>(address) != 0xfa1e0ff3U) {
            std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 skipped: helper has no ENDBR64\n");
            return false;
        }
    }
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] matched find-entity-by-v1 %s: Sim registration=%p native query=%p\n",
        include_query ? "query graph" : "common graph",
        reinterpret_cast<void*>(targets.get(Symbol::sim_register)),
        reinterpret_cast<void*>(targets.get(Symbol::query_layout)));
    return true;
}

bool locate_tolstring(const dst::Image& image, Targets& targets)
{
    auto found = targets.get(Symbol::ref_41fec0);
    if (found == 0) {
        found = dst::locator::unique(image,
            dst::locator::prepare(po_source::tolstring_bytes,
                                  sizeof(po_source::tolstring_bytes)/sizeof(po_source::tolstring_bytes[0])));
    }
    const auto pattern = dst::locator::prepare(
        po_source::tolstring_bytes, sizeof(po_source::tolstring_bytes)/sizeof(po_source::tolstring_bytes[0]));
    if (found == 0 || !dst::locator::matches(image, found, pattern)) {
        std::fprintf(stderr, "[fl_server_patch] Lua API lua_tolstring independent signature unavailable\n");
        return false;
    }
    Address call_targets[4]{};
    std::size_t call_count=0;
    for (const auto& ref : po_source::tolstring_refs) {
        const auto at = found+ref.at;
        const auto delta = read<std::int32_t>(at, ref.displacement);
        const auto target = static_cast<Address>(static_cast<std::int64_t>(at+ref.size)+delta);
        if (target < image.base || !dst::mapped(image, target-image.base, 4, PF_R | PF_X, PF_W)
            || call_count >= sizeof(call_targets)/sizeof(call_targets[0])) return false;
        call_targets[call_count++]=target;
    }
    if (call_count != 4
        || call_targets[0] != targets.get(Symbol::ref_41f6c0)
        || call_targets[2] != targets.get(Symbol::ref_41f6c0)
        || call_targets[3] != targets.get(Symbol::ref_4255c0)) {
        return false;
    }
    targets.addresses[static_cast<std::size_t>(Symbol::ref_41fec0)] = found;
    return true;
}

bool locate_lua_pushnumber(const dst::Image& image, Targets& targets)
{
    auto found = targets.get(Symbol::lua_pushnumber);
    const auto pattern = dst::locator::prepare(
        profile::lua_pushnumber_bytes,
        sizeof(profile::lua_pushnumber_bytes)/sizeof(profile::lua_pushnumber_bytes[0]));
    if (found == 0) found = dst::locator::unique(image, pattern);
    if (found == 0 || !dst::locator::matches(image, found, pattern)) {
        std::fprintf(stderr, "[fl_server_patch] rpc-sender-details-v1 Lua API lua_pushnumber unavailable\n");
        return false;
    }
    targets.addresses[static_cast<std::size_t>(Symbol::lua_pushnumber)] = found;
    return true;
}

void locate_read_tags_api(const dst::Image& image, Targets& targets)
{
    const profile::Pattern* pattern = nullptr;
    for (const auto& candidate : profile::patterns) {
        if (candidate.symbol == Symbol::read_tags) {
            pattern = &candidate;
            break;
        }
    }
    if (pattern == nullptr) return;
    const auto& p = *pattern;
    const auto found = dst::locator::unique(image, dst::locator::prepare(p.bytes, p.size));
    if (found == 0 || !matches(image, found, p)) return;
    Targets merged = targets;
    for (std::size_t i=0; i<p.ref_count; ++i) {
        const auto& ref = p.refs[i];
        const auto at = found+ref.at;
        const auto delta = ref.width == 1 ? read<std::int8_t>(at, ref.displacement)
                                          : read<std::int32_t>(at, ref.displacement);
        const auto target = static_cast<Address>(static_cast<std::int64_t>(at+ref.size)+delta);
        const bool executable = ref.kind == profile::Kind::Executable;
        if (target < image.base || !dst::mapped(image, target-image.base, 4,
                executable ? PF_R | PF_X : PF_R, executable ? PF_W : 0)) return;
        auto& bound = merged.addresses[static_cast<std::size_t>(ref.target)];
        if (bound != 0 && bound != target) return;
        bound = target;
    }
    auto& read_tags = merged.addresses[static_cast<std::size_t>(Symbol::read_tags)];
    if (read_tags != 0 && read_tags != found) return;
    read_tags = found;
    targets = merged;
}

bool locate_rawset(const dst::Image& image, Targets& targets)
{
    auto found = targets.get(Symbol::ref_420790);
    const auto pattern = dst::locator::prepare(
        profile::lua_rawset_bytes,
        sizeof(profile::lua_rawset_bytes)/sizeof(profile::lua_rawset_bytes[0]));
    if (found == 0) found = dst::locator::unique(image, pattern);
    if (found == 0 || !dst::locator::matches(image, found, pattern)) {
        std::fprintf(stderr, "[fl_server_patch] po-cache-v1 skipped: lua_rawset signature unavailable\n");
        return false;
    }
    if (read<std::uint8_t>(found+0x0b) != 0xe8
        || read<std::uint8_t>(found+0x22) != 0xe8) {
        std::fprintf(stderr, "[fl_server_patch] po-cache-v1 skipped: lua_rawset call layout changed\n");
        return false;
    }
    const auto first_target = static_cast<Address>(
        static_cast<std::int64_t>(found+0x10)+read<std::int32_t>(found+0x0c));
    const auto second_target = static_cast<Address>(
        static_cast<std::int64_t>(found+0x27)+read<std::int32_t>(found+0x23));
    if (first_target != targets.get(Symbol::ref_41f6c0)
        || second_target < image.base
        || !dst::mapped(image, second_target-image.base, 4, PF_R | PF_X, PF_W)) {
        std::fprintf(stderr, "[fl_server_patch] po-cache-v1 skipped: lua_rawset index resolver changed\n");
        return false;
    }
    targets.addresses[static_cast<std::size_t>(Symbol::ref_420790)] = found;
    return true;
}

bool source_transform_apis_ready(const dst::Image& image, const Targets& targets, bool graph_verified)
{
    constexpr Symbol required[] = {
        Symbol::lua_gettop, Symbol::lua_settop, Symbol::ref_41fa30, Symbol::lua_type,
        Symbol::ref_41fec0, Symbol::lua_toboolean, Symbol::lua_pushvalue,
        Symbol::lua_pushstring, Symbol::lua_pushnil, Symbol::ref_420120,
        Symbol::lua_pushcclosure, Symbol::lua_call, Symbol::lua_pcall,
    };
    for (const auto symbol : required) {
        const auto address = targets.get(symbol);
        if (address == 0 || (!graph_verified && !api_target(image, address))) return false;
    }
    return true;
}

bool po_apis_ready(const dst::Image& image, Targets& targets)
{
    if (!locate_rawset(image, targets)) return false;
    constexpr Symbol required[] = {
        Symbol::lua_settop, Symbol::lua_checkstack, Symbol::lua_type, Symbol::lua_pushnil,
        Symbol::lua_pushstring, Symbol::ref_420120, Symbol::ref_41fec0, Symbol::lua_pushvalue,
        Symbol::lua_pushcclosure, Symbol::ref_420e30, Symbol::lua_touserdata,
        Symbol::lua_getfield, Symbol::lua_call, Symbol::lua_pcall, Symbol::lua_error,
        Symbol::ref_420590, Symbol::ref_420d50,
    };
    for (const auto symbol : required) {
        const auto address = targets.get(symbol);
        if (!api_target(image, address)) {
            std::fprintf(stderr, "[fl_server_patch] po-cache-v1 skipped: Lua API %zu unavailable\n",
                static_cast<std::size_t>(symbol));
            return false;
        }
    }
    return true;
}

bool displacement(Address site, Address target, std::int32_t& delta)
{
    const auto d = static_cast<std::int64_t>(target)-static_cast<std::int64_t>(site+5);
    if (d < std::numeric_limits<std::int32_t>::min() || d > std::numeric_limits<std::int32_t>::max()) return false;
    delta = static_cast<std::int32_t>(d);
    return true;
}

unsigned char* allocate_relay(Address site, std::size_t page_size)
{
    constexpr Address step = 16*1024*1024;
    const auto aligned = site-site%page_size;
    for (Address i=1; i<=64; ++i) {
        for (unsigned int direction=0; direction<2; ++direction) {
            const auto distance = i*step;
            if ((!direction && aligned > std::numeric_limits<Address>::max()-distance)
                || (direction && aligned < distance+page_size)) continue;
            auto hint = direction ? aligned-distance : aligned+distance;
            hint -= hint%page_size;
            void* memory = mmap(reinterpret_cast<void*>(hint), page_size, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (memory == MAP_FAILED) continue;
            std::int32_t delta;
            if (displacement(site, reinterpret_cast<Address>(memory), delta)) return static_cast<unsigned char*>(memory);
            munmap(memory, page_size);
        }
    }
    return nullptr;
}

bool install(const dst::Image& image, const Targets& targets, bool enable_query)
{
    if (!find_by_detail::configure(targets, enable_query)) {
        std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 skipped: Lua API validation failed\n");
        return false;
    }
    const auto page_query = sysconf(_SC_PAGESIZE);
    if (page_query < 448) return false;
    const auto page_size = static_cast<std::size_t>(page_query);
    const Address site = targets.get(Symbol::sim_register)+profile::register_call_offset;
    unsigned char before[5], after[5];
    std::memcpy(before, reinterpret_cast<void*>(site), 5);
    std::int32_t old_delta;
    std::memcpy(&old_delta, before+1, sizeof(old_delta));
    if (before[0] != 0xe8 || static_cast<Address>(static_cast<std::int64_t>(site+5)+old_delta)
        != targets.get(Symbol::lua_setfield)) return false;
    auto* relay = allocate_relay(site, page_size);
    if (relay == nullptr) return false;
    const auto size = native_patch::preserving_relay(relay, reinterpret_cast<Address>(&find_by_detail::register_method));
    std::int32_t delta;
    if (size > page_size || !displacement(site, reinterpret_cast<Address>(relay), delta)) {
        munmap(relay, page_size);
        return false;
    }
    after[0] = 0xe8;
    std::memcpy(after+1, &delta, sizeof(delta));
    __builtin___clear_cache(reinterpret_cast<char*>(relay), reinterpret_cast<char*>(relay+size));
    if (mprotect(relay, page_size, PROT_READ | PROT_EXEC) != 0) {
        munmap(relay, page_size);
        return false;
    }
    const Address first_page = site-site%page_size;
    const Address last_page = (site+4)-(site+4)%page_size;
    const auto span = last_page-first_page+page_size;
    if (first_page < image.base || !dst::mapped(image, first_page-image.base, span, PF_R | PF_X, PF_W)
        || mprotect(reinterpret_cast<void*>(first_page), span, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        munmap(relay, page_size);
        return false;
    }
    const bool unchanged = std::memcmp(reinterpret_cast<void*>(site), before, 5) == 0;
    if (unchanged) {
        std::memcpy(reinterpret_cast<void*>(site), after, 5);
        __builtin___clear_cache(reinterpret_cast<char*>(site), reinterpret_cast<char*>(site+5));
    }
    if (mprotect(reinterpret_cast<void*>(first_page), span, PROT_READ | PROT_EXEC) != 0) {
        std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 cannot restore RX: %s; aborting startup\n", std::strerror(errno));
        _exit(EXIT_FAILURE);
    }
    if (!unchanged) munmap(relay, page_size);
    return unchanged; // Active relay and NODELETE library remain until exit.
}
} // namespace

void install_find_entity_by(const dst::Image& image, const Config& config)
{
    const bool rpc_requested=config.rpc_sender_diagnostics && !config.suppress_invalid_rpc_sender_log
        && rpc_sender_details::prepared();
    const bool startup_requested=config.startup_skip_frontend || config.startup_skip_mod_scripts
        || config.mod_loading_optimizations
        || config.find_entity_by || config.skip_brain_debug_snapshot || config.stagger_mob_wake
        || config.inventory_empty_armor_opt || config.fan_angle_cache || config.locomotor_update_opt
        || config.lua_query_throttle
        || config.lua_query_tags || config.lua_platform_lookup
        || config.path_lookup_cache || config.shared_resource_path_cache
        || cache_coordinator::needs_stage_hooks();
    if (!config.find_entity_by && !config.po_cache && !startup_requested && !config.lua_bytecode_cache && !rpc_requested && !fl_heap_probe_entry_v1) {
        FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] find-entity-by-v1 disabled by feature switch\n");
        return;
    }
    Targets targets{};
    bool query_ready=false;
    if (config.find_entity_by) {
        Targets query_targets{};
        query_ready=locate(image,query_targets,true);
        if (query_ready) {
            targets=query_targets;
        } else {
            std::fprintf(stderr,
                "[fl_server_patch] find-entity-by-v1 query disabled: native query signatures unavailable; "
                "retrying with common Sim/Lua graph and independent source transforms\n");
        }
    }
    if (!query_ready && !locate(image, targets, false)) {
        cache_coordinator::skip_lua_stages("Sim/Lua signatures unavailable");
        std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 skipped: required signatures or startup state unavailable\n");
        return;
    }
    const bool lua_api_needed=config.po_cache || config.lua_bytecode_cache || startup_requested
        || rpc_requested;
    if (!query_ready && config.po_cache) locate_read_tags_api(image,targets);
    const bool tolstring_ready=!lua_api_needed || (query_ready
        ? api_target(image,targets.get(Symbol::ref_41fec0)) : locate_tolstring(image,targets));
    const bool po_ready=config.po_cache && tolstring_ready && (query_ready || po_apis_ready(image,targets))
        && po_cache::configure(image,targets);
    const bool source_apis_ready=tolstring_ready && source_transform_apis_ready(image,targets,query_ready);
    const bool startup_ready=(startup_requested || po_ready)
        && startup_lua::configure(image,targets,config,query_ready);
    const bool rpc_ready=rpc_requested
        && (query_ready || locate_lua_pushnumber(image,targets))
        && tolstring_ready
        && rpc_sender_details::configure(image,targets);
    if (!query_ready && !po_ready && !startup_ready && !config.lua_bytecode_cache && !rpc_ready && !fl_heap_probe_entry_v1) return;
    if (install(image, targets, query_ready)) {
        [[maybe_unused]] const bool loader_ready=(config.lua_bytecode_cache || startup_ready) && source_apis_ready
            && lua_bytecode_cache::install(image,targets,config.lua_bytecode_cache);
        if (rpc_ready) rpc_sender_details::install(image);
        fl_server_patch::log_install("[fl_server_patch] installed Sim registration hook: find_entity_by=%s po_cache=%s startup_lua=%s lua_loadbuffer=%s; waiting for initialization\n",
                     query_ready ? "true" : "false", po_ready ? "true" : "false",
                     startup_ready ? "true" : "false",loader_ready ? "true" : "false");
    } else {
        cache_coordinator::skip_lua_stages("Sim registration relay unavailable");
        std::fprintf(stderr, "[fl_server_patch] find-entity-by-v1 skipped: could not install registration call relay\n");
    }
}
} // namespace fl_server_patch
