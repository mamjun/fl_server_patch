#include "sync_clean_patch.hpp"
#include "sync_clean_profile.hpp"
#include "patch_locator.hpp"
#include "diagnostics.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {
using Address = std::uintptr_t;
namespace profile = sync_clean_profile;
namespace loc = dst::locator;

template<class T> T read(Address at)
{
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(at), sizeof(value));
    return value;
}

using Send = std::uint32_t (*)(Address, Address, Address, Address, std::uint32_t, Address, std::uint64_t);
Send original_send;
Address entity_replica_table;
Address manager_slot;

std::uint32_t send_if_changed(Address connection, Address state, Address parameters, Address peer,
                              std::uint32_t channel, Address manager, std::uint64_t now)
{
    const auto replica = read<Address>(state);
    // Serialize's native cache mode 2 is an incremental result for this tick.
    // A zero-bit cached result makes Serialize return 5 and Send return 1.
    // PostSerialize invalidates this cache; the first connection still computes it.
    if (read<Address>(replica) == entity_replica_table
        && read<unsigned char>(replica + 376) == 0
        && read<std::uint32_t>(replica + 744) == 2
        && read<std::uint32_t>(replica + 456) == 0
        && read<std::uint64_t>(parameters + 336) != 0
        && read<unsigned char>(read<Address>(manager_slot) + 720) == 0
        // QuerySerialization can return 2 to remove a replica. Keep that path,
        // and every non-normal owner state, in the original function.
        && read<unsigned char>(read<Address>(replica - 8) + 500) == 0) {
        return 1;
    }
    return original_send(connection, state, parameters, peer, channel, manager, now);
}

template<std::size_t N> bool check_references(const dst::Image& image, Address at,
    const loc::PreparedPattern& shape, const profile::Ref (&refs)[N])
{
    for (const auto& item : refs) {
        const ElfW(Word) required = item.code ? PF_R | PF_X : PF_R;
        const ElfW(Word) forbidden = item.code ? PF_W : 0;
        const loc::Reference ref{item.displacement, item.next, 4, -1, required, forbidden, 1};
        Address target;
        if (!loc::reference(image, at, shape, ref, target)) return false;
    }
    return true;
}

bool bind_reference(const dst::Image& image, Address at, const loc::PreparedPattern& shape,
                    std::size_t displacement, std::size_t next, Address& target)
{
    return loc::reference(image, at, shape, {displacement, next, 4, -1, PF_R, 0, 8}, target);
}

bool follow_method(const dst::Image& image, Address table, std::size_t slot,
                   const loc::PreparedPattern& shape, Address& target)
{
    const auto thunk = read<Address>(table + slot);
    const auto& thunk_shape = loc::prepare(profile::thunk);
    return loc::matches(image, thunk, thunk_shape)
        && loc::reference(image, thunk, thunk_shape, {9, 13}, target)
        && loc::matches(image, target, shape);
}

Address locate(const dst::Image& image)
{
    const auto& send_shape = loc::prepare(profile::send);
    const auto& ctor_shape = loc::prepare(profile::constructor);
    const auto& serialize_shape = loc::prepare(profile::serialize_prefix);
    const auto& query_shape = loc::prepare(profile::query);
    const auto send = loc::unique(image, send_shape);
    const auto ctor = loc::unique(image, ctor_shape);
    if (!send || !ctor || !check_references(image, send, send_shape, profile::send_refs)
        || !check_references(image, ctor, ctor_shape, profile::constructor_refs)) return 0;

    Address primary_table, slot;
    if (!bind_reference(image, ctor, ctor_shape, 0x3d, 0x41, primary_table)
        || !bind_reference(image, ctor, ctor_shape, 0xa3, 0xa7, slot)) return 0;
    const auto table = primary_table + 0x150;
    if (table < image.base || !dst::mapped(image, table - image.base, 184, PF_R)
        || slot < image.base || !dst::mapped(image, slot - image.base, 8, PF_R | PF_W, PF_X)) return 0;
    Address serialize, query, serialize_slot, query_slot;
    if (!follow_method(image, table, 176, serialize_shape, serialize)
        || !follow_method(image, table, 160, query_shape, query)
        || !loc::matches(image, read<Address>(table + 32), loc::prepare(profile::network_id))
        || !check_references(image, serialize, serialize_shape, profile::serialize_prefix_refs)
        || !check_references(image, query, query_shape, profile::query_refs)
        || !bind_reference(image, serialize, serialize_shape, 0x2a, 0x2e, serialize_slot)
        || !bind_reference(image, query, query_shape, 7, 11, query_slot)
        || slot != serialize_slot || slot != query_slot) return 0;
    if (read<Address>(slot) != 0) {
        std::fprintf(stderr, "[fl_server_patch] sync-skip-clean-v1 skipped: startup loading required\n");
        return 0;
    }
    entity_replica_table = table;
    manager_slot = slot;
    return send;
}

