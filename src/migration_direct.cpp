#include "diagnostics.hpp"
#include "patch_locator.hpp"
#include "migration_direct.hpp"
#include "migration_direct_profile.hpp"

#include <arpa/inet.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {
using Address = std::uintptr_t;
namespace profile = migration_profile;
using Serialize = void (*)(const char*, void*);
Serialize serialize_host = nullptr;
using ClassifyLan = std::uint8_t (*)(const char*);
ClassifyLan classify_lan = nullptr;
using HostMap = decltype(Config::migration_hosts);
const HostMap* hosts = nullptr;
char default_host[254]{};

void skip(const char* reason)
{
    std::fprintf(stderr, "[fl_server_patch] migration-direct-v1 skipped: %s\n", reason);
}

// The handshake tests AL immediately for admission, but saves AH for migration.
std::uint16_t player_lan_flags(const char* peer_ip)
{
    in_addr address{};
    bool migration = false;
    if (inet_pton(AF_INET, peer_ip, &address) == 1) {
        const auto ip = ntohl(address.s_addr);
        migration = (ip >> 16) == 0xC0A8  // 192.168.0.0/16
                 || (ip >> 16) == 0xAC10  // 172.16.0.0/16
                 || (ip >> 24) == 0x0A;   // 10.0.0.0/8
    }
    const auto native = classify_lan(peer_ip);
    return static_cast<std::uint16_t>((migration << 8) | native);
}

void write_host(const char* original, void* stream, std::uint32_t shard,
                std::uint32_t player_on_lan, std::uint32_t target_on_lan)
{
    // Preserve the native direct endpoint only when both migration LAN flags pass.
    // A local player alone does not make a remote destination reachable over LAN.
    if (player_on_lan && target_on_lan) {
        serialize_host(original, stream);
        return;
    }
    const auto found = hosts->find(shard);
    if (found != hosts->end()) {
        serialize_host(found->second.c_str(), stream);
        return;
    }
    serialize_host(default_host[0] ? default_host : original, stream);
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
    return dst::locator::unique(image, dst::locator::prepare(profile::sender.bytes));
}

bool displacement(Address site, Address target, std::int32_t& result)
{
    const auto value = static_cast<std::int64_t>(target) - static_cast<std::int64_t>(site + 5);
    if (value < std::numeric_limits<std::int32_t>::min()
        || value > std::numeric_limits<std::int32_t>::max()) return false;
    result = static_cast<std::int32_t>(value);
    return true;
}

unsigned char* allocate_relay(Address site, std::size_t page_size, std::int32_t& call_delta)
{
    const auto aligned = site - site % page_size;
    constexpr Address step = 16 * 1024 * 1024;
    for (Address i = 1; i <= 64; ++i) {
        for (unsigned direction = 0; direction < 2; ++direction) {
            const auto distance = i * step;
            if (direction && aligned <= distance) continue;
            const auto hint = direction ? aligned - distance : aligned + distance;
            auto* memory = mmap(reinterpret_cast<void*>(hint), page_size, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (memory == MAP_FAILED) continue;
            if (displacement(site, reinterpret_cast<Address>(memory), call_delta))
                return static_cast<unsigned char*>(memory);
            munmap(memory, page_size);
        }
    }
    return nullptr;
}

void restore_pages(const Address* pages, std::size_t count, std::size_t size)
{
    for (std::size_t i = 0; i < count; ++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]), size, PROT_READ | PROT_EXEC) != 0) {
            std::fprintf(stderr, "[fl_server_patch] migration-direct-v1 cannot restore RX; aborting startup\n");
            _exit(EXIT_FAILURE);
        }
    }
}
}

