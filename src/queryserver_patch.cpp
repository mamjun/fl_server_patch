#include "diagnostics.hpp"
#include "patch_locator.hpp"
#include "queryserver_patch.hpp"
#include "queryserver_profile.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {
using Address = std::uintptr_t;

void skip(const char* reason)
{
    std::fprintf(stderr, "[fl_server_patch] url-whitelist-unrestricted-v2 skipped: %s\n", reason);
}

Address relative(Address at, std::size_t displacement, std::size_t next)
{
    std::int32_t delta;
    std::memcpy(&delta, reinterpret_cast<const void*>(at + displacement), sizeof(delta));
    return static_cast<Address>(static_cast<std::intptr_t>(at + next) + delta);
}

bool executable(const dst::Image& image, Address at, std::size_t size)
{
    return at >= image.base && dst::mapped(image, at - image.base, size, PF_R | PF_X, PF_W);
}

Address locate(const dst::Image& image)
{
    const auto found = dst::locator::unique(image, dst::locator::prepare(queryserver_profile::entry.bytes));
    return found ? relative(found + queryserver_profile::validator_call, 1, 5) : 0;
}

void restore_pages(const Address* pages, std::size_t count, std::size_t size)
{
    for (std::size_t i = 0; i < count; ++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]), size, PROT_READ | PROT_EXEC) != 0) {
            std::fprintf(stderr, "[fl_server_patch] url-whitelist-unrestricted-v2 cannot restore RX; aborting startup\n");
            _exit(EXIT_FAILURE);
        }
    }
}
}

void install_url_whitelist_unrestricted(const dst::Image& image)
{
    const auto validator = locate(image);
    if (!validator) { skip("QueryServer signature missing or ambiguous"); return; }
    // Retain ENDBR64 for every caller; replace six complete prologue bytes.
    const auto patch = validator + queryserver_profile::validator_patch_offset;
    constexpr unsigned char accept[] = {0xb8,0x01,0x00,0x00,0x00,0xc3}; // mov eax,1; ret
    const long page_query = sysconf(_SC_PAGESIZE);
    if (page_query <= 0) { skip("invalid page size"); return; }
    const auto page_size = static_cast<std::size_t>(page_query);
    const auto first = patch - patch % page_size;
    const auto last = (patch + sizeof(accept) - 1) - (patch + sizeof(accept) - 1) % page_size;
    const Address pages[] = {first, last};
    const std::size_t count = first == last ? 1 : 2;
    for (std::size_t i = 0; i < count; ++i)
        if (!executable(image, pages[i], page_size)) { skip("validator page outside RX segment"); return; }
    std::size_t writable = 0;
    for (; writable < count; ++writable)
        if (mprotect(reinterpret_cast<void*>(pages[writable]), page_size,
                     PROT_READ | PROT_WRITE | PROT_EXEC) != 0) break;
    if (writable != count) {
        restore_pages(pages, writable, page_size);
        skip("cannot make validator pages writable"); return;
    }
    // All callers now get true before any native stack/register saves run.
    // No caller, request queue, argument parser or callback is rewritten.
    std::memcpy(reinterpret_cast<void*>(patch), accept, sizeof(accept));
    __builtin___clear_cache(reinterpret_cast<char*>(patch), reinterpret_cast<char*>(patch + sizeof(accept)));
    restore_pages(pages, count, page_size);
    fl_server_patch::log_install("[fl_server_patch] url-whitelist-unrestricted-v2 installed: "
                 "shared URL validator returns true\n");
}
}
