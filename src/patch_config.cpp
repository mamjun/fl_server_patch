#include "diagnostics.hpp"
#include "patch_config.hpp"

#include <cerrno>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <limits.h>
#include <utility>

namespace fl_server_patch {
namespace {

// Use a local data address so dladdr cannot resolve an external PLT entry.
const char module_anchor = 0;

char* trim(char* text)
{
    while (std::isspace(static_cast<unsigned char>(*text))) {
        ++text;
    }
    char* end = text + std::strlen(text);
    while (end > text && std::isspace(static_cast<unsigned char>(end[-1]))) {
        --end;
    }
    *end = '\0';
    return text;
}

bool parse_bool(const char* text, bool& result)
{
    if (std::strcmp(text, "true") == 0 || std::strcmp(text, "1") == 0) {
        result = true;
        return true;
    }
    if (std::strcmp(text, "false") == 0 || std::strcmp(text, "0") == 0) {
        result = false;
        return true;
    }
    return false;
}

bool valid_migration_host(const char* host)
{
    const auto length = std::strlen(host);
    if (length == 0 || length >= sizeof(Config::migration_default_host)) return false;
    // Host only: no URL scheme, embedded port, whitespace or control characters.
    std::size_t label = 0;
    for (std::size_t i = 0; i < length; ++i) {
        const unsigned char c = static_cast<unsigned char>(host[i]);
        if (c == '.') {
            if (label == 0 || host[i - 1] == '-') return false;
            label = 0;
        } else {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                || (c >= '0' && c <= '9') || c == '-')) return false;
            if ((label == 0 && c == '-') || ++label > 63) return false;
        }
    }
    return host[length - 1] != '-';
}

bool add_migration_host(const char* id, const char* host, Config& result)
{
    std::uint32_t shard = 0;
    if (*id == '\0') return false;
    for (const char* p = id; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
        const auto digit = static_cast<std::uint32_t>(*p - '0');
        if (shard > (UINT32_MAX - digit) / 10) return false;
        shard = shard * 10 + digit;
    }
    if (shard == 0 || !valid_migration_host(host)) return false;
    return result.migration_hosts.emplace(shard, host).second;
}

bool valid_proxy_url(const char* value)
{
    // An empty value is allowed while the feature is disabled/unconfigured.
    if (*value == '\0') return true;
    const char* authority = nullptr;
    constexpr const char* schemes[] = {"http://", "https://", "socks5://", "socks5h://"};
    for (const char* scheme : schemes) {
        const auto length = std::strlen(scheme);
        if (std::strncmp(value, scheme, length) == 0) { authority = value + length; break; }
    }
    if (!authority || !*authority) return false;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(authority); *p; ++p)
        if (*p <= 32 || *p >= 127 || *p == '/' || *p == '?' || *p == '#' || *p == '\\') return false;
    const char* at = std::strchr(authority, '@');
    if (at) {
        if (at == authority || std::strchr(at + 1, '@')) return false;
        authority = at + 1;
    }
    const char* port = nullptr;
    if (*authority == '[') {
        const char* end = std::strchr(authority + 1, ']');
        if (!end || end == authority + 1 || end[1] != ':') return false;
        for (const char* p = authority + 1; p < end; ++p)
            if (!std::isxdigit(static_cast<unsigned char>(*p)) && *p != ':' && *p != '.') return false;
        port = end + 2;
    } else {
        const char* colon = std::strchr(authority, ':');
        if (!colon || colon == authority) return false;
        for (const char* p = authority; p < colon; ++p) {
            const unsigned char c = static_cast<unsigned char>(*p);
            if (!std::isalnum(c) && c != '.' && c != '-') return false;
        }
        port = colon + 1;
    }
    if (!*port) return false;
    unsigned int number = 0;
    for (const char* p = port; *p; ++p) {
        if (*p < '0' || *p > '9' || number > 6553) return false;
        number = number * 10 + static_cast<unsigned int>(*p - '0');
    }
    return number > 0 && number <= 65535;
}

