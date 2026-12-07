#include "patch_locator.hpp"

#include "animation_cache_profile.hpp"
#include "animation_snapshot_profile.hpp"
#include "animation_source_profile.hpp"
#include "find_entities_api_profile.hpp"
#include "find_entities_extra_profile.hpp"
#include "find_entities_light_profile.hpp"
#include "find_entities_profile.hpp"
#include "find_entities_tag_profile.hpp"
#include "find_entity_by_profile.hpp"
#include "frame_idle_gc_profile.hpp"
#include "klei_http_proxy_profile.hpp"
#include "lua_bytecode_cache_profile.hpp"
#include "lua_bytecode_native_gate_profile.hpp"
#include "lua_bytecode_protection_profile.hpp"
#include "lua_bytecode_resource_profile.hpp"
#include "migration_arrival_save_profile.hpp"
#include "migration_direct_profile.hpp"
#include "native_path_cache_profile.hpp"
#include "netvar_dirty_profile.hpp"
#include "po_cache_source.hpp"
#include "queryserver_profile.hpp"
#include "refused_path_log_profile.hpp"
#include "rpc_sender_details_profile.hpp"
#include "rpc_signatures.hpp"
#include "shard_rpc_routing_profile.hpp"
#include "startup_resource_profile.hpp"
#include "sync_clean_profile.hpp"
#include "workshop_download_profile.hpp"

#include <cstddef>
#include <cstdint>

namespace fl_server_patch::scan_catalog_detail {

using dst::Image;
using dst::locator::PreparedPattern;

void scan_rule(const Image& image, const PreparedPattern& pattern, std::size_t trailing=0)
{
    (void)pattern.scan(image,trailing);
}

void scan_bytes(const Image& image, const std::int16_t* bytes, std::size_t size,
               std::size_t trailing=0)
{
    scan_rule(image,dst::locator::prepare(bytes,size),trailing);
}

template<std::size_t N>
void scan_rule(const Image& image, const std::int16_t (&bytes)[N], std::size_t trailing=0)
{
    scan_bytes(image,bytes,N,trailing);
}

template<std::size_t N>
void scan_rule(const Image& image, const dst::signatures::HexPattern<N>& pattern,
               std::size_t trailing=0)
{
    scan_rule(image,dst::locator::prepare(pattern.bytes),trailing);
}

template<class Pattern>
void scan_profile(const Image& image, const Pattern& pattern, std::size_t trailing=0)
{
    scan_bytes(image,pattern.bytes,pattern.size,trailing);
}

} // namespace fl_server_patch::scan_catalog_detail

namespace dst::locator {

void prescan_patterns(const Image& image)
{
    using namespace fl_server_patch;
    using scan_catalog_detail::scan_rule;
    using scan_catalog_detail::scan_profile;

    // Every root below is scanned regardless of feature switches. Reference-
    // bound helpers remain local checks; only entries searched from the image
    // are included here. Sync-search roots/thunks and RakNet roots are owned by
    // their callers and deliberately omitted.

    for (const auto& pattern:animation_profile::patterns)
        if (pattern.root) scan_profile(image,pattern);

    scan_rule(image,animation_snapshot_profile::destructor_bytes);
    scan_rule(image,animation_snapshot_profile::factory_call);
    scan_profile(image,animation_source_profile::local_load);
    scan_profile(image,animation_source_profile::redirected_load);

    for (const auto& pattern:startup_resource_profile::patterns)
        if (pattern.root) scan_profile(image,pattern);

    for (const auto& pattern:find_profile::patterns)
        if (pattern.symbol==find_profile::Symbol::query
            || pattern.symbol==find_profile::Symbol::server_mode)
            scan_profile(image,pattern);
    scan_rule(image,find_api_profile::count_wrapper);
    scan_rule(image,find_api_profile::client_list);
    scan_rule(image,find_api_profile::path_wrapper);
    scan_rule(image,find_extra_profile::registered_query);
    scan_rule(image,find_extra_profile::first_wrapper);
    scan_rule(image,find_light_profile::query);
    scan_rule(image,find_tag_profile::add_wrapper);
    scan_rule(image,find_tag_profile::remove_wrapper);
    for (const auto& pattern:find_by_profile::patterns)
        if (pattern.root || pattern.symbol == find_by_profile::Symbol::read_tags)
            scan_profile(image,pattern);
    scan_rule(image,find_by_profile::lua_pushnumber_bytes);
    scan_rule(image,po_source::tolstring_bytes);
    scan_rule(image,find_by_profile::lua_rawset_bytes);

    scan_rule(image,klei_proxy_profile::request_setup);
    for (const auto& pattern:lua_bytecode_cache::profile::patterns)
        scan_profile(image,pattern);
    for (const auto& caller:lua_bytecode_cache::profile::callers)
        scan_catalog_detail::scan_bytes(image,caller.shape,caller.shape_size);
    scan_rule(image,lua_bytecode_cache::native_gate_profile::pushlstring);
    for (const auto& pattern:lua_bytecode_cache::protection_profile::patterns)
        scan_profile(image,pattern);
    scan_profile(image,lua_bytecode_resource_profile::archive_init);
    scan_profile(image,lua_bytecode_resource_profile::archive_load);

    scan_rule(image,migration_arrival_profile::receiver);
    scan_rule(image,migration_profile::sender);
    scan_rule(image,migration_profile::handshake);
    scan_rule(image,queryserver_profile::entry);
    scan_rule(image,dst::signatures::kBroadcast);
    scan_rule(image,dst::signatures::kLocal);
    scan_rule(image,rpc_sender_details_profile::client_root);
    scan_rule(image,rpc_sender_details_profile::shard_root);
    scan_rule(image,shard_rpc_routing_profile::sender);
    scan_rule(image,shard_rpc_routing_profile::receiver);
    scan_rule(image,shard_rpc_routing_profile::encoder);

    namespace paths = native_path_cache::profile;
    scan_profile(image,paths::functions[paths::exists_index].shape);
    scan_profile(image,paths::functions[paths::load_index].shape);

    for (const auto& entry:netvar_dirty_profile::entries)
        scan_profile(image,entry.shape);
    for (const auto& type:netvar_dirty_profile::types)
        scan_profile(image,type.constructor);

    scan_rule(image,refused_path_profile::log_pattern,5);
    scan_rule(image,refused_path_profile::atlas_log_pattern);
    scan_rule(image,refused_path_profile::undefined_prefab_log_pattern);

    scan_rule(image,frame_idle_profile::update_site);
    for (const auto& shape : workshop_profile::shapes)
        scan_catalog_detail::scan_bytes(image, shape.bytes, shape.size);
    scan_rule(image,sync_clean_profile::send);
    scan_rule(image,sync_clean_profile::constructor);
}

} // namespace dst::locator
