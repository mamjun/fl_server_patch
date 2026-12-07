#include "diagnostics.hpp"
#include "sync_patch.hpp"
#include "sync_detail.hpp"
#include "sleepers.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {

void jump(unsigned char* output, std::uintptr_t destination)
{
    constexpr unsigned char opcode[] = {0xff,0x25,0,0,0,0};
    std::memcpy(output, opcode, sizeof(opcode));
    std::memcpy(output + sizeof(opcode), &destination, sizeof(destination));
}

void error(const char* operation)
{
    const int value = errno;
    std::fprintf(stderr, "[fl_server_patch] sync-query-v1 %s failed: %s\n", operation, std::strerror(value));
}

bool install(const dst::Image& image, const sync_detail::Targets& targets, const Config& config)
{
    constexpr unsigned char endbr[] = {0xf3,0x0f,0x1e,0xfa};
    // Complete non-PC-relative instructions after ENDBR64, checked by the Query profile.
    constexpr std::size_t displaced = 14;
    constexpr std::size_t trampoline_size = sizeof(endbr) + displaced + 1 + 14;
    const auto page_query = sysconf(_SC_PAGESIZE);
    if (page_query <= 0 || static_cast<std::size_t>(page_query) < trampoline_size) {
        std::fprintf(stderr, "[fl_server_patch] sync-query-v1 skipped: invalid page size\n");
        return false;
    }
    const auto page_size = static_cast<std::size_t>(page_query);
    const auto entry = targets.get(sync_detail::Symbol::query);
    const auto patch_at = entry + sizeof(endbr);
    const auto first_page = patch_at - patch_at % page_size;
    const auto last_byte = patch_at + displaced - 1;
    const auto span = last_byte - last_byte % page_size - first_page + page_size;
    if (first_page < image.base || !dst::mapped(image, first_page - image.base, span, PF_R | PF_X, PF_W)) {
        std::fprintf(stderr, "[fl_server_patch] sync-query-v1 skipped: invalid patch page\n");
        return false;
    }
    auto* trampoline = static_cast<unsigned char*>(
        mmap(nullptr, page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (trampoline == MAP_FAILED) {
        error("allocate trampoline");
        return false;
    }
    std::memcpy(trampoline, endbr, sizeof(endbr));
    std::memcpy(trampoline + sizeof(endbr), reinterpret_cast<const void*>(patch_at), displaced);
    auto* tail = trampoline + sizeof(endbr) + displaced;
    tail[0] = 0x3e; // NOTRACK: continuation is inside the original function.
    jump(tail + 1, patch_at + displaced);
    __builtin___clear_cache(reinterpret_cast<char*>(trampoline), reinterpret_cast<char*>(trampoline + trampoline_size));
    if (mprotect(trampoline, page_size, PROT_READ | PROT_EXEC) != 0) {
        error("seal trampoline");
        munmap(trampoline, page_size);
        return false;
    }
    if (mprotect(reinterpret_cast<void*>(first_page), span, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        error("make entry writable");
        munmap(trampoline, page_size);
        return false;
    }
    sync_detail::configure(targets, reinterpret_cast<sync_detail::Query>(trampoline),
                           config.sync_cache_client_lookup, config.sync_batch_visibility_erase,
                           config.sync_batch_visibility_insert);
    unsigned char replacement[displaced];
    jump(replacement, reinterpret_cast<std::uintptr_t>(&sync_detail::query));
    std::memcpy(reinterpret_cast<void*>(patch_at), replacement, displaced);
    __builtin___clear_cache(reinterpret_cast<char*>(patch_at), reinterpret_cast<char*>(patch_at + displaced));
    if (mprotect(reinterpret_cast<void*>(first_page), span, PROT_READ | PROT_EXEC) != 0) {
        error("restore entry protection; aborting startup");
        _exit(EXIT_FAILURE);
    }
    return true; // Trampoline retained until exit; the library is NODELETE.
}

} // namespace

void install_sync_patch(const dst::Image& image, const Config& config)
{
    const bool query_enabled = config.sync_cache_client_lookup || config.sync_batch_visibility_erase
        || config.sync_batch_visibility_insert;
    sync_detail::SearchRoots roots{};
    if (!sync_detail::startup_roots(image, query_enabled || config.sleep_candidate_batch,
                                    config.sleep_awake_index, config.sleep_candidate_batch, roots)) {
        std::fprintf(stderr, "[fl_server_patch] sync/sleep skipped: manager search results unavailable\n");
        return;
    }
    if (!query_enabled && !config.sleep_candidate_batch) {
        if (config.sleep_awake_index) sleepers::install(image, roots, true, nullptr);
        return;
    }
    sync_detail::Targets targets{};
    if (!sync_detail::locate(image, roots, targets)) {
        if (config.sleep_awake_index) sleepers::install(image, roots, true, nullptr);
        return;
    }
    if (sync_detail::read<std::uintptr_t>(targets.get(sync_detail::Symbol::manager_slot)) != 0) {
        std::fprintf(stderr, "[fl_server_patch] sync/sleep optimizations skipped: startup loading required\n");
        return;
    }
    if (config.sleep_candidate_batch) sync_detail::configure_map_api(targets);
    if (config.sleep_awake_index || config.sleep_candidate_batch)
        sleepers::install(image, roots, config.sleep_awake_index, config.sleep_candidate_batch ? &targets : nullptr);
    if (!query_enabled) return;
    if (install(image, targets, config)) {
        fl_server_patch::log_install("[fl_server_patch] installed sync-query-v1: sync_cache_client_lookup=%s sync_batch_visibility_erase=%s sync_batch_visibility_insert=%s\n",
                     config.sync_cache_client_lookup ? "true" : "false",
                     config.sync_batch_visibility_erase ? "true" : "false",
                     config.sync_batch_visibility_insert ? "true" : "false");
    } else {
        std::fprintf(stderr, "[fl_server_patch] sync-query-v1 skipped: installation failed before modifying entry\n");
    }
}

} // namespace fl_server_patch