bool default_path(char (&path)[PATH_MAX])
{
    Dl_info info{};
    char library_path[PATH_MAX];
    if (dladdr(&module_anchor, &info) == 0 || info.dli_fname == nullptr
        || realpath(info.dli_fname, library_path) == nullptr) {
        std::fprintf(stderr, "[fl_server_patch] skipped: cannot locate library directory for config\n");
        return false;
    }
    char* separator = std::strrchr(library_path, '/');
    if (separator == nullptr) {
        return false;
    }
    separator[1] = '\0';
    const int size = std::snprintf(path, sizeof(path), "%sfl_server_patch.conf", library_path);
    if (size < 0 || static_cast<std::size_t>(size) >= sizeof(path)) {
        std::fprintf(stderr, "[fl_server_patch] skipped: config path too long\n");
        return false;
    }
    return true;
}

bool read_file(const char* path, bool explicitly_selected, Config& result)
{
    FILE* file = std::fopen(path, "r");
    if (file == nullptr) {
        const int error = errno;
        if (!explicitly_selected && error == ENOENT) {
            std::fprintf(stderr, "[fl_server_patch] config not found: %s; using defaults\n", path);
            return true;
        }
        std::fprintf(stderr, "[fl_server_patch] skipped: cannot read config %s: %s\n",
                     path, std::strerror(error));
        return false;
    }

    bool seen_enabled = false;
    bool seen_memory_lock = false;
    bool seen_cpu_affinity = false;
    bool seen_cpu_affinity_config = false;
    bool seen_retired_probe = false;
    bool seen_retired_arena = false;
    bool seen_retired_fallback = false;
    bool seen_retired_ksm = false;
    bool seen_animation_parsed_snapshot = false;
    bool seen_animation_numa_replicas = false;
    bool seen_cache_coordination = false;
    bool seen_cache_manager_shard = false;
    bool seen_reader_skip_workshop_updates = false;
    bool seen_workshop_manifest_verify = false;
    bool seen_workshop_download_guard = false;
    bool seen_workshop_stall = false;
    bool seen_cache_wait = false;
    bool seen_cache_election_wait = false;
    bool seen_shard_rpc = false;
    bool seen_raknet_reuse_socket_wrapper = false;
    bool seen_migration_force_direct = false;
    bool seen_migration_arrival_save_protection = false;
    bool seen_migration_host = false;
    bool seen_steam_cm_cache_first = false;
    bool seen_steam_cm_region = false;
    bool seen_klei_http_proxy = false;
    bool seen_klei_proxy_url = false;
    bool seen_url_whitelist_unrestricted = false;
    bool seen_suppress_mod_refused_path_log = false;
    bool seen_suppress_minimap_addatlas_log = false;
    bool seen_suppress_undefined_prefab_log = false;
    bool seen_rpc_sender_diagnostics = false;
    bool seen_suppress_invalid_rpc_sender_log = false;
    bool seen_sync_cache = false;
    bool seen_sync_batch = false;
    bool seen_sync_batch_insert = false;
    bool seen_sync_skip_clean = false;
    bool seen_sleep_awake_index = false;
    bool seen_frame_idle_gc = false;
    bool seen_sleep_candidate_batch = false;
    bool seen_netvar_dirty_index = false;
    bool seen_find_entities = false;
    bool seen_find_entity_by = false;
    bool seen_stagger_mob_wake = false;
    bool seen_skip_brain_debug_snapshot = false;
    bool seen_inventory_empty_armor_opt = false;
    bool seen_fan_angle_cache = false;
    bool seen_locomotor_update_opt = false;
    bool seen_lua_query_throttle = false;
    bool seen_lua_query_tags = false;
    bool seen_lua_platform_lookup = false;
    bool seen_animation_cache = false;
    bool seen_po_cache = false;
    bool seen_resource_buffer_fill = false;
    bool seen_resource_fast_decompression = false;
    bool seen_skip_unused_texture_decompression = false;
    bool seen_lua_bytecode_cache = false;
    bool seen_startup_skip_frontend = false;
    bool seen_startup_skip_mod_scripts = false;
    bool seen_mod_loading_optimizations = false;
    bool seen_path_lookup_cache = false;
    bool seen_shared_resource_path_cache = false;
    bool valid = true;
    unsigned int line_number = 0;
    char line[1024];
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        ++line_number;
        // Reject a possibly truncated line instead of interpreting a prefix.
        if (std::strlen(line) == sizeof(line) - 1 && std::strchr(line, '\n') == nullptr) {
            valid = false;
            break;
        }
        char* comment = std::strchr(line, '#');
        if (comment != nullptr) {
            *comment = '\0';
        }
        char* key = trim(line);
        if (*key == '\0') {
            continue;
        }
        char* equals = std::strchr(key, '=');
        if (equals == nullptr) {
            valid = false;
            break;
        }
        *equals = '\0';
        key = trim(key);
        char* value = trim(equals + 1);
        bool* setting = nullptr;
        bool* seen = nullptr;
        if (std::strcmp(key, "steam_cm_preferred_region") == 0) {
            if (seen_steam_cm_region) { valid = false; break; }
            if (std::strcmp(value, "shanghai") == 0)
                result.steam_cm_preferred_region = SteamCmRegion::shanghai;
            else if (std::strcmp(value, "hongkong") == 0)
                result.steam_cm_preferred_region = SteamCmRegion::hongkong;
            else { valid = false; break; }
            seen_steam_cm_region = true;
            continue;
        }
        if (std::strcmp(key, "klei_proxy_url") == 0) {
            const auto length = std::strlen(value);
            if (seen_klei_proxy_url || length >= sizeof(result.klei_proxy_url)
                || !valid_proxy_url(value)) {
                valid = false;
                break;
            }
            seen_klei_proxy_url = true;
            std::memcpy(result.klei_proxy_url, value, length + 1);
            continue;
        }
        if (std::strcmp(key, "migration_host") == 0) {
            if (seen_migration_host || !valid_migration_host(value)) {
                valid = false;
                break;
            }
            seen_migration_host = true;
            std::memcpy(result.migration_default_host, value, std::strlen(value) + 1);
            continue;
        }
        constexpr char migration_prefix[] = "migration_host.";
        if (std::strncmp(key, migration_prefix, sizeof(migration_prefix) - 1) == 0) {
            if (!add_migration_host(key + sizeof(migration_prefix) - 1, value, result)) {
                valid = false;
                break;
            }
            continue;
        }
        if (std::strcmp(key, "cpu_affinity_config") == 0) {
            const auto length = std::strlen(value);
            if (seen_cpu_affinity_config || length == 0
                || length >= sizeof(result.cpu_affinity_config)) {
                valid = false;
                break;
            }
            seen_cpu_affinity_config = true;
            std::memcpy(result.cpu_affinity_config, value, length + 1);
            continue;
        }
        if (std::strcmp(key, "cache_manager_shard") == 0) {
            const auto length = std::strlen(value);
            if (seen_cache_manager_shard || length >= sizeof(result.cache_manager_shard)
                || !std::strcmp(value, ".") || !std::strcmp(value, "..")
                || std::strchr(value, '/') || std::strchr(value, '\\')) {
                valid = false;
                break;
            }
            seen_cache_manager_shard = true;
            std::memcpy(result.cache_manager_shard, value, length + 1);
            continue;
        }
        if (std::strcmp(key, "cache_wait_seconds") == 0
            || std::strcmp(key, "cache_election_wait_seconds") == 0
            || std::strcmp(key, "workshop_download_stall_seconds") == 0) {
            const bool election_wait=std::strcmp(key, "cache_election_wait_seconds")==0;
            const bool stall=std::strcmp(key, "workshop_download_stall_seconds")==0;
            bool& seen_wait=stall ? seen_workshop_stall : election_wait ? seen_cache_election_wait : seen_cache_wait;
            unsigned int seconds=0;
            bool number=*value!='\0';
            for (const char* p=value; *p && number; ++p) {
                if (*p<'0' || *p>'9' || seconds>3600) { number=false; break; }
                seconds=seconds*10+static_cast<unsigned int>(*p-'0');
            }
            if (seen_wait || !number || (stall && seconds==0) || seconds>3600) { valid=false; break; }
            seen_wait=true;
            if (stall) result.workshop_download_stall_seconds=seconds;
            else (election_wait ? result.cache_election_wait_seconds : result.cache_wait_seconds)=seconds;
            continue;
        }
        bool retired_value = false;
        if (std::strcmp(key, "enabled") == 0) {
            setting = &result.enabled;
            seen = &seen_enabled;
        } else if (std::strcmp(key, "memory_lock") == 0) {
            setting = &result.memory_lock;
            seen = &seen_memory_lock;
        } else if (std::strcmp(key, "cpu_affinity") == 0) {
            setting = &result.cpu_affinity;
            seen = &seen_cpu_affinity;
        } else if (std::strcmp(key, "startup_crash_fallback") == 0) {
            setting = &retired_value;
            seen = &seen_retired_fallback;
        } else if (std::strcmp(key, "animation_ksm_dedup") == 0) {
            setting = &retired_value;
            seen = &seen_retired_ksm;
        } else if (std::strcmp(key, "animation_shared_arena") == 0) {
            setting = &retired_value;
            seen = &seen_retired_arena;
        } else if (std::strcmp(key, "memory_probe") == 0) {
            setting = &retired_value;
            seen = &seen_retired_probe;
        } else if (std::strcmp(key, "animation_parsed_snapshot") == 0) {
            setting = &result.animation_parsed_snapshot;
            seen = &seen_animation_parsed_snapshot;
        } else if (std::strcmp(key, "animation_numa_replicas") == 0) {
            setting = &result.animation_numa_replicas;
            seen = &seen_animation_numa_replicas;
        } else if (std::strcmp(key, "cache_coordination") == 0) {
            setting = &result.cache_coordination;
            seen = &seen_cache_coordination;
        } else if (std::strcmp(key, "reader_skip_workshop_updates") == 0) {
            setting = &result.reader_skip_workshop_updates;
            seen = &seen_reader_skip_workshop_updates;
        } else if (std::strcmp(key, "workshop_manifest_verify") == 0) {
            setting = &result.workshop_manifest_verify;
            seen = &seen_workshop_manifest_verify;
        } else if (std::strcmp(key, "workshop_download_guard") == 0) {
            setting = &result.workshop_download_guard;
            seen = &seen_workshop_download_guard;
        } else if (std::strcmp(key, "shard_rpc_optimization") == 0) {
            setting = &result.shard_rpc_optimization;
            seen = &seen_shard_rpc;
        } else if (std::strcmp(key, "raknet_reuse_socket_wrapper") == 0) {
            setting = &result.raknet_reuse_socket_wrapper;
            seen = &seen_raknet_reuse_socket_wrapper;
        } else if (std::strcmp(key, "migration_force_direct") == 0) {
            setting = &result.migration_force_direct;
            seen = &seen_migration_force_direct;
        } else if (std::strcmp(key, "migration_arrival_save_protection") == 0) {
            setting = &result.migration_arrival_save_protection;
            seen = &seen_migration_arrival_save_protection;
        } else if (std::strcmp(key, "steam_cm_cache_first") == 0) {
            setting = &result.steam_cm_cache_first;
            seen = &seen_steam_cm_cache_first;
        } else if (std::strcmp(key, "klei_http_proxy") == 0) {
            setting = &result.klei_http_proxy;
            seen = &seen_klei_http_proxy;
        } else if (std::strcmp(key, "url_whitelist_unrestricted") == 0
                   || std::strcmp(key, "queryserver_unrestricted") == 0) {
            // Legacy key now selects the shared predicate, not one caller.
            setting = &result.url_whitelist_unrestricted;
            seen = &seen_url_whitelist_unrestricted;
        } else if (std::strcmp(key, "suppress_mod_refused_path_log") == 0) {
            setting = &result.suppress_mod_refused_path_log;
            seen = &seen_suppress_mod_refused_path_log;
        } else if (std::strcmp(key, "suppress_minimap_addatlas_log") == 0) {
            setting = &result.suppress_minimap_addatlas_log;
            seen = &seen_suppress_minimap_addatlas_log;
        } else if (std::strcmp(key, "suppress_undefined_prefab_log") == 0) {
            setting = &result.suppress_undefined_prefab_log;
            seen = &seen_suppress_undefined_prefab_log;
        } else if (std::strcmp(key, "suppress_invalid_rpc_sender_log") == 0) {
            setting = &result.suppress_invalid_rpc_sender_log;
            seen = &seen_suppress_invalid_rpc_sender_log;
        } else if (std::strcmp(key, "rpc_sender_diagnostics") == 0) {
            setting = &result.rpc_sender_diagnostics;
            seen = &seen_rpc_sender_diagnostics;
        } else if (std::strcmp(key, "sync_cache_client_lookup") == 0) {
            setting = &result.sync_cache_client_lookup;
            seen = &seen_sync_cache;
        } else if (std::strcmp(key, "sync_batch_visibility_erase") == 0) {
            setting = &result.sync_batch_visibility_erase;
            seen = &seen_sync_batch;
        } else if (std::strcmp(key, "sync_batch_visibility_insert") == 0) {
            setting = &result.sync_batch_visibility_insert;
            seen = &seen_sync_batch_insert;
        } else if (std::strcmp(key, "sync_skip_clean") == 0) {
            setting = &result.sync_skip_clean;
            seen = &seen_sync_skip_clean;
        } else if (std::strcmp(key, "sleep_awake_index") == 0) {
            setting = &result.sleep_awake_index;
            seen = &seen_sleep_awake_index;
        } else if (std::strcmp(key, "frame_idle_gc") == 0) {
            setting = &result.frame_idle_gc;
            seen = &seen_frame_idle_gc;
        } else if (std::strcmp(key, "sleep_candidate_batch") == 0) {
            setting = &result.sleep_candidate_batch;
            seen = &seen_sleep_candidate_batch;
        } else if (std::strcmp(key, "netvar_dirty_index") == 0) {
            setting = &result.netvar_dirty_index;
            seen = &seen_netvar_dirty_index;
        } else if (std::strcmp(key, "find_entities_refactor") == 0) {
            setting = &result.find_entities_refactor;
            seen = &seen_find_entities;
        } else if (std::strcmp(key, "find_entity_by") == 0) {
            setting = &result.find_entity_by;
            seen = &seen_find_entity_by;
        } else if (std::strcmp(key, "stagger_mob_wake") == 0) {
            setting = &result.stagger_mob_wake;
            seen = &seen_stagger_mob_wake;
        } else if (std::strcmp(key, "skip_brain_debug_snapshot") == 0) {
            setting = &result.skip_brain_debug_snapshot;
            seen = &seen_skip_brain_debug_snapshot;
        } else if (std::strcmp(key, "inventory_empty_armor_opt") == 0) {
            setting = &result.inventory_empty_armor_opt;
            seen = &seen_inventory_empty_armor_opt;
        } else if (std::strcmp(key, "fan_angle_cache") == 0) {
            setting = &result.fan_angle_cache;
            seen = &seen_fan_angle_cache;
        } else if (std::strcmp(key, "locomotor_update_opt") == 0) {
            setting = &result.locomotor_update_opt;
            seen = &seen_locomotor_update_opt;
        } else if (std::strcmp(key, "lua_query_throttle") == 0) {
            setting = &result.lua_query_throttle;
            seen = &seen_lua_query_throttle;
        } else if (std::strcmp(key, "lua_query_tags") == 0) {
            setting = &result.lua_query_tags;
            seen = &seen_lua_query_tags;
        } else if (std::strcmp(key, "lua_platform_lookup") == 0) {
            setting = &result.lua_platform_lookup;
            seen = &seen_lua_platform_lookup;
        } else if (std::strcmp(key, "animation_decompression_cache") == 0) {
            setting = &result.animation_decompression_cache;
            seen = &seen_animation_cache;
        } else if (std::strcmp(key, "po_cache") == 0) {
            setting = &result.po_cache;
            seen = &seen_po_cache;
        } else if (std::strcmp(key, "resource_buffer_fill") == 0) {
            setting = &result.resource_buffer_fill;
            seen = &seen_resource_buffer_fill;
        } else if (std::strcmp(key, "resource_fast_decompression") == 0) {
            setting = &result.resource_fast_decompression;
            seen = &seen_resource_fast_decompression;
        } else if (std::strcmp(key, "skip_unused_texture_decompression") == 0) {
            setting = &result.skip_unused_texture_decompression;
            seen = &seen_skip_unused_texture_decompression;
        } else if (std::strcmp(key, "lua_bytecode_cache") == 0) {
            setting = &result.lua_bytecode_cache;
            seen = &seen_lua_bytecode_cache;
        } else if (std::strcmp(key, "startup_skip_frontend") == 0) {
            setting = &result.startup_skip_frontend;
            seen = &seen_startup_skip_frontend;
        } else if (std::strcmp(key, "startup_skip_mod_scripts") == 0) {
            setting = &result.startup_skip_mod_scripts;
            seen = &seen_startup_skip_mod_scripts;
        } else if (std::strcmp(key, "mod_loading_optimizations") == 0) {
            setting = &result.mod_loading_optimizations;
            seen = &seen_mod_loading_optimizations;
        } else if (std::strcmp(key, "path_lookup_cache") == 0) {
            setting = &result.path_lookup_cache;
            seen = &seen_path_lookup_cache;
        } else if (std::strcmp(key, "shared_resource_path_cache") == 0) {
            setting = &result.shared_resource_path_cache;
            seen = &seen_shared_resource_path_cache;
        }
        if (setting == nullptr || *seen || !parse_bool(value, *setting)) {
            valid = false;
            break;
        }
        *seen = true;
        if (setting == &retired_value)
            std::fprintf(stderr, "[fl_server_patch] config: %s was removed; ignoring retired key\n", key);
    }
    if (std::ferror(file)) {
        valid = false;
    }
    if (std::fclose(file) != 0) {
        valid = false;
    }
    if (!valid) {
        std::fprintf(stderr, "[fl_server_patch] skipped: invalid/unreadable config %s at line %u "
                     "(expected unique known settings; max 1022 characters per line)\n",
                     path, line_number);
        return false;
    }
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] loaded config: %s\n", path);
    return true;
}

} // namespace