void install_migration_direct(const dst::Image& image, const Config& config)
{
    if (!config.migration_force_direct) return;
    const auto sender = locate(image);
    if (!sender) { skip("sender signature missing or ambiguous"); return; }
    const auto branch = sender + profile::branch_offset;
    const auto call = sender + profile::host_call_offset;
    const long page_query = sysconf(_SC_PAGESIZE);
    if (page_query <= 0) { skip("invalid page size"); return; }
    const auto page_size = static_cast<std::size_t>(page_query);
    unsigned char* relay = nullptr;
    constexpr auto branch_distance = static_cast<std::int64_t>(profile::direct_offset)
        - static_cast<std::int64_t>(profile::branch_offset) - 5;
    static_assert(branch_distance >= std::numeric_limits<std::int32_t>::min()
                  && branch_distance <= std::numeric_limits<std::int32_t>::max());
    constexpr auto branch_delta = static_cast<std::int32_t>(branch_distance);
    Address lan_call = 0;
    std::int32_t lan_delta = 0;
    std::int32_t call_delta = 0;
    if (!config.migration_hosts.empty() || config.migration_default_host[0] != '\0') {
        const auto handshake = dst::locator::unique(image, dst::locator::prepare(profile::handshake.bytes));
        if (!handshake) { skip("player handshake signature missing or ambiguous"); return; }
        lan_call = handshake + profile::lan_call_offset;
        relay = allocate_relay(call, page_size, call_delta);
        if (!relay) { skip("host override relay allocation failed"); return; }
        // CALL has pushed 8 bytes. Read destination shard ID from the verified
        // sender stack slot at original rsp+0x1C; preserve address RDI and stream RSI.
        // At this call RBX still holds the player and R14 the destination record.
        // The sender signature guards both LAN offsets and the register lifetimes.
        static_assert(profile::world_stack_offset + 8 == 0x24);
        constexpr unsigned char code[] = {
            0xf3,0x0f,0x1e,0xfa,       // endbr64
            0x8b,0x54,0x24,0x24,       // mov edx, [rsp+0x24]
            0x0f,0xb6,0x8b,0x2c,0x03,0,0, // movzx ecx, byte [rbx+0x32C]
            0x45,0x0f,0xb6,0x46,0x6a,  // movzx r8d, byte [r14+0x6A]
            0xff,0x25,0,0,0,0,        // jmp [rip], balanced tail call
        };
        std::memcpy(relay, code, sizeof(code));
        const auto target = reinterpret_cast<Address>(&write_host);
        std::memcpy(relay + sizeof(code), &target, sizeof(target));
        // Both rel32 calls reach separate entry points in this same RX page.
        auto* lan_entry = relay + sizeof(code) + sizeof(target);
        if (!displacement(lan_call, reinterpret_cast<Address>(lan_entry), lan_delta)) {
            munmap(relay, page_size); skip("player handshake relay out of reach"); return;
        }
        constexpr unsigned char jump[] = {0xff, 0x25, 0, 0, 0, 0}; // jmp [rip]
        const auto classify = reinterpret_cast<Address>(&player_lan_flags);
        std::memcpy(lan_entry, jump, sizeof(jump));
        std::memcpy(lan_entry + sizeof(jump), &classify, sizeof(classify));
        __builtin___clear_cache(reinterpret_cast<char*>(relay),
                                reinterpret_cast<char*>(lan_entry + sizeof(jump) + sizeof(classify)));
        if (mprotect(relay, page_size, PROT_READ | PROT_EXEC) != 0) {
            munmap(relay, page_size); skip("cannot seal host override relay"); return;
        }
    }

    // Own the parsed mappings beyond initialize()'s local Config. Initialize on
    // installation, before editing code pages; migration only performs reads.
    static const HostMap cached_hosts = config.migration_hosts;

    Address pages[6]{};
    std::size_t count = 0;
    const Address sites[] = {branch, call, lan_call};
    const std::size_t sizes[] = {profile::branch_size, 5, profile::saved_flag_modrm + 1};
    const std::size_t site_count = relay ? 3 : 1;
    for (std::size_t i = 0; i < site_count; ++i) {
        const auto first = sites[i] - sites[i] % page_size;
        const auto last = (sites[i] + sizes[i] - 1) - (sites[i] + sizes[i] - 1) % page_size;
        for (auto page = first;; page += page_size) {
            if (!executable(image, page, page_size)) {
                if (relay) munmap(relay, page_size);
                skip("patch page outside RX segment"); return;
            }
            bool seen = false;
            for (std::size_t p = 0; p < count; ++p) seen = seen || pages[p] == page;
            if (!seen) pages[count++] = page;
            if (page == last) break;
        }
    }
    std::size_t writable = 0;
    for (; writable < count; ++writable)
        if (mprotect(reinterpret_cast<void*>(pages[writable]), page_size,
                     PROT_READ | PROT_WRITE | PROT_EXEC) != 0) break;
    if (writable != count) {
        restore_pages(pages, writable, page_size);
        if (relay) munmap(relay, page_size);
        skip("cannot make patch pages writable"); return;
    }
    if (relay) {
        classify_lan = reinterpret_cast<ClassifyLan>(relative(lan_call, 1, 5));
        auto* lan = reinterpret_cast<unsigned char*>(lan_call);
        std::memcpy(lan + 1, &lan_delta, sizeof(lan_delta));
        lan[profile::saved_flag_modrm] = 0x64; // mov [rsp+0x38], ah
        __builtin___clear_cache(reinterpret_cast<char*>(lan),
                                reinterpret_cast<char*>(lan + profile::saved_flag_modrm + 1));
        serialize_host = reinterpret_cast<Serialize>(relative(call, 1, 5));
        hosts = &cached_hosts;
        std::memcpy(default_host, config.migration_default_host, sizeof(default_host));
        auto* output = reinterpret_cast<unsigned char*>(call);
        output[0] = 0xe8;
        std::memcpy(output + 1, &call_delta, sizeof(call_delta));
        __builtin___clear_cache(reinterpret_cast<char*>(output), reinterpret_cast<char*>(output + 5));
    }
    // Skip both LAN tests and enter the ORIGINAL complete 0x98 serializer.
    // write_host still uses their saved flags to retain native LAN destinations.
    // Its endpoint port, password, outer 0xA3 and 0xA4 close remain native.
    auto* output = reinterpret_cast<unsigned char*>(branch);
    std::memset(output, 0x90, profile::branch_size);
    output[0] = 0xe9;
    std::memcpy(output + 1, &branch_delta, sizeof(branch_delta));
    __builtin___clear_cache(reinterpret_cast<char*>(output),
                            reinterpret_cast<char*>(output + profile::branch_size));
    restore_pages(pages, count, page_size);
    fl_server_patch::log_install("[fl_server_patch] migration-direct-v1 installed: subtype=0x98, "
                 "default_host=%s, host_overrides=%zu, player LAN ranges=192.168/16,172.16/16,10/8, native port/password\n",
                 default_host[0] ? default_host : "(native)", cached_hosts.size());
    // Keep the RX relay mapped until process exit, as the native call points to it.
}
}
