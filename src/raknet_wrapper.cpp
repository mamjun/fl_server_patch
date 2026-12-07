#include "diagnostics.hpp"
#include "patch_locator.hpp"
#include "raknet_wrapper.hpp"
#include "raknet_wrapper_profile.hpp"
#include "native_call_relay.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {
using Address = std::uintptr_t;
namespace profile = raknet_wrapper_profile;
using Allocate = void* (*)(std::size_t);
Allocate native_allocate = nullptr;

template <typename T>
T read(const void* object, std::size_t offset)
{
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(object) + offset, sizeof(value));
    return value;
}

void* allocate_fallback(void* peer, void* socket)
{
    // Call the SAME native allocator as the replaced instruction (also used by
    // Startup). Do not mix allocators, invent a new lifetime, or free this object.
    auto* wrapper = static_cast<unsigned char*>(native_allocate(profile::wrapper_size));
    const std::uint32_t kind = 1;
    std::memcpy(wrapper, &kind, sizeof(kind));
    std::memcpy(wrapper + 8, &peer, sizeof(peer));
    std::memcpy(wrapper + 16, &socket, sizeof(socket));
    return wrapper;
}

void* find_wrapper(void* peer, void* socket)
{
    // Runs synchronously in the original RakPeer update thread. The native list
    // is registered before that thread starts and cleared after it exits.
    // Each native Startup creates a new update pthread, so its TLS starts empty.
    // Borrow pointers only: thread exit must not access or free native objects.
    struct Cache {
        void* peer;
        void* socket;
        void* wrapper;
    };
    static thread_local Cache cache{};
    if (cache.peer == peer && cache.socket == socket && cache.wrapper)
        return cache.wrapper;

    const auto count = read<std::uint32_t>(peer, profile::socket_count);
    const auto capacity = read<std::uint32_t>(peer, profile::socket_capacity);
    const auto* list = read<const unsigned char*>(peer, profile::socket_list);
    if (!socket || count > capacity || count > profile::maximum_socket_count || (count && !list))
        return allocate_fallback(peer, socket);

    void* match = nullptr;
    for (std::uint32_t i = 0; i < count; ++i) {
        auto* candidate = read<void*>(list, static_cast<std::size_t>(i) * sizeof(void*));
        if (!candidate) return allocate_fallback(peer, socket);
        if (read<std::uint32_t>(candidate, 0) != 1
            || read<void*>(candidate, 8) != peer || read<void*>(candidate, 16) != socket) continue;
        if (match) return allocate_fallback(peer, socket);
        match = candidate;
    }
    // Shared wrappers are immutable here, including the three initialization
    // stores removed with new(24). Disconnect keeps its original clear-only path.
    if (!match) return allocate_fallback(peer, socket);
    cache = {peer, socket, match};
    return match;
}

void skip(const char* reason)
{
    std::fprintf(stderr, "[fl_server_patch] raknet-wrapper-reuse-v1 skipped: %s\n", reason);
}

bool executable(const dst::Image& image, Address at, std::size_t size)
{
    return at >= image.base && dst::mapped(image, at - image.base, size, PF_R | PF_X, PF_W);
}

Address relative(Address at, std::size_t displacement, std::size_t next)
{
    const auto delta = read<std::int32_t>(reinterpret_cast<const void*>(at), displacement);
    return static_cast<Address>(static_cast<std::intptr_t>(at + next) + delta);
}

template <std::size_t N>
bool matches(const unsigned char* bytes, const dst::signatures::HexPattern<N>& pattern)
{
    return dst::locator::prepare(pattern.bytes).matches(bytes);
}

template <std::size_t N>
Address unique(const dst::Image& image, const dst::signatures::HexPattern<N>& pattern)
{
    return dst::locator::unique(image, dst::locator::prepare(pattern.bytes));
}

constexpr std::size_t slot_distance = (92 - 77) * sizeof(Address);
bool use_shared_vtable = false;
Address shared_vtable_slot = 0;

