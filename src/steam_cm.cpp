#include "diagnostics.hpp"
#include "steam_cm.hpp"
#include "steam_cm_directory.hpp"
#include "cache_coordinator.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <mutex>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {
using Byte = unsigned char;
using Address = std::uintptr_t;
using Query = bool (*)(Byte*, int);
using Log = void (*)(Byte*, void*);
struct Endpoint {
    void* type;
    const char* host;
    const char* dc;
    double load;
    float ping = -1, previous_ping = -1;
    Byte metrics[24];
};
static_assert(sizeof(Endpoint) == 64);
struct Candidates {
    Endpoint* entries;
    int capacity, grow, count;
};
using Select = bool (*)(void*, Byte*, int, Candidates*, int);
Query query;
Select select_host;
Log connection_log;
bool enabled;
SteamCmRegion preferred_region;
std::vector<cm_directory::Node> preferred_nodes;
using Grow = void (*)(Candidates*, int);
using Assign = void (*)(const char**, const char*);
Grow grow_candidates;
Assign assign_string;
void* endpoint_type;
bool refresh_started;
// One dedicated login per process. Only the associated CM may advance its stage.
enum class Stage { cached, refresh, fresh_list, native };
enum class Tier { preferred, regional, other, end };
Stage stage = Stage::cached;
Tier first_tier = Tier::preferred;
Tier next_tier = Tier::end;
Byte* owner;
std::mutex state_lock;
bool awaiting_connection;

Tier endpoint_tier(const Endpoint& endpoint)
{
    // Steam DC labels use city codes with an optional site number (e.g. hkg1).
    const std::string_view dc = endpoint.dc ? endpoint.dc : "";
    auto end = dc.find_last_not_of("0123456789");
    const auto city = dc.substr(0, end + 1);
    if (city == "sha" || city == "pvg")
        return preferred_region == SteamCmRegion::shanghai ? Tier::preferred : Tier::regional;
    if (city == "hkg")
        return preferred_region == SteamCmRegion::hongkong ? Tier::preferred : Tier::regional;
    for (auto code : { "pek", "pkx", "tsn", "can", "szx", "ctu",
                      "wuh", "hgh", "nkg", "xmn", "ckg", "xiy", "tao", "tna", "cgo"})
        if (city == code) return Tier::regional;
    return Tier::other;
}

// The directory parser at 0xf32177 constructs these same 64-byte entries.
// Both the vector storage and its two strings must use Steam's allocator.
void append_candidate(Candidates& list, const char* host, const char* dc)
{
    if (list.count == list.capacity) grow_candidates(&list, 1);
    Endpoint& entry = list.entries[list.count++];
    entry = Endpoint{};
    entry.type = endpoint_type;
    assign_string(&entry.host, host);
    assign_string(&entry.dc, dc);
}

void merge_preferred(Candidates& list)
{
    for (const auto& node : preferred_nodes) {
        bool found = false;
        for (int i = 0; i < list.count; ++i) {
            const char* host = list.entries[i].host;
            if (host && node.host == host) { found = true; break; }
        }
        if (!found) append_candidate(list, node.host.c_str(), node.dc.c_str());
    }
}

bool cached_query(Byte* cm, int qos)
{
    bool do_refresh = false;
    bool empty_cache = false;
    {
        std::lock_guard lock(state_lock);
        if (!owner) {
            owner = cm;
            auto& sockets = *reinterpret_cast<Candidates*>(cm + 0x3d0);
            if (sockets.count) merge_preferred(sockets);
        }
        if (cm == owner && stage != Stage::native) {
            int websocket_count, other_count;
            std::memcpy(&websocket_count, cm + 0x3e0, sizeof(int));
            std::memcpy(&other_count, cm + 0x3c8, sizeof(int));
            if (stage == Stage::refresh || (!websocket_count && !other_count)) {
                std::fprintf(stderr, "[fl_server_patch] CM directory refresh (%s)\n",
                             stage == Stage::refresh ? "cached connection failed" : "empty cache");
                empty_cache = !websocket_count && !other_count;
                stage = Stage::native;
                awaiting_connection = false;
                do_refresh = true;
            } else {
                awaiting_connection = true;
                next_tier = Tier::end;
                std::fprintf(stderr, "[fl_server_patch] CM cache first: %d WebSocket, %d other\n",
                             websocket_count, other_count);
                // The caller uses the existing vectors when the directory returns false.
                return false;
            }
        }
    }
    bool ok = query(cm, qos);
    if (do_refresh && (ok || empty_cache)) {
        std::lock_guard lock(state_lock);
        merge_preferred(*reinterpret_cast<Candidates*>(cm + 0x3d0));
        stage = Stage::fresh_list;
        first_tier = Tier::preferred;
        next_tier = Tier::end;
        awaiting_connection = true;
    }
    return ok;
}

