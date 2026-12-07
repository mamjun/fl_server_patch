#include "patch_locator.hpp"
#include "refused_path_log.hpp"
#include "refused_path_log_profile.hpp"
#include "diagnostics.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {
using Address = std::uintptr_t;
namespace profile = refused_path_profile;
constexpr char message[] = "[Mods] refused path %s";
constexpr std::size_t call_offset = 34;
static_assert(sizeof(profile::log_pattern) / sizeof(*profile::log_pattern) == call_offset + 5);

constexpr char atlas_message[] = "MiniMapComponent::AddAtlas( %s )";
constexpr std::size_t atlas_call_offset = 69;
static_assert(sizeof(profile::atlas_log_pattern) / sizeof(*profile::atlas_log_pattern)
              == atlas_call_offset + 17);

constexpr char undefined_prefab_message[] = "Could not preload undefined prefab (%s)";
constexpr std::size_t undefined_prefab_call_offset = 33;
static_assert(sizeof(profile::undefined_prefab_log_pattern) / sizeof(*profile::undefined_prefab_log_pattern)
              == undefined_prefab_call_offset + 30);

struct Site { Address call = 0; unsigned char original[5]{}; };

Address relative_target(Address at, std::size_t displacement, std::size_t next)
{
    std::int32_t delta;
    std::memcpy(&delta, reinterpret_cast<const void*>(at + displacement), sizeof(delta));
    return static_cast<Address>(static_cast<std::intptr_t>(at + next) + delta);
}

bool mapped_address(const dst::Image& image, Address at, std::size_t size, ElfW(Word) flags)
{
    return at >= image.base && dst::mapped(image, at - image.base, size, flags, PF_W);
}

void skip(const char* family, const char* reason)
{
    std::fprintf(stderr, "[fl_server_patch] %s skipped: %s\n", family, reason);
}

bool locate(const dst::Image& image, Site (&sites)[2])
{
    const auto& pattern = dst::locator::prepare(profile::log_pattern);

    constexpr auto pattern_size = sizeof(profile::log_pattern) / sizeof(*profile::log_pattern);
    std::size_t count = 0;
    Address logger = 0, logger_slot = 0;
    for (const auto at : pattern.scan(image, 5)) {
        const auto* bytes = reinterpret_cast<const unsigned char*>(at);
        if (!dst::locator::references_string(image, at, pattern, 19, 23, message)) continue;
        if (count == 2) return false;
        const auto target = relative_target(at, call_offset + 1, call_offset + 5);
        const auto slot = relative_target(at, 3, 7);
        if (!mapped_address(image, target, 4, PF_R | PF_X) || slot < image.base
            || !dst::mapped(image, slot - image.base, sizeof(void*), PF_R)
            || std::memcmp(reinterpret_cast<const void*>(target), "\xf3\x0f\x1e\xfa", 4)) return false;
        if (count && (target != logger || slot != logger_slot)) return false;
        // Both branches ignore the logger return and jump back to cleanup.
        const auto jump = at + pattern_size;
        Address cleanup = 0;
        if (bytes[pattern_size] == 0xeb)
            cleanup = static_cast<Address>(static_cast<std::intptr_t>(jump + 2)
                + static_cast<std::int8_t>(bytes[pattern_size + 1]));
        else if (bytes[pattern_size] == 0xe9)
            cleanup = relative_target(jump, 1, 5);
        if (cleanup >= at || !mapped_address(image, cleanup, 4, PF_R | PF_X)) return false;
        logger = target;
        logger_slot = slot;
        sites[count].call = at + call_offset;
        std::memcpy(sites[count].original, bytes + call_offset, 5);
        ++count;
    }
    return count == 2;
}

bool locate_atlas(const dst::Image& image, Site& site)
{
    const auto& pattern = dst::locator::prepare(profile::atlas_log_pattern);
    constexpr auto size = sizeof(profile::atlas_log_pattern) / sizeof(*profile::atlas_log_pattern);
    for (const auto at : pattern.scan(image)) {
        const auto* bytes = reinterpret_cast<const unsigned char*>(at);
        if (!dst::locator::references_string(image, at, pattern, 17, 21, atlas_message)) continue;
        if (site.call) return false;
        const auto logger = relative_target(at, atlas_call_offset + 1, atlas_call_offset + 5);
        const auto slot = relative_target(at, 59, 63);
        if (!mapped_address(image, logger, 4, PF_R | PF_X) || slot < image.base
            || !dst::mapped(image, slot - image.base, sizeof(void*), PF_R)
            || std::memcmp(reinterpret_cast<const void*>(logger), "\xf3\x0f\x1e\xfa", 4)) return false;
        const auto branch = static_cast<Address>(static_cast<std::intptr_t>(at + size)
            + static_cast<std::int8_t>(bytes[size - 1]));
        if (branch < at + size || !mapped_address(image, branch, 4, PF_R | PF_X)) return false;
        site.call = at + atlas_call_offset;
        std::memcpy(site.original, bytes + atlas_call_offset, 5);
    }
    return site.call != 0;
}

