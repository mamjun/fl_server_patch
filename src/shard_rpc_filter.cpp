#include "diagnostics.hpp"
#include "patch_config.hpp"
#include "rpc_locator.hpp"
#include "patch_locator.hpp"
#include "rpc_signatures.hpp"
#include "sync_patch.hpp"
#include "sync_clean_patch.hpp"
#include "sync_search.hpp"
#include "netvar_dirty.hpp"
#include "find_entities.hpp"
#include "find_entity_by.hpp"
#include "animation_cache.hpp"
#include "startup_resources.hpp"
#include "cache_coordinator.hpp"
#include "native_path_cache.hpp"
#include "refused_path_log.hpp"
#include "rpc_sender_details.hpp"
#include "frame_idle_gc.hpp"
#include "memory_lock.hpp"
#include "cpu_affinity.hpp"
#include "migration_direct.hpp"
#include "migration_arrival_save.hpp"
#include "klei_http_proxy.hpp"
#include "steam_cm.hpp"
#include "workshop_download.hpp"
#include "queryserver_patch.hpp"
#include "raknet_wrapper.hpp"
#include "shard_rpc_routing.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <elf.h>
#include <link.h>
#include <optional>
#include <sys/mman.h>
#include <unistd.h>

#if !defined(__linux__) || !defined(__x86_64__)
#error This module requires Linux x86-64.
#endif