void advance_after_failure()
{
    if (!awaiting_connection) return;
    awaiting_connection = false;
    if (next_tier != Tier::end) {
        first_tier = next_tier;
    } else {
        stage = stage == Stage::cached ? Stage::refresh : Stage::native;
    }
}
void connect_failed(Byte* cm, void* message)
{
    {
        std::lock_guard lock(state_lock);
        if (owner == cm) advance_after_failure();
    }
    connection_log(cm, message);
}
void connected(Byte* cm, void* message)
{
    bool refresh = false;
    {
        std::lock_guard lock(state_lock);
        if (owner == cm) {
            stage = Stage::native;
            awaiting_connection = false;
            refresh = !refresh_started && cache_coordinator::is_manager();
            if (refresh) refresh_started = true;
        }
    }
    connection_log(cm, message);
    if (refresh) cm_directory::refresh_after_connect();
}

bool select_regional(void* job, Byte* cm, int mode, Candidates* list, int qos)
{
    int count, visible;
    Stage attempt;
    {
        std::lock_guard lock(state_lock);
        attempt = owner == cm ? stage : Stage::native;
        // Steam can omit an entire city when reducing the full cache to 12.
        if ((attempt == Stage::cached || attempt == Stage::fresh_list) && first_tier == Tier::preferred) {
            bool have_preferred = false;
            for (int i = 0; i < list->count; ++i)
                if (endpoint_tier(list->entries[i]) == Tier::preferred) { have_preferred = true; break; }
            if (!have_preferred && !preferred_nodes.empty()) {
                const auto& node = preferred_nodes.front();
                append_candidate(*list, node.host.c_str(), node.dc.c_str());
            }
        }
        visible = count = list->count;
        if (count > 0 && (attempt == Stage::cached || attempt == Stage::fresh_list)) {
            int counts[static_cast<int>(Tier::end)] = {};
            for (int i = 0; i < count; ++i)
                ++counts[static_cast<int>(endpoint_tier(list->entries[i]))];

            constexpr int end = static_cast<int>(Tier::end);
            int selected = static_cast<int>(first_tier);
            while (selected < end && !counts[selected]) ++selected;
            int next = selected;
            if (selected < end) {
                ++next;
                while (next < end && !counts[next]) ++next;
                visible = counts[selected];
                if (visible < count) {
                    const Tier tier = static_cast<Tier>(selected);
                    std::stable_partition(list->entries, list->entries + count,
                        [tier](const Endpoint& endpoint) { return endpoint_tier(endpoint) == tier; });
                    const char* labels[] = {preferred_region == SteamCmRegion::shanghai ? "Shanghai" : "Hong Kong", "regional", "other"};
                    std::fprintf(stderr, "[fl_server_patch] CM %s shortlist: %d of %d\n",
                                 labels[selected], visible, count);
                }
            }
            next_tier = static_cast<Tier>(next);
        }
    }
    // The selector may erase entries in the caller's temporary vector and may
    // yield. Keep the hidden suffix outside its count, then restore ownership.
    list->count = visible;
    bool result = select_host(job, cm, mode, list, qos);
    if (visible < count) {
        std::memmove(list->entries + list->count, list->entries + visible,
                     (count - visible) * sizeof(Endpoint));
        list->count += count - visible;
    }
    if (!result) {
        std::lock_guard lock(state_lock);
        if (owner == cm && stage == attempt) advance_after_failure();
    }
    return result;
}

// Profile of the independently shipped Steam client, including its vector ABI.
bool matches_build(const dl_phdr_info& lib)
{
    constexpr Byte expected[] = {0xe6,0x7e,0x1d,0x35,0xd0,0x44,0xa8,0xdc,0x36,0xaf,
                                 0xa4,0x2a,0x25,0xbe,0xa9,0x45,0x6c,0xd9,0x19,0x47};
    for (int i = 0; i < lib.dlpi_phnum; ++i) {
        const auto& p = lib.dlpi_phdr[i];
        if (p.p_type != PT_NOTE) continue;
        auto at = lib.dlpi_addr + p.p_vaddr;
        const auto end = at + p.p_filesz;
        while (end - at >= sizeof(Elf64_Nhdr)) {
            Elf64_Nhdr n;
            std::memcpy(&n, reinterpret_cast<void*>(at), sizeof(n));
            at += sizeof(n);
            Address names = (Address(n.n_namesz) + 3) & ~Address(3);
            Address desc = (Address(n.n_descsz) + 3) & ~Address(3);
            if (names + desc > end - at) break;
            if (n.n_type == NT_GNU_BUILD_ID && n.n_namesz == 4 && n.n_descsz == sizeof(expected)
                && !std::memcmp(reinterpret_cast<void*>(at), "GNU", 4))
                return !std::memcmp(reinterpret_cast<void*>(at + names), expected, sizeof(expected));
            at += names + desc;
        }
    }
    return false;
}