Address find_vtable_slot(const dst::Image& image, Address indexed, Address update)
{
    Address slot = 0;
    for (ElfW(Half) i = 0; i < image.count; ++i) {
        const auto& segment = image.headers[i];
        if (segment.p_type != PT_LOAD || !(segment.p_flags & PF_R) || (segment.p_flags & PF_X)
            || segment.p_filesz < slot_distance + sizeof(Address)) continue;
        const auto start = image.base + segment.p_vaddr;
        const auto first = (sizeof(Address) - start % sizeof(Address)) % sizeof(Address);
        for (std::size_t j = first; j + slot_distance + sizeof(Address) <= segment.p_filesz;
             j += sizeof(Address)) {
            const auto* at = reinterpret_cast<const void*>(start + j);
            if (read<Address>(at, 0) == indexed && read<Address>(at, slot_distance) == update) {
                if (slot) return 0;
                slot = start + j - image.base;
            }
        }
    }
    return slot;
}

Address locate(const dst::Image& image, Address& allocator)
{
    if (!image.headers) return 0;
    const auto update = unique(image, profile::update);
    const auto startup = unique(image, profile::startup_wrapper);
    const auto indexed = unique(image, profile::indexed_socket);
    if (!update || !startup || !indexed) return 0;

    // Corroborate size/capacity layout with the actual Startup append target.
    const auto append = relative(startup + profile::startup_append_call, 1, 5);
    if (!executable(image, append, profile::append_socket.bytes.size())
        || !matches(reinterpret_cast<const unsigned char*>(append), profile::append_socket)) return 0;
    allocator = relative(update + profile::allocation_call, 1, 5);
    if (allocator != relative(startup + profile::startup_allocation_call, 1, 5)) return 0;
    const Address targets[] = {
        allocator,
        relative(update + profile::process_call, 1, 5),
        relative(update + profile::queue_pop_call, 1, 5),
    };
    for (const auto target : targets)
        if (!executable(image, target, sizeof(native_patch::endbr))
            || std::memcmp(reinterpret_cast<const void*>(target), native_patch::endbr,
                           sizeof(native_patch::endbr))) return 0;

    constexpr char source[] = "../foreign/build/raknet/RakPeer.cpp";
    const auto text = relative(update + profile::source_reference, 3, 7);
    if (text != relative(startup + profile::startup_source_reference, 3, 7)
        || text < image.base || !dst::mapped(image, text - image.base, sizeof(source), PF_R, PF_W)
        || std::memcmp(reinterpret_cast<const void*>(text), source, sizeof(source))) return 0;

    const Address slot = use_shared_vtable ? shared_vtable_slot : find_vtable_slot(image, indexed, update);
    if (!slot || !dst::mapped(image, slot, slot_distance + sizeof(Address), PF_R, PF_X)) return 0;
    const void* table = reinterpret_cast<const void*>(image.base + slot);
    return read<Address>(table, 0) == indexed && read<Address>(table, slot_distance) == update ? update : 0;
}

void restore_rx(Address first, std::size_t span)
{
    if (mprotect(reinterpret_cast<void*>(first), span, PROT_READ | PROT_EXEC) != 0) {
        std::fprintf(stderr, "[fl_server_patch] raknet-wrapper-reuse-v1 cannot restore RX; aborting startup\n");
        _exit(EXIT_FAILURE);
    }
}
}

std::uintptr_t prescan_raknet(const dst::Image& image)
{
    const auto indexed = unique(image, profile::indexed_socket);
    const auto update = unique(image, profile::update);
    (void)unique(image, profile::startup_wrapper);
    return indexed && update ? find_vtable_slot(image, indexed, update) : 0;
}

void set_raknet_scan_result(std::uintptr_t slot)
{
    use_shared_vtable = true;
    shared_vtable_slot = slot;
}

