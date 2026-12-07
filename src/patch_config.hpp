#pragma once

#include "steam_cm.hpp"

#include <limits.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace fl_server_patch {

struct Config {
    bool cache_coordination = true;
    char cache_manager_shard[256]{};
    bool reader_skip_workshop_updates = true;
    bool workshop_download_guard = true;
    bool workshop_manifest_verify = true;
    unsigned int workshop_download_stall_seconds = 60;
    unsigned int cache_wait_seconds = 600;
    unsigned int cache_election_wait_seconds = 1;
    bool enabled = true;
    bool memory_lock = true;
    bool cpu_affinity = false;
    char cpu_affinity_config[PATH_MAX] = "fl_server_patch_cpu.conf";
    bool animation_parsed_snapshot = true;
    bool animation_numa_replicas = false;
    bool shard_rpc_optimization = true;
    bool raknet_reuse_socket_wrapper = true;
    bool migration_force_direct = false;
    bool migration_arrival_save_protection = true;
    char migration_default_host[254]{};
    std::unordered_map<std::uint32_t, std::string> migration_hosts;
    bool steam_cm_cache_first = true;
    SteamCmRegion steam_cm_preferred_region = SteamCmRegion::shanghai;
    bool klei_http_proxy = false;
    char klei_proxy_url[768]{};
    bool url_whitelist_unrestricted = true;
    bool suppress_mod_refused_path_log = true;
    bool suppress_minimap_addatlas_log = true;
    bool suppress_undefined_prefab_log = true;
    bool suppress_invalid_rpc_sender_log = true;
    bool rpc_sender_diagnostics = false;
    bool sync_cache_client_lookup = true;
    bool sync_batch_visibility_erase = true;
    bool sync_batch_visibility_insert = true;
    bool sync_skip_clean = true;
    bool sleep_awake_index = true;
    bool frame_idle_gc = true;
    bool sleep_candidate_batch = true;
    bool netvar_dirty_index = true;
    bool find_entities_refactor = true;
    bool find_entity_by = true;
    bool stagger_mob_wake = true;
    bool skip_brain_debug_snapshot = true;
    bool inventory_empty_armor_opt = true;
    bool fan_angle_cache = true;
    bool locomotor_update_opt = true;
    bool lua_query_throttle = true;
    bool lua_query_tags = true;
    bool lua_platform_lookup = true;
    bool animation_decompression_cache = true;
    bool po_cache = true;
    bool resource_buffer_fill = true;
    bool resource_fast_decompression = true;
    bool skip_unused_texture_decompression = true;
    bool lua_bytecode_cache = true;
    bool startup_skip_frontend = true;
    bool startup_skip_mod_scripts = true;
    bool mod_loading_optimizations = true;
    bool path_lookup_cache = true;
    bool shared_resource_path_cache = true;
};

// Called once before scanning or patching. Invalid configuration disables installation.
bool load_config(Config& result);

} // namespace fl_server_patch