bool install(const dl_phdr_info& lib)
{
    if (!matches_build(lib)) return false;
    const auto base = lib.dlpi_addr;
    struct Site { Address offset, target, hook; };
    const Site sites[] = {
        {0xf3322b, 0xf31b50, Address(cached_query)}, {0xf34075, 0xf296a0, Address(select_regional)},
        {0xf2e8e9, 0xf243c0, Address(connect_failed)}, {0xf37f2b, 0xf243c0, Address(connected)},
    };
    auto page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) return false;
    Address pages[4];
    std::int32_t offsets[4];
    for (unsigned i = 0; i < 4; ++i) {
        const auto& site = sites[i];
        const Address call = base + site.offset;
        std::int32_t old;
        std::memcpy(&old, reinterpret_cast<void*>(call + 1), 4);
        auto delta = static_cast<std::intptr_t>(site.hook) - static_cast<std::intptr_t>(call + 5);
        if (*reinterpret_cast<Byte*>(call) != 0xe8 || call + 5 + old != base + site.target ||
            delta < INT32_MIN || delta > INT32_MAX) return false;
        offsets[i] = static_cast<std::int32_t>(delta);
        pages[i] = call - call % page_size;
    }
    unsigned writable = 0;
    for (; writable < 4; ++writable)
        if (mprotect(reinterpret_cast<void*>(pages[writable]), page_size, PROT_READ|PROT_WRITE|PROT_EXEC)) break;
    if (writable == 4) {
        grow_candidates = reinterpret_cast<Grow>(base + 0xf40d70);
        assign_string = reinterpret_cast<Assign>(base + 0x209b500);
        endpoint_type = reinterpret_cast<void*>(base + 0x2950bb8);
        query = reinterpret_cast<Query>(base + sites[0].target);
        select_host = reinterpret_cast<Select>(base + sites[1].target);
        connection_log = reinterpret_cast<Log>(base + sites[2].target);
        for (unsigned i = 0; i < 4; ++i)
            std::memcpy(reinterpret_cast<void*>(base + sites[i].offset + 1), offsets + i, 4);
    }
    for (unsigned i = 0; i < writable; ++i)
        if (mprotect(reinterpret_cast<void*>(pages[i]), page_size, PROT_READ|PROT_EXEC)) std::abort();
    return writable == 4;
}

int find_client(dl_phdr_info* info, std::size_t, void* result)
{
    const char* slash = std::strrchr(info->dlpi_name, '/');
    if (std::strcmp(slash ? slash + 1 : info->dlpi_name, "steamclient.so")) return 0;
    *static_cast<bool*>(result) = install(*info);
    return 1;
}
} // namespace
void enable_steam_cm_cache_first(bool value, SteamCmRegion preferred)
{
    enabled = value;
    preferred_region = preferred;
}
} // namespace fl_server_patch

// Steam loads its private client during Init. DST calls LogOn after Init returns.
extern "C" __attribute__((visibility("default"))) bool SteamInternal_GameServer_Init(
    unsigned ip, unsigned short steam, unsigned short game, unsigned short query_port,
    int mode, const char* version)
{
    using namespace fl_server_patch;
    using Init = decltype(&SteamInternal_GameServer_Init);
    static auto real = reinterpret_cast<Init>(dlsym(RTLD_NEXT, "SteamInternal_GameServer_Init"));
    if (!real || !real(ip, steam, game, query_port, mode, version)) return false;
    if (enabled) {
        preferred_nodes = cm_directory::cached_nodes(preferred_region);
        bool installed = false;
        dl_iterate_phdr(find_client, &installed);
        fl_server_patch::log_install("[fl_server_patch] Steam CM cache-first %s\n", installed ? "installed" : "unavailable");
        enabled = false;
    }
    return true;
}