void install_raknet_wrapper_reuse(const dst::Image& image, const Config& config)
{
    if (!config.raknet_reuse_socket_wrapper) return;
    // Same startup guard used by the existing RPC patch. Install before it edits
    // either signature. No live thread patching or retrospective heap recovery.
    dst::RpcTargets rpc{};
    if (!dst::locate_rpc_targets(image, rpc)) { skip("startup guard unavailable"); return; }
    if (read<void*>(rpc.network_manager_slot, 0)) {
        skip("network manager already initialized; use LD_PRELOAD at startup"); return;
    }
    Address allocator = 0;
    const auto update = locate(image, allocator);
    if (!update) { skip("receive/startup/list signatures or references missing/ambiguous"); return; }
    const auto site = update + profile::patch_offset;
    const long page_query = sysconf(_SC_PAGESIZE);
    if (page_query < 1024) { skip("invalid page size"); return; }
    const auto page_size = static_cast<std::size_t>(page_query);
    const auto first = site - site % page_size;
    const auto last = site + profile::patch_size - 1;
    const auto span = last - last % page_size - first + page_size;
    if (!executable(image, first, span)) { skip("patch pages outside RX segment"); return; }

    auto* relay = static_cast<unsigned char*>(mmap(nullptr, page_size, PROT_READ | PROT_WRITE,
                                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (relay == MAP_FAILED) { skip("relay allocation failed"); return; }
    // The original prologue leaves RSP 16-byte aligned before new(). Our CALL
    // enters the existing preserving relay at the same ABI alignment. Its GPR,
    // flags and XMM saves protect native live state across the C++ lookup.
    constexpr unsigned char arguments[] = {
        0x4c,0x89,0xff, // mov rdi,r15 (peer)
        0x4c,0x89,0xee, // mov rsi,r13 (recv->socket, loaded before patch)
    };
    const auto relay_size = native_patch::preserving_relay(
        relay, reinterpret_cast<Address>(&find_wrapper), arguments, sizeof(arguments));
    __builtin___clear_cache(reinterpret_cast<char*>(relay), reinterpret_cast<char*>(relay + relay_size));
    if (mprotect(relay, page_size, PROT_READ | PROT_EXEC) != 0) {
        munmap(relay, page_size); skip("cannot seal lookup relay"); return;
    }

    unsigned char replacement[profile::patch_size];
    std::memset(replacement, 0x90, sizeof(replacement));
    // CALL [RIP+2]; JMP +8; 64-bit relay address. The short JMP skips only the
    // literal. Balanced CALL/RET supports SHSTK; relay begins with ENDBR64.
    constexpr unsigned char call[] = {0xff,0x15,0x02,0,0,0,0xeb,0x08};
    std::memcpy(replacement, call, sizeof(call));
    const auto relay_address = reinterpret_cast<Address>(relay);
    std::memcpy(replacement + sizeof(call), &relay_address, sizeof(relay_address));
    constexpr unsigned char resume_arguments[] = {
        0x4c,0x89,0xfa, // mov rdx,r15
        0x48,0x89,0xef, // mov rdi,rbp
        0x4d,0x89,0xe1, // mov r9,r12
        0x48,0x89,0xc1, // mov rcx,rax (wrapper)
    };
    static_assert(sizeof(call) + sizeof(Address) + sizeof(resume_arguments) <= profile::patch_size);
    std::memcpy(replacement + sizeof(call) + sizeof(Address), resume_arguments, sizeof(resume_arguments));

    if (mprotect(reinterpret_cast<void*>(first), span, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        munmap(relay, page_size); skip("cannot make patch pages writable"); return;
    }
    if (read<void*>(rpc.network_manager_slot, 0)
        || !matches(reinterpret_cast<const unsigned char*>(update), profile::update)) {
        restore_rx(first, span);
        munmap(relay, page_size); skip("startup state or receive instructions changed"); return;
    }
    native_allocate = reinterpret_cast<Allocate>(allocator);
    // Replace new AND its stores. The raw socket load and all ProcessNetworkPacket
    // arguments/buffer release outside this 36-byte range stay native.
    std::memcpy(reinterpret_cast<void*>(site), replacement, sizeof(replacement));
    __builtin___clear_cache(reinterpret_cast<char*>(site), reinterpret_cast<char*>(site + sizeof(replacement)));
    restore_rx(first, span);
    fl_server_patch::log_install("[fl_server_patch] raknet-wrapper-reuse-v1 installed: "
                 "exact peer/socket lookup, native lifetime, native allocation fallback\n");
    // The preload library is NODELETE; keep its RX relay until process exit.
}
}