bool load_config(Config& result)
{
    Config config{};
    const char* override_value = std::getenv("FL_SERVER_PATCH_ENABLED");
    bool override_enabled = true;
    if (override_value != nullptr) {
        if (!parse_bool(override_value, override_enabled)) {
            std::fprintf(stderr, "[fl_server_patch] skipped: FL_SERVER_PATCH_ENABLED must be true/false or 1/0\n");
            return false;
        }
        if (!override_enabled) {
            config.enabled = false;
            result = config;
            FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] disabled by FL_SERVER_PATCH_ENABLED\n");
            return true;
        }
    }

    char default_config[PATH_MAX];
    const char* path = std::getenv("FL_SERVER_PATCH_CONFIG");
    const bool explicitly_selected = path != nullptr;
    if (explicitly_selected) {
        if (path[0] != '/') {
            std::fprintf(stderr, "[fl_server_patch] skipped: FL_SERVER_PATCH_CONFIG must be an absolute path\n");
            return false;
        }
    } else {
        if (!default_path(default_config)) {
            return false;
        }
        path = default_config;
    }
    if (!read_file(path, explicitly_selected, config)) {
        return false;
    }
    if (override_value != nullptr) {
        config.enabled = override_enabled;
    }
    // Resolve the CPU plan beside the selected main config, never against cwd.
    if (config.cpu_affinity_config[0] != '/') {
        const char* separator = std::strrchr(path, '/');
        char resolved[PATH_MAX];
        const int length = separator == nullptr ? -1 : std::snprintf(
            resolved, sizeof(resolved), "%.*s/%s", static_cast<int>(separator - path),
            path, config.cpu_affinity_config);
        if (length < 0 || static_cast<std::size_t>(length) >= sizeof(resolved)) {
            std::fprintf(stderr, "[fl_server_patch] skipped: CPU config path too long\n");
            return false;
        }
        std::strcpy(config.cpu_affinity_config, resolved);
    }
    result = std::move(config);
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: stagger_mob_wake=%s skip_brain_debug_snapshot=%s "
        "inventory_empty_armor_opt=%s fan_angle_cache=%s locomotor_update_opt=%s lua_query_throttle=%s "
        "lua_query_tags=%s lua_platform_lookup=%s\n",
        config.stagger_mob_wake ? "true" : "false",
        config.skip_brain_debug_snapshot ? "true" : "false",
        config.inventory_empty_armor_opt ? "true" : "false",
        config.fan_angle_cache ? "true" : "false",
        config.locomotor_update_opt ? "true" : "false",
        config.lua_query_throttle ? "true" : "false",
        config.lua_query_tags ? "true" : "false",
        config.lua_platform_lookup ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: raknet_reuse_socket_wrapper=%s\n",
                       config.raknet_reuse_socket_wrapper ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] config: memory_lock=%s\n",
                 config.memory_lock ? "true":"false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: suppress_mod_refused_path_log=%s "
                 "suppress_minimap_addatlas_log=%s suppress_undefined_prefab_log=%s rpc_sender_diagnostics=%s\n",
                 config.suppress_mod_refused_path_log ? "true" : "false",
                 config.suppress_minimap_addatlas_log ? "true" : "false",
                 config.suppress_undefined_prefab_log ? "true" : "false",
                 config.rpc_sender_diagnostics ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: enabled=%s shard_rpc_optimization=%s "
                 "migration_arrival_save_protection=%s "
                 "sync_cache_client_lookup=%s sync_batch_visibility_erase=%s sync_batch_visibility_insert=%s sync_skip_clean=%s find_entities_refactor=%s "
                 "find_entity_by=%s animation_decompression_cache=%s po_cache=%s\n",
                 config.enabled ? "true" : "false",
                 config.shard_rpc_optimization ? "true" : "false",
                 config.migration_arrival_save_protection ? "true" : "false",
                 config.sync_cache_client_lookup ? "true" : "false",
                 config.sync_batch_visibility_erase ? "true" : "false",
                 config.sync_batch_visibility_insert ? "true" : "false",
                 config.sync_skip_clean ? "true" : "false",
                 config.find_entities_refactor ? "true" : "false",
                 config.find_entity_by ? "true" : "false",
                 config.animation_decompression_cache ? "true" : "false",
                 config.po_cache ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: resource_buffer_fill=%s\n", config.resource_buffer_fill ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: resource_fast_decompression=%s\n", config.resource_fast_decompression ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: skip_unused_texture_decompression=%s\n", config.skip_unused_texture_decompression ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: lua_bytecode_cache=%s\n", config.lua_bytecode_cache ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: startup_skip_frontend=%s\n", config.startup_skip_frontend ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: startup_skip_mod_scripts=%s\n", config.startup_skip_mod_scripts ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: mod_loading_optimizations=%s\n", config.mod_loading_optimizations ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: path_lookup_cache=%s\n", config.path_lookup_cache ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: shared_resource_path_cache=%s\n", config.shared_resource_path_cache ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: cache_coordination=%s cache_wait_seconds=%u cache_election_wait_seconds=%u cache_manager_shard=%s\n",
                 config.cache_coordination ? "true" : "false",config.cache_wait_seconds,
                 config.cache_election_wait_seconds,
                 *config.cache_manager_shard ? config.cache_manager_shard : "(auto)");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: animation_parsed_snapshot=%s\n",
                 config.animation_parsed_snapshot ? "true" : "false");
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] config: animation_numa_replicas=%s\n",
                 config.animation_numa_replicas ? "true" : "false");
    return true;
}

} // namespace fl_server_patch