bool locate_undefined_prefab(const dst::Image& image, Site& site)
{
    const auto& pattern = dst::locator::prepare(profile::undefined_prefab_log_pattern);
    constexpr auto size = sizeof(profile::undefined_prefab_log_pattern)
        / sizeof(*profile::undefined_prefab_log_pattern);
    for (const auto at : pattern.scan(image)) {
        const auto* bytes = reinterpret_cast<const unsigned char*>(at);
        if (!dst::locator::references_string(image, at, pattern, 18, 22, undefined_prefab_message)) continue;
        if (site.call) return false;
        const auto logger = relative_target(at, undefined_prefab_call_offset + 1,
                                             undefined_prefab_call_offset + 5);
        const auto slot = relative_target(at, 3, 7);
        if (!mapped_address(image, logger, 4, PF_R | PF_X) || slot < image.base
            || !dst::mapped(image, slot - image.base, sizeof(void*), PF_R)
            || std::memcmp(reinterpret_cast<const void*>(logger), "\xf3\x0f\x1e\xfa", 4)) return false;
        const auto stack_failure = static_cast<Address>(static_cast<std::intptr_t>(at + 54)
            + static_cast<std::int8_t>(bytes[53]));
        if (stack_failure < at + size || !mapped_address(image, stack_failure, 5, PF_R | PF_X)) return false;
        site.call = at + undefined_prefab_call_offset;
        std::memcpy(site.original, bytes + undefined_prefab_call_offset, 5);
    }
    return site.call != 0;
}

void restore_pages(const Address* pages, std::size_t count, std::size_t page_size, const char* family)
{
    for (std::size_t i = 0; i < count; ++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]), page_size, PROT_READ | PROT_EXEC) != 0) {
            std::fprintf(stderr, "[fl_server_patch] %s cannot restore RX; aborting startup\n", family);
            _exit(EXIT_FAILURE);
        }
    }
}

void suppress_calls(const dst::Image& image, const Site* sites, std::size_t site_count, const char* family)
{
    const long page_query = sysconf(_SC_PAGESIZE);
    if (page_query <= 0) { skip(family, "invalid page size"); return; }
    const auto page_size = static_cast<std::size_t>(page_query);
    Address pages[4]{};
    std::size_t count = 0;
    for (std::size_t s = 0; s < site_count; ++s) {
        const auto call = sites[s].call;
        const auto first = call - call % page_size;
        const auto last = (call + 4) - (call + 4) % page_size;
        for (auto page = first;; page += page_size) {
            if (!mapped_address(image, page, page_size, PF_R | PF_X)) { skip(family, "call page outside RX segment"); return; }
            bool seen = false;
            for (std::size_t i = 0; i < count; ++i) seen = seen || pages[i] == page;
            if (!seen) pages[count++] = page;
            if (page == last) break;
        }
    }
    std::size_t writable = 0;
    for (; writable < count; ++writable)
        if (mprotect(reinterpret_cast<void*>(pages[writable]), page_size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) break;
    if (writable != count) {
        restore_pages(pages, writable, page_size, family);
        skip(family, "cannot make call pages writable"); return;
    }
    // Validate every original call before changing any one in this family.
    for (std::size_t s = 0; s < site_count; ++s) {
        if (std::memcmp(reinterpret_cast<const void*>(sites[s].call), sites[s].original, 5)) {
            restore_pages(pages, count, page_size, family);
            skip(family, "log call modified by another patch"); return;
        }
    }
    for (std::size_t s = 0; s < site_count; ++s) {
        auto* call = reinterpret_cast<unsigned char*>(sites[s].call);
        std::memset(call, 0x90, 5);
        __builtin___clear_cache(reinterpret_cast<char*>(call), reinterpret_cast<char*>(call + 5));
    }
    restore_pages(pages, count, page_size, family);
    fl_server_patch::log_install("[fl_server_patch] %s installed: %zu log calls suppressed\n", family, site_count);
}
}

void install_refused_path_log_suppression(const dst::Image& image)
{
    constexpr char family[] = "refused-path-log-v1";
    Site sites[2]{};
    if (!locate(image, sites)) { skip(family, "exact message/callsite signatures unavailable or ambiguous"); return; }
    suppress_calls(image, sites, 2, family);
}

void install_minimap_atlas_log_suppression(const dst::Image& image)
{
    constexpr char family[] = "minimap-atlas-log-v1";
    Site site{};
    if (!locate_atlas(image, site)) { skip(family, "exact message/callsite signatures unavailable or ambiguous"); return; }
    suppress_calls(image, &site, 1, family);
}

void install_undefined_prefab_log_suppression(const dst::Image& image)
{
    constexpr char family[] = "undefined-prefab-log-v1";
    Site site{};
    if (!locate_undefined_prefab(image, site)) { skip(family, "exact message/callsite signatures unavailable or ambiguous"); return; }
    suppress_calls(image, &site, 1, family);
}
}