namespace {

namespace profile = dst::signatures;

// SysV AMD64: wrapper in RDI, slot in ESI, BitStream* in RDX.
// Preserve RAX from whichever original entry is called. No C++ layout is assumed.
using Dispatch = std::uintptr_t (*)(void*, std::int32_t, void*);
Dispatch original_dispatch = nullptr;
Dispatch local_dispatch = nullptr;
const void* network_manager_slot = nullptr;

std::size_t is_server_offset = 0;

std::uintptr_t filter_dispatch(void* wrapper, std::int32_t slot, void* bitstream)
{
    if (slot == 4 || slot == 5) {
        const unsigned char* manager = nullptr;
        std::memcpy(&manager, network_manager_slot, sizeof(manager));
        if (manager != nullptr && manager[is_server_offset] != 0) {
            // The original helper keeps invokeLocal=true, target filtering, and Lua queuing.
            // It does not call the hooked broadcast wrapper, so no recursion guard is needed.
            return local_dispatch(wrapper, slot, bitstream);
        }
    }
    return original_dispatch(wrapper, slot, bitstream);
}

// jmp qword ptr [rip+0], followed by its 64-bit destination. No register clobber.
void write_jump(unsigned char* output, std::uintptr_t target)
{
    constexpr unsigned char instruction[] = {0xff, 0x25, 0, 0, 0, 0};
    std::memcpy(output, instruction, sizeof(instruction));
    std::memcpy(output + sizeof(instruction), &target, sizeof(target));
}

void report_errno(const char* operation)
{
    const int error = errno;
    std::fprintf(stderr, "[fl_server_patch] %s failed: %s\n", operation, std::strerror(error));
}

bool install(const dst::Image& image, const dst::RpcTargets& targets)
{
    constexpr auto relocated_size = sizeof(profile::kRelocatablePrologue);
    constexpr auto jump_size = std::size_t{14};
    // ENDBR64 + known prologue + NOTRACK absolute jump back to the original body.
    constexpr auto trampoline_size = sizeof(profile::kEndbr64) + relocated_size + 1 + jump_size;
    static_assert(relocated_size >= jump_size);

    const long page_query = sysconf(_SC_PAGESIZE);
    if (page_query <= 0 || static_cast<std::size_t>(page_query) < trampoline_size) {
        std::fprintf(stderr, "[fl_server_patch] skipped: invalid page size\n");
        return false;
    }
    const auto page_size = static_cast<std::size_t>(page_query);
    auto* trampoline = static_cast<unsigned char*>(
        mmap(nullptr, page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (trampoline == MAP_FAILED) {
        report_errno("allocate trampoline");
        return false;
    }

    const auto entry = reinterpret_cast<std::uintptr_t>(targets.broadcast);
    const auto patch_address = entry + profile::kPatchOffset;
    std::memcpy(trampoline, profile::kEndbr64, sizeof(profile::kEndbr64));
    std::memcpy(trampoline + sizeof(profile::kEndbr64),
                profile::kRelocatablePrologue, relocated_size);
    auto* jump_back = trampoline + sizeof(profile::kEndbr64) + relocated_size;
    // The destination is inside the original function, without ENDBR64. The 0x3e
    // NOTRACK prefix suppresses IBT for this one jump; calls/returns remain balanced.
    jump_back[0] = 0x3e;
    write_jump(jump_back + 1, patch_address + relocated_size);
    __builtin___clear_cache(reinterpret_cast<char*>(trampoline),
                            reinterpret_cast<char*>(trampoline + trampoline_size));
    if (mprotect(trampoline, page_size, PROT_READ | PROT_EXEC) != 0) {
        report_errno("seal trampoline");
        munmap(trampoline, page_size);
        return false;
    }

    unsigned char patch[relocated_size];
    std::memset(patch, 0x90, sizeof(patch));
    write_jump(patch, reinterpret_cast<std::uintptr_t>(&filter_dispatch));

    const auto first_page = patch_address - patch_address % page_size;
    const auto last_byte = patch_address + sizeof(patch) - 1;
    const auto last_page = last_byte - last_byte % page_size;
    const auto span = last_page - first_page + page_size;
    // The current target segment is RX. Refuse profiles requiring different protection.
    if (!dst::mapped(image, first_page - image.base, span, PF_R | PF_X, PF_W)) {
        std::fprintf(stderr, "[fl_server_patch] skipped: patch page outside executable segment\n");
        munmap(trampoline, page_size);
        return false;
    }
    if (mprotect(reinterpret_cast<void*>(first_page), span,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        report_errno("make entry writable");
        munmap(trampoline, page_size);
        return false;
    }

    original_dispatch = reinterpret_cast<Dispatch>(trampoline);
    local_dispatch = reinterpret_cast<Dispatch>(targets.local_dispatch);
    network_manager_slot = targets.network_manager_slot;
    is_server_offset = targets.is_server_offset;
    // Startup only: the game has not initialized its network manager or started RPC processing.
    // Keep the original ENDBR64 at entry and move only the verified complete instructions.
    std::memcpy(reinterpret_cast<void*>(patch_address), patch, sizeof(patch));
    __builtin___clear_cache(reinterpret_cast<char*>(patch_address),
                            reinterpret_cast<char*>(patch_address + sizeof(patch)));
    if (mprotect(reinterpret_cast<void*>(first_page), span, PROT_READ | PROT_EXEC) != 0) {
        report_errno("restore entry protection; aborting startup");
        // Do not continue with an uncertain installation or free an active trampoline.
        _exit(EXIT_FAILURE);
    }
    // Retain the trampoline until process exit. The library is linked with -z nodelete.
    return true;
}

__attribute__((constructor)) void initialize()
{
    fl_server_patch::open_install_log();
    fl_server_patch::Config config{};
    if (!fl_server_patch::load_config(config)) {
        return;
    }
    if (!config.enabled) {
        FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] disabled by master switch\n");
        return;
    }
    // Placement and preferred NUMA node precede expensive allocations/page locking.
    fl_server_patch::initialize_cpu_affinity(config);
    fl_server_patch::initialize_memory_lock(config.memory_lock);
    // Publish the Master/local manager's presence before expensive hook scans.
    namespace coord = fl_server_patch::cache_coordinator;
    using dst::locator::ScanMode;
    coord::prepare(config);
    if (coord::needs_scan()) coord::wait_for(coord::Stage::scan);
    else coord::wait_for_owner();
    const auto image = dst::main_image();
    const auto mode = !coord::enabled() ? ScanMode::independent :
                      coord::is_manager() ? ScanMode::manager : ScanMode::reader;
    std::optional<dst::locator::CacheSession> locator_cache(std::in_place, image, mode);
    bool shared_scan_loaded = false;
    if (mode != ScanMode::independent) {
        const int dir = coord::snapshot_directory();
        std::uintptr_t raknet_slot = 0;
        if (mode == ScanMode::manager) {
            dst::locator::prescan_patterns(image);
            raknet_slot = fl_server_patch::prescan_raknet(image);
            fl_server_patch::sync_detail::prescan_sync_roots(image);
            if (locator_cache->publish(dir, raknet_slot)) coord::complete(coord::Stage::scan);
            else coord::skip_stage(coord::Stage::scan, "cannot publish native scan results");
        } else if (coord::needs_scan() && coord::scan_available()
            && locator_cache->consume(dir, raknet_slot)) {
            shared_scan_loaded = true;
            (void)fl_server_patch::sync_detail::load_sync_roots(image);
        } else if (coord::needs_scan()) {
            std::fprintf(stderr, "[fl_server_patch] native scan results unavailable; dependent hooks skipped\n");
        }
        fl_server_patch::set_raknet_scan_result(raknet_slot);
    }
    // Only the mandatory Workshop guard may scan locally when a reader starts
    // before the snapshot exists. All later optional hooks keep reader mode.
    if (config.workshop_download_guard && mode == ScanMode::reader && !shared_scan_loaded)
        locator_cache.reset();
    fl_server_patch::workshop_download::install(image, config);
    if (!locator_cache) locator_cache.emplace(image, mode);
    if (config.frame_idle_gc) fl_server_patch::install_frame_idle_gc(image);
    fl_server_patch::install_raknet_wrapper_reuse(image, config);
    fl_server_patch::install_shard_rpc_target_routing(image, config);
    fl_server_patch::enable_steam_cm_cache_first(config.steam_cm_cache_first,
                                               config.steam_cm_preferred_region);
    fl_server_patch::install_klei_http_proxy(image, config);
    if (config.url_whitelist_unrestricted)
        fl_server_patch::install_url_whitelist_unrestricted(image);
    if (config.suppress_invalid_rpc_sender_log || config.rpc_sender_diagnostics)
        fl_server_patch::rpc_sender_details::prepare(image, config.suppress_invalid_rpc_sender_log);
    if (config.suppress_invalid_rpc_sender_log)
        fl_server_patch::rpc_sender_details::install(image);
    // Inspect the pristine shared loaders before any resource call is redirected.
    fl_server_patch::startup_resources::prepare(image, config);
    fl_server_patch::install_animation_cache(image, config);
    fl_server_patch::startup_resources::install_texture_skip(image);
    // Resolve native loader shapes before the bytecode call is changed inside
    // install_find_entity_by; patch the independent open/close calls afterward.
    fl_server_patch::native_path_cache::prepare(image, config);
    fl_server_patch::install_find_entity_by(image, config);
    fl_server_patch::native_path_cache::install();
    fl_server_patch::cache_coordinator::complete(fl_server_patch::cache_coordinator::Stage::cache_hooks);
    fl_server_patch::install_find_entities_patch(image, config);
    // Independent feature family: ShardRPC can be disabled or fail its signature
    // checks without suppressing the explicitly enabled sync optimizations.
    fl_server_patch::install_sync_patch(image, config);
    fl_server_patch::install_sync_skip_clean(image, config);
    fl_server_patch::install_netvar_dirty_index(image, config);
    fl_server_patch::install_migration_direct(image, config);
    fl_server_patch::install_migration_arrival_save(image, config);
    if (config.suppress_mod_refused_path_log)
        fl_server_patch::install_refused_path_log_suppression(image);
    if (config.suppress_minimap_addatlas_log)
        fl_server_patch::install_minimap_atlas_log_suppression(image);
    if (config.suppress_undefined_prefab_log)
        fl_server_patch::install_undefined_prefab_log_suppression(image);
    fl_server_patch::cache_coordinator::complete(fl_server_patch::cache_coordinator::Stage::hooks);
    if (!config.shard_rpc_optimization) {
        FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] shard_rpc_optimization disabled\n");
        return;
    }
    dst::RpcTargets targets{};
    if (!dst::locate_rpc_targets(image, targets)) {
        return;
    }

    void* manager = nullptr;
    std::memcpy(&manager, targets.network_manager_slot, sizeof(manager));
    if (manager != nullptr) {
        std::fprintf(stderr, "[fl_server_patch] skipped: network manager already initialized; use LD_PRELOAD at startup\n");
        return;
    }
    if (install(image, targets)) {
        fl_server_patch::log_install("[fl_server_patch] installed rpc4-v1: slots 4/5 local dispatch retained, peer broadcast disabled\n");
    } else {
        std::fprintf(stderr, "[fl_server_patch] skipped: installation failed before modifying the entry\n");
    }
}

} // namespace