void jump(unsigned char* bytes, Address destination)
{
    constexpr unsigned char opcode[] = {0xff,0x25,0,0,0,0};
    std::memcpy(bytes, opcode, sizeof(opcode));
    std::memcpy(bytes + sizeof(opcode), &destination, sizeof(destination));
}

bool install(const dst::Image& image, Address entry)
{
    constexpr unsigned char endbr[] = {0xf3,0x0f,0x1e,0xfa};
    // After ENDBR: push r15; push r14; mov r14,rdx; push r13;
    // mov r13,r9; push r12. No displaced instruction is PC-relative.
    constexpr std::size_t displaced = 14;
    constexpr std::size_t used = sizeof(endbr) + displaced + 15;
    const auto page_query = sysconf(_SC_PAGESIZE);
    if (page_query <= 0 || static_cast<std::size_t>(page_query) < used) return false;
    const auto page_size = static_cast<std::size_t>(page_query);
    const auto site = entry + sizeof(endbr);
    const auto page = site - site % page_size;
    const auto last = site + displaced - 1;
    const auto span = last - last % page_size - page + page_size;
    if (page < image.base || !dst::mapped(image, page - image.base, span, PF_R | PF_X, PF_W)) return false;
    auto* trampoline = static_cast<unsigned char*>(mmap(nullptr, page_size, PROT_READ | PROT_WRITE,
                                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (trampoline == MAP_FAILED) return false;
    std::memcpy(trampoline, endbr, sizeof(endbr));
    std::memcpy(trampoline + sizeof(endbr), reinterpret_cast<const void*>(site), displaced);
    trampoline[sizeof(endbr) + displaced] = 0x3e; // NOTRACK: resume inside original function.
    jump(trampoline + sizeof(endbr) + displaced + 1, site + displaced);
    if (mprotect(trampoline, page_size, PROT_READ | PROT_EXEC) != 0
        || mprotect(reinterpret_cast<void*>(page), span, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        munmap(trampoline, page_size);
        return false;
    }
    original_send = reinterpret_cast<Send>(trampoline);
    unsigned char replacement[displaced];
    jump(replacement, reinterpret_cast<Address>(&send_if_changed));
    std::memcpy(reinterpret_cast<void*>(site), replacement, sizeof(replacement));
    __builtin___clear_cache(reinterpret_cast<char*>(site), reinterpret_cast<char*>(site + displaced));
    if (mprotect(reinterpret_cast<void*>(page), span, PROT_READ | PROT_EXEC) != 0) {
        std::fprintf(stderr, "[fl_server_patch] sync-skip-clean-v1 cannot restore entry RX; aborting startup\n");
        _exit(EXIT_FAILURE);
    }
    return true;
}
} // namespace

void install_sync_skip_clean(const dst::Image& image, const Config& config)
{
    if (!config.sync_skip_clean) return;
    const auto entry = locate(image);
    if (!entry) {
        std::fprintf(stderr, "[fl_server_patch] sync-skip-clean-v1 skipped: native profile unavailable\n");
    } else if (!install(image, entry)) {
        std::fprintf(stderr, "[fl_server_patch] sync-skip-clean-v1 skipped: cannot prepare entry/trampoline\n");
    } else {
        log_install("[fl_server_patch] installed sync-skip-clean-v1: reuse same-tick empty incremental serialization\n");
    }
}
} // namespace fl_server_patch
