#include "diagnostics.hpp"
#include "find_entities.hpp"
#include "find_entities_detail.hpp"
#include "find_entities_extra_profile.hpp"
#include "find_entities_tag_profile.hpp"
#include "find_entities_light_profile.hpp"
#include "find_entities_api_profile.hpp"
#include "native_call_relay.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <initializer_list>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {

using find_detail::Address;
using find_detail::Symbol;
namespace profile = find_profile;
namespace extra = find_extra_profile;
namespace tag_profile = find_tag_profile;
namespace light_profile = find_light_profile;
namespace api_profile = find_api_profile;

constexpr unsigned char endbr[] = {0xf3,0x0f,0x1e,0xfa};
constexpr std::size_t max_entry_bytes = sizeof(extra::registered_prologue);
constexpr std::size_t max_patch_bytes = tag_profile::block_size;
constexpr std::size_t max_patch_count = 11;
constexpr std::size_t relay_offsets[] = {64, 512, 960, 1408, 1856, 2304, 2752, 3200};
constexpr std::size_t relay_count = sizeof(relay_offsets)/sizeof(relay_offsets[0]);
constexpr std::size_t relay_slot_size = 448;
constexpr std::size_t gateway_used = relay_offsets[relay_count-1]+relay_slot_size;
static_assert(sizeof(profile::prologue) == 15 && max_entry_bytes == 17);
static_assert(sizeof(light_profile::prologue) == max_entry_bytes);
static_assert(max_patch_bytes == 27 && max_patch_bytes >= max_entry_bytes);
static_assert(sizeof(endbr)+max_entry_bytes+15 <= relay_offsets[0]);

enum class QueryKind { Ordinary, Registered, FirstTag, AddTag, RemoveTag, Light };

const char* label(QueryKind kind)
{
    switch (kind) {
    case QueryKind::Ordinary: return "find-entities-v2";
    case QueryKind::Registered: return "find-registered-v1";
    case QueryKind::FirstTag: return "find-first-tag-v1";
    case QueryKind::AddTag: return "tag-add-v1";
    case QueryKind::RemoveTag: return "tag-remove-v1";
    case QueryKind::Light: return "light-at-point-v1";
    }
    return "find-entities";
}

struct Patch {
    Address address = 0;
    std::size_t size = 0;
    unsigned char before[max_patch_bytes]{};
    unsigned char after[max_patch_bytes]{};
};

void absolute_jump(unsigned char* output, Address target)
{
    constexpr unsigned char opcode[] = {0xff,0x25,0,0,0,0};
    std::memcpy(output, opcode, sizeof(opcode));
    std::memcpy(output+sizeof(opcode), &target, sizeof(target));
}

using native_patch::preserving_relay;

std::size_t tags_equal_relay(unsigned char* output)
{
    // Full equality of sorted uint32 tag arrays (data +48, count +64).
    // This leaf touches only RAX, RDI, RSI, RCX, RDX and flags. Preserve all
    // but result RAX; no inner CALL can clobber XMM or other private-ABI state.
    constexpr unsigned char code[] = {
        0xf3,0x0f,0x1e,0xfa,             // endbr64
        0x9c,0x57,0x56,0x51,0x52,        // pushfq; push rdi,rsi,rcx,rdx
        0x8b,0x4f,0x40,                  // mov ecx,[rdi+64]
        0x31,0xc0,                       // xor eax,eax (false)
        0x3b,0x4e,0x40,                  // cmp ecx,[rsi+64]
        0x75,0x23,                       // jne done (+54)
        0x85,0xc9,                       // test ecx,ecx
        0x74,0x1a,                       // je equal (+49); no empty-data read
        0x48,0x8b,0x7f,0x30,             // mov rdi,[rdi+48]
        0x48,0x8b,0x76,0x30,             // mov rsi,[rsi+48]
        0x8b,0x17,                       // loop (+31): mov edx,[rdi]
        0x3b,0x16,                       // cmp edx,[rsi]
        0x75,0x11,                       // jne done (+54)
        0x48,0x83,0xc7,0x04,             // add rdi,4
        0x48,0x83,0xc6,0x04,             // add rsi,4
        0xff,0xc9,                       // dec ecx
        0x75,0xee,                       // jne loop (+31)
        0xb8,1,0,0,0,                    // equal (+49): mov eax,1
        0x5a,0x59,0x5e,0x5f,0x9d,0xc3,  // done (+54): pop rdx,rcx,rsi,rdi; popfq; ret
    };
    static_assert(sizeof(code) <= relay_slot_size);
    std::memcpy(output, code, sizeof(code));
    return sizeof(code);
}

std::size_t tag_match_relay(unsigned char* output, bool all)
{
    // Leaf integer-only matcher, with no inner CALL and no XMM writes/spills.
    // RDI/RSI are the native entity/query tag sets (data +48, uint32 count +64).
    // Preserve every GPR except result RAX, and flags, including native private
    // calling-convention assumptions. Binary search compares unsigned hashes.
    enum Label : std::size_t { Outer, Inner, Upper, Check, Absent, Advance, False, True, Done, Labels };
    struct Fixup { std::size_t displacement; Label target; };
    std::size_t labels[Labels]{};
    Fixup fixups[16]{};
    std::size_t used = 0, fixup_count = 0;
    auto emit = [&](std::initializer_list<unsigned char> bytes) {
        for (const auto value : bytes) output[used++] = value;
    };
    auto mark = [&](Label label) { labels[label] = used; };
    auto jump = [&](unsigned char condition, Label label) {
        if (condition == 0) emit({0xe9});
        else emit({0x0f, condition});
        fixups[fixup_count++] = {used, label};
        emit({0,0,0,0});
    };
    emit({0xf3,0x0f,0x1e,0xfa,0x9c,0x57,0x56,0x52,0x51,0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53});
    emit({0x8b,0x56,0x40,0x85,0xd2}); // edx=query count; test edx,edx
    jump(0x84, all ? True : False);
    emit({0x8b,0x4f,0x40,0x85,0xc9}); // ecx=entity count; test ecx,ecx
    jump(0x84, False);
    emit({0x48,0x8b,0x7f,0x30,0x48,0x8b,0x76,0x30,0x45,0x31,0xc0}); // data; r8=query index=0
    mark(Outer);
    emit({0x46,0x8b,0x0c,0x86});       // mov r9d,[rsi+r8*4] (key)
    emit({0x45,0x31,0xd2,0x41,0x89,0xcb}); // r10=lo=0; r11=hi=entity count
    mark(Inner);
    emit({0x4d,0x39,0xda});            // cmp r10,r11
    jump(0x83, Check);                // lo >= hi
    emit({0x4b,0x8d,0x04,0x1a,0x48,0xd1,0xe8}); // rax=(lo+hi)/2, 64-bit indices
    emit({0x44,0x39,0x0c,0x87});       // cmp [rdi+rax*4],r9d
    jump(0x83, Upper);                // value >= key
    emit({0x4c,0x8d,0x50,0x01});       // lo=mid+1
    jump(0, Inner);
    mark(Upper);
    emit({0x49,0x89,0xc3});            // hi=mid
    jump(0, Inner);
    mark(Check);
    emit({0x49,0x39,0xca});            // cmp r10,rcx
    jump(0x83, Absent);
    emit({0x46,0x39,0x0c,0x97});       // cmp [rdi+r10*4],r9d
    jump(0x85, Absent);
    jump(0, all ? Advance : True);
    mark(Absent);
    jump(0, all ? False : Advance);
    mark(Advance);
    emit({0x49,0xff,0xc0,0x49,0x39,0xd0}); // ++r8; cmp r8,rdx
    jump(0x82, Outer);
    jump(0, all ? True : False);
    mark(False);
    emit({0x31,0xc0});
    jump(0, Done);
    mark(True);
    emit({0xb8,1,0,0,0});
    mark(Done);
    emit({0x41,0x5b,0x41,0x5a,0x41,0x59,0x41,0x58,0x59,0x5a,0x5e,0x5f,0x9d,0xc3});
    for (std::size_t i = 0; i < fixup_count; ++i) {
        const auto& fixup = fixups[i];
        const auto delta = static_cast<std::int32_t>(labels[fixup.target])
            - static_cast<std::int32_t>(fixup.displacement+4);
        std::memcpy(output+fixup.displacement, &delta, sizeof(delta));
    }
    return used;
}

std::size_t tag_mutation_relay(unsigned char* output, Address original)
{
    // Called at the original set-operation CALL: RDI=set, RSI=tag, RBX=entity.
    // Save the old count in a callee-saved register across the native helper.
    // One push aligns RSP for CALL. Keep native RAX and all other native helper
    // register effects; the wrapper's following XOR overwrites flags before use.
    constexpr unsigned char prefix[] = {
        0xf3,0x0f,0x1e,0xfa,       // endbr64
        0x41,0x54,                 // push r12
        0x44,0x8b,0x67,0x40,      // mov r12d,[rdi+0x40]
        0xff,0x15,0x02,0,0,0,0xeb,0x08, // call [rip+2]; jmp past pointer
    };
    constexpr unsigned char compare[] = {
        0x44,0x3b,0xa3,0x60,0x01,0,0, // cmp r12d,[rbx+0x160]
        0x74,0x16,                      // je past both cache-ID stores (22 bytes)
    };
    constexpr unsigned char finish[] = {0x41,0x5c,0xc3}; // pop r12; ret
    auto* cursor = output;
    std::memcpy(cursor, prefix, sizeof(prefix)); cursor += sizeof(prefix);
    std::memcpy(cursor, &original, sizeof(original)); cursor += sizeof(original);
    std::memcpy(cursor, compare, sizeof(compare)); cursor += sizeof(compare);
    std::memcpy(cursor, tag_profile::clear_ids, sizeof(tag_profile::clear_ids)); cursor += sizeof(tag_profile::clear_ids);
    std::memcpy(cursor, finish, sizeof(finish)); cursor += sizeof(finish);
    static_assert(sizeof(prefix)+sizeof(Address)+sizeof(compare)+sizeof(tag_profile::clear_ids)+sizeof(finish) <= relay_slot_size);
    return static_cast<std::size_t>(cursor-output);
}

bool call_delta(Address site, Address target, std::int32_t& result)
{
    const auto delta = static_cast<std::int64_t>(target) - static_cast<std::int64_t>(site+5);
    if (delta < std::numeric_limits<std::int32_t>::min()
        || delta > std::numeric_limits<std::int32_t>::max()) return false;
    result = static_cast<std::int32_t>(delta);
    return true;
}

void error(const char* name, const char* operation)
{
    const auto number = errno;
    std::fprintf(stderr, "[fl_server_patch] %s %s failed: %s\n", name, operation, std::strerror(number));
}

unsigned char* near_page(std::size_t page_size, Address entry, std::size_t span)
{
    // Ordinary mmap hints NEVER replace existing mappings. The kernel may
    // ignore a hint; validate the returned page against the actual rel32 range.
    // Bounded search; inability to get nearby memory means skip this feature.
    constexpr Address step = 16 * 1024 * 1024;
    const auto aligned = entry-entry%page_size;
    for (Address i = 1; i <= 64; ++i) {
        for (unsigned int direction = 0; direction < 2; ++direction) {
            const auto distance = i*step;
            if ((direction == 0 && aligned > std::numeric_limits<Address>::max()-distance)
                || (direction == 1 && aligned < distance+page_size)) continue;
            auto hint = direction == 0 ? aligned+distance : aligned-distance;
            hint -= hint%page_size;
            void* memory = mmap(reinterpret_cast<void*>(hint), page_size,
                                PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (memory == MAP_FAILED) continue;
            const auto page = reinterpret_cast<Address>(memory);
            std::int32_t ignored = 0;
            // All call sites lie inside the matched query; relay offsets are
            // checked individually before any code is modified as well.
            if (call_delta(entry, page, ignored)
                && call_delta(entry+span, page+gateway_used, ignored)) return static_cast<unsigned char*>(memory);
            munmap(memory, page_size);
        }
    }
    return nullptr;
}

bool prepare_call(Patch& patch, Address site, Address expected_target, Address relay)
{
    patch.address = site;
    patch.size = 5;
    std::memcpy(patch.before, reinterpret_cast<const void*>(site), patch.size);
    if (patch.before[0] != 0xe8) return false;
    std::int32_t old_delta = 0;
    std::memcpy(&old_delta, patch.before+1, sizeof(old_delta));
    if (static_cast<Address>(static_cast<std::int64_t>(site+5)+old_delta) != expected_target) return false;
    std::int32_t delta = 0;
    if (!call_delta(site, relay, delta)) return false;
    patch.after[0] = 0xe8;
    std::memcpy(patch.after+1, &delta, sizeof(delta));
    return true;
}

void restore_pages(const Address* pages, std::size_t count, std::size_t page_size, const char* name)
{
    for (std::size_t i = 0; i < count; ++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]), page_size, PROT_READ | PROT_EXEC) != 0) {
            error(name, "restore RX protection; aborting startup");
            _exit(EXIT_FAILURE);
        }
    }
}

bool install(const dst::Image& image, const find_detail::Targets& targets,
             QueryKind kind, Address entry, Address native_target = 0, bool tag_checks = false)
{
    const auto* name = label(kind);
    const bool registered = kind == QueryKind::Registered;
    const bool light = kind == QueryKind::Light;
    const bool first_tag = kind == QueryKind::FirstTag;
    const bool tag_mutation = kind == QueryKind::AddTag || kind == QueryKind::RemoveTag;
    const bool call_only = first_tag || tag_mutation;
    const auto* prologue = light ? light_profile::prologue : registered ? extra::registered_prologue : profile::prologue;
    const auto entry_bytes = light ? sizeof(light_profile::prologue)
        : registered ? sizeof(extra::registered_prologue) : sizeof(profile::prologue);
    const auto span = kind == QueryKind::AddTag ? tag_profile::add_wrapper.bytes.size()
        : kind == QueryKind::RemoveTag ? tag_profile::remove_wrapper.bytes.size()
        : light ? light_profile::query.bytes.size()
        : first_tag ? extra::first_wrapper.bytes.size() : registered ? extra::registered_query.bytes.size()
        : sizeof(profile::query_bytes)/sizeof(profile::query_bytes[0]);
    const std::size_t patch_count = (call_only ? 1 : light ? 4 : registered ? 5 : 8)
        + (tag_checks ? 3 : 0);
    const auto page_query = sysconf(_SC_PAGESIZE);
    if (page_query <= 0 || static_cast<std::size_t>(page_query) < gateway_used) {
        std::fprintf(stderr, "[fl_server_patch] %s skipped: invalid page size\n", name);
        return false;
    }
    const auto page_size = static_cast<std::size_t>(page_query);
    auto* memory = near_page(page_size, entry, span);
    if (memory == nullptr) {
        std::fprintf(stderr, "[fl_server_patch] %s skipped: no executable relay allocation within rel32 range\n", name);
        return false;
    }

    // Lua wrappers redirect a call/block; queries also need a
    // gateway containing complete, position-independent original instructions.
    if (!call_only) {
        std::memcpy(memory, endbr, sizeof(endbr));
        std::memcpy(memory+sizeof(endbr), prologue, entry_bytes);
        memory[sizeof(endbr)+entry_bytes] = 0x3e;
        absolute_jump(memory+sizeof(endbr)+entry_bytes+1, entry+4+entry_bytes);
    }
    const Address destinations[] = {
        first_tag ? reinterpret_cast<Address>(&find_detail::first_with_tag)
                  : reinterpret_cast<Address>(&find_detail::allocate_snapshot),
        reinterpret_cast<Address>(&find_detail::release_snapshot),
        0, // Integer-only full-equality leaf emitted directly below.
        light ? reinterpret_cast<Address>(&find_detail::query_light)
                   : registered ? reinterpret_cast<Address>(&find_detail::query_registered)
                   : reinterpret_cast<Address>(&find_detail::query),
        reinterpret_cast<Address>(&find_detail::sort_partition),
        reinterpret_cast<Address>(&find_detail::sort_finish),
        0, 0, // Integer-only all/any leaf relays are emitted directly below.
    };
    static_assert(sizeof(destinations)/sizeof(destinations[0]) == relay_count);
    for (std::size_t i = 0; i < (call_only ? 1 : relay_count); ++i) {
        if (light && (i == 2 || i >= 4)) continue; // No equality or sorting in the light query.
        if (i >= 6 && !tag_checks) continue;
        const auto used = i >= 6 ? tag_match_relay(memory+relay_offsets[i], i == 6)
            : tag_mutation ? tag_mutation_relay(memory+relay_offsets[i], native_target)
            : i == 2 ? tags_equal_relay(memory+relay_offsets[i])
            : preserving_relay(memory+relay_offsets[i], destinations[i]);
        if (used > relay_slot_size) {
            std::fprintf(stderr, "[fl_server_patch] %s skipped: oversized register relay\n", name);
            munmap(memory, page_size);
            return false;
        }
    }

    Patch patches[max_patch_count]{};
    // Put the entry LAST. This is a startup-only transaction; all validation and
    // page permissions complete before writing any site in this feature.
    const auto relay_base = reinterpret_cast<Address>(memory);
    bool ready;
    if (tag_mutation) {
        const auto site = entry+(kind == QueryKind::AddTag ? tag_profile::add_call : tag_profile::remove_call);
        auto& patch = patches[0];
        ready = prepare_call(patch, site, native_target, relay_base+relay_offsets[0]);
        patch.size = tag_profile::block_size;
        std::memcpy(patch.before, reinterpret_cast<const void*>(site), patch.size);
        ready = ready && std::memcmp(patch.before+5, tag_profile::clear_ids, sizeof(tag_profile::clear_ids)) == 0;
        // The relay now owns conditional invalidation; never clear again here.
        std::memset(patch.after+5, 0x90, sizeof(tag_profile::clear_ids));
    } else if (first_tag) {
        ready = prepare_call(patches[0], entry+extra::first_query_call, native_target, relay_base+relay_offsets[0]);
    } else {
        if (light) {
            ready = prepare_call(patches[0], entry+light_profile::allocate_offset,
                                 targets.get(Symbol::game_new), relay_base+relay_offsets[0]);
            for (std::size_t i = 0; i < 2 && ready; ++i) {
                ready = prepare_call(patches[i+1], entry+light_profile::release_offsets[i],
                                     targets.get(Symbol::game_delete), relay_base+relay_offsets[1]);
            }
        } else {
            ready = prepare_call(patches[0], entry+(registered ? extra::allocate_offset : profile::allocate_offset),
                                 targets.get(Symbol::game_new), relay_base+relay_offsets[0])
                && prepare_call(patches[1], entry+(registered ? extra::release_offset : profile::release_offset),
                                targets.get(Symbol::game_delete), relay_base+relay_offsets[1]);
            if (!registered) {
                for (std::size_t i = 0; i < 3 && ready; ++i) {
                    ready = prepare_call(patches[i+2], entry+profile::equal_offsets[i],
                                         targets.get(Symbol::equal), relay_base+relay_offsets[2]);
                }
            }
            const std::size_t sort_index = registered ? 2 : 5;
            ready = ready && prepare_call(patches[sort_index],
                                         entry+(registered ? extra::sort_partition_offset : profile::sort_partition_offset),
                                         targets.get(Symbol::sort_partition), relay_base+relay_offsets[4])
                && prepare_call(patches[sort_index+1], entry+(registered ? extra::sort_finish_offset : profile::sort_finish_offset),
                                targets.get(Symbol::sort_finish), relay_base+relay_offsets[5]);
            if (tag_checks) {
                const auto* any = registered ? api_profile::registered_any : api_profile::ordinary_any;
                const auto* all = registered ? api_profile::registered_all : api_profile::ordinary_all;
                const auto index = sort_index+2;
                ready = ready && prepare_call(patches[index], entry+all[0],
                    targets.get(Symbol::ref_3458a0), relay_base+relay_offsets[6]);
                for (std::size_t i = 0; i < 2 && ready; ++i) {
                    ready = prepare_call(patches[index+1+i], entry+any[i],
                        targets.get(Symbol::ref_345930), relay_base+relay_offsets[7]);
                }
            }
        }
        auto& entry_patch = patches[patch_count-1];
        entry_patch.address = entry+4;
        entry_patch.size = entry_bytes;
        std::memcpy(entry_patch.before, reinterpret_cast<const void*>(entry+4), entry_bytes);
        ready = ready && std::memcmp(entry_patch.before, prologue, entry_bytes) == 0;
        std::memset(entry_patch.after, 0x90, entry_bytes);
        absolute_jump(entry_patch.after, relay_base+relay_offsets[3]);
    }
    if (!ready) {
        std::fprintf(stderr, "[fl_server_patch] %s skipped: changed call/entry or relay out of range\n", name);
        munmap(memory, page_size);
        return false;
    }

    Address pages[max_patch_count*2]{};
    std::size_t page_count = 0;
    for (std::size_t index = 0; index < patch_count; ++index) {
        const auto& patch = patches[index];
        const auto first = patch.address-patch.address%page_size;
        const auto last_byte = patch.address+patch.size-1;
        const auto last = last_byte-last_byte%page_size;
        for (auto page = first; ; page += page_size) {
            if (page < image.base || !dst::mapped(image, page-image.base, page_size, PF_R | PF_X, PF_W)) {
                std::fprintf(stderr, "[fl_server_patch] %s skipped: patch page is not main ELF RX\n", name);
                munmap(memory, page_size);
                return false;
            }
            bool present = false;
            for (std::size_t i = 0; i < page_count; ++i) if (pages[i] == page) present = true;
            if (!present) pages[page_count++] = page;
            if (page == last) break;
        }
    }
    __builtin___clear_cache(reinterpret_cast<char*>(memory), reinterpret_cast<char*>(memory+gateway_used));
    if (mprotect(memory, page_size, PROT_READ | PROT_EXEC) != 0) {
        error(name, "seal gateway and relays");
        munmap(memory, page_size);
        return false;
    }
    for (std::size_t i = 0; i < page_count; ++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]), page_size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
            error(name, "make patch page writable");
            restore_pages(pages, i, page_size, name);
            munmap(memory, page_size);
            return false;
        }
    }
    if (find_detail::read<Address>(targets.get(Symbol::manager_slot)) != 0) {
        std::fprintf(stderr, "[fl_server_patch] %s skipped: network manager initialized before transaction\n", name);
        restore_pages(pages, page_count, page_size, name);
        munmap(memory, page_size);
        return false;
    }
    for (std::size_t index = 0; index < patch_count; ++index) {
        const auto& patch = patches[index];
        if (std::memcmp(reinterpret_cast<const void*>(patch.address), patch.before, patch.size) != 0) {
            std::fprintf(stderr, "[fl_server_patch] %s skipped: code changed before transaction\n", name);
            restore_pages(pages, page_count, page_size, name);
            munmap(memory, page_size);
            return false;
        }
    }
    if (light) {
        find_detail::configure_light(reinterpret_cast<find_detail::LightQuery>(memory));
    } else if (registered) {
        find_detail::configure_registered(reinterpret_cast<find_detail::RegisteredQuery>(memory));
    } else if (!call_only) {
        find_detail::configure(reinterpret_cast<find_detail::Query>(memory),
            reinterpret_cast<find_detail::Allocate>(targets.get(Symbol::game_new)),
            reinterpret_cast<find_detail::Release>(targets.get(Symbol::game_delete)),
            reinterpret_cast<find_detail::SortPartition>(targets.get(Symbol::sort_partition)),
            reinterpret_cast<find_detail::SortFinish>(targets.get(Symbol::sort_finish)));
    }
    for (std::size_t index = 0; index < patch_count; ++index) {
        const auto& patch = patches[index];
        std::memcpy(reinterpret_cast<void*>(patch.address), patch.after, patch.size);
        __builtin___clear_cache(reinterpret_cast<char*>(patch.address), reinterpret_cast<char*>(patch.address+patch.size));
    }
    restore_pages(pages, page_count, page_size, name);
    return true; // NODELETE library and retained gateway until process exit.
}

struct ApiCall {
    Address site, original, replacement;
    const unsigned char* arguments = nullptr;
    std::size_t argument_size = 0;
    const unsigned char* suffix = nullptr;
    std::size_t suffix_size = 0;
};

bool install_api_calls(const dst::Image& image, const find_detail::Targets& targets,
                       const char* name, const ApiCall* calls, std::size_t count)
{
    const auto page_query = sysconf(_SC_PAGESIZE);
    if (count == 0 || count > relay_count || page_query <= 0
        || static_cast<std::size_t>(page_query) < gateway_used) return false;
    const auto page_size = static_cast<std::size_t>(page_query);
    Address first = calls[0].site, last = first;
    for (std::size_t i = 0; i < count; ++i) {
        if (calls[i].suffix_size > max_patch_bytes-5) return false;
        if (calls[i].site < first) first = calls[i].site;
        const auto end = calls[i].site+5+calls[i].suffix_size;
        if (end > last) last = end;
    }
    auto* memory = near_page(page_size, first, last-first);
    if (memory == nullptr) {
        std::fprintf(stderr, "[fl_server_patch] %s skipped: no nearby relay memory\n", name);
        return false;
    }
    Patch patches[max_patch_count]{};
    Address pages[max_patch_count*2]{};
    std::size_t page_count = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& call = calls[i];
        // A null replacement suppresses this native CALL in the same transaction.
        const auto used = call.replacement == 0 ? 0 :
            preserving_relay(memory+relay_offsets[i], call.replacement,
                             call.arguments, call.argument_size);
        if (used > relay_slot_size || !prepare_call(patches[i], call.site, call.original,
                call.replacement == 0 ? call.original : reinterpret_cast<Address>(memory)+relay_offsets[i])) {
            std::fprintf(stderr, "[fl_server_patch] %s skipped: changed CALL or relay out of range\n", name);
            munmap(memory, page_size);
            return false;
        }
        auto& patch = patches[i];
        if (call.replacement == 0) std::memset(patch.after, 0x90, 5);
        if (call.suffix_size != 0) {
            std::memcpy(patch.before+5, reinterpret_cast<const void*>(call.site+5), call.suffix_size);
            std::memcpy(patch.after+5, call.suffix, call.suffix_size);
            patch.size += call.suffix_size;
        }
        const auto last_byte = call.site+patch.size-1;
        const auto last_page = last_byte-last_byte%page_size;
        for (auto page = call.site-call.site%page_size; ; page += page_size) {
            if (page < image.base || !dst::mapped(image, page-image.base, page_size, PF_R | PF_X, PF_W)) {
                std::fprintf(stderr, "[fl_server_patch] %s skipped: CALL page is not main ELF RX\n", name);
                munmap(memory, page_size);
                return false;
            }
            bool present = false;
            for (std::size_t j = 0; j < page_count; ++j) if (pages[j] == page) present = true;
            if (!present) pages[page_count++] = page;
            if (page == last_page) break;
        }
    }
    __builtin___clear_cache(reinterpret_cast<char*>(memory), reinterpret_cast<char*>(memory+gateway_used));
    if (mprotect(memory, page_size, PROT_READ | PROT_EXEC) != 0) {
        error(name, "seal relays");
        munmap(memory, page_size);
        return false;
    }
    for (std::size_t i = 0; i < page_count; ++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]), page_size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
            error(name, "make CALL pages writable");
            restore_pages(pages, i, page_size, name);
            munmap(memory, page_size);
            return false;
        }
    }
    bool ready = find_detail::read<Address>(targets.get(Symbol::manager_slot)) == 0;
    for (std::size_t i = 0; i < count && ready; ++i) {
        ready = std::memcmp(reinterpret_cast<const void*>(patches[i].address), patches[i].before, patches[i].size) == 0;
    }
    if (!ready) {
        std::fprintf(stderr, "[fl_server_patch] %s skipped: code changed or network manager initialized\n", name);
        restore_pages(pages, page_count, page_size, name);
        munmap(memory, page_size);
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        std::memcpy(reinterpret_cast<void*>(patches[i].address), patches[i].after, patches[i].size);
        __builtin___clear_cache(reinterpret_cast<char*>(patches[i].address),
                                reinterpret_cast<char*>(patches[i].address+patches[i].size));
    }
    restore_pages(pages, page_count, page_size, name);
    return true;
}

bool install_count_query(const dst::Image& image, const find_detail::Targets& targets,
                         Address wrapper)
{
    constexpr auto query_size = sizeof(profile::query_bytes)/sizeof(profile::query_bytes[0]);
    const auto page_query = sysconf(_SC_PAGESIZE);
    if (page_query <= 0 || static_cast<std::size_t>(page_query) < query_size) return false;
    const auto page_size = static_cast<std::size_t>(page_query);
    const auto source = targets.get(Symbol::query);
    auto* memory = near_page(page_size, source, query_size);
    if (memory == nullptr) {
        std::fprintf(stderr, "[fl_server_patch] count-entities-v2 skipped: no nearby query memory\n");
        return false;
    }
    const auto destination = reinterpret_cast<Address>(memory);
    // Copy the installed filtering/helpers, but restore the original entry so
    // this private query does not detour back through the ordinary wrapper.
    std::memcpy(memory, reinterpret_cast<const void*>(source), query_size);
    std::memcpy(memory, endbr, sizeof(endbr));
    std::memcpy(memory+sizeof(endbr), profile::prologue, sizeof(profile::prologue));
    for (const auto& ref : profile::query_refs) {
        // Read live targets: allocator/tag/sort calls may already point at relays.
        const auto target = static_cast<std::int64_t>(source+ref.at+ref.size)
            + find_detail::read<std::int32_t>(source, ref.at+ref.displacement);
        const auto delta = target-static_cast<std::int64_t>(destination+ref.at+ref.size);
        if (delta < std::numeric_limits<std::int32_t>::min()
            || delta > std::numeric_limits<std::int32_t>::max()) {
            std::fprintf(stderr, "[fl_server_patch] count-entities-v2 skipped: query reference out of range\n");
            munmap(memory, page_size);
            return false;
        }
        const auto displacement = static_cast<std::int32_t>(delta);
        std::memcpy(memory+ref.at+ref.displacement, &displacement, sizeof(displacement));
    }
    // Native RDI is the output address. Count directly instead of appending an
    // entity pointer; the loop overwrites flags before its next conditional.
    constexpr unsigned char increment[] = {0x48,0x83,0x07,0x01,0x90};
    std::memcpy(memory+api_profile::count_increment, increment, sizeof(increment));
    // Skip every vector read and both sorts, preserving the native epilogue.
    memory[api_profile::count_sort_entry] = 0xe9;
    constexpr auto tail_delta = static_cast<std::int32_t>(
        api_profile::count_return-api_profile::count_sort_entry-5);
    std::memcpy(memory+api_profile::count_sort_entry+1, &tail_delta, sizeof(tail_delta));
    __builtin___clear_cache(reinterpret_cast<char*>(memory), reinterpret_cast<char*>(memory+query_size));
    if (mprotect(memory, page_size, PROT_READ | PROT_EXEC) != 0) {
        error("count-entities-v2", "seal query");
        munmap(memory, page_size);
        return false;
    }
    // preserving_relay returns the helper's RAX. Pass it straight to Lua;
    // the old vector stays null and its original cleanup takes the empty path.
    constexpr unsigned char result[] = {
        0x48,0x89,0xc6,0x48,0x89,0xef, // mov rsi,rax; mov rdi,rbp
        0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,
    };
    static_assert(sizeof(result) == api_profile::count_push_call-api_profile::count_call-5);
    const auto reserve_site = wrapper+api_profile::count_reserve_call;
    const auto reserve = static_cast<Address>(static_cast<std::int64_t>(reserve_site+5)
        + find_detail::read<std::int32_t>(reserve_site, 1));
    const ApiCall calls[] = {
        {reserve_site, reserve, 0},
        {wrapper+api_profile::count_call, source,
         reinterpret_cast<Address>(&find_detail::query_count), nullptr, 0, result, sizeof(result)},
    };
    find_detail::configure_count(reinterpret_cast<find_detail::Query>(memory));
    if (!install_api_calls(image, targets, "count-entities-v2", calls, 2)) {
        find_detail::configure_count(nullptr);
        munmap(memory, page_size);
        return false;
    }
    return true; // Private query and relays live until process exit (NODELETE).
}

} // namespace

void install_find_entities_patch(const dst::Image& image, const Config& config)
{
    if (!config.find_entities_refactor) {
        FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] find-entities-v2 disabled by feature switch\n");
        return;
    }
    find_detail::Targets targets{};
    if (!find_detail::locate(image, targets)) return;
    if (find_detail::read<Address>(targets.get(Symbol::manager_slot)) != 0) {
        std::fprintf(stderr, "[fl_server_patch] find-entities-v2 skipped: network manager initialized; startup loading required\n");
        return;
    }
    // Resolve supplemental shapes before any query bytes are changed. Each
    // added feature has its own transaction and can stay native independently.
    const auto registered = find_detail::locate_registered(image, targets);
    const auto light = find_detail::locate_light(image, targets);
    const auto apis = find_detail::locate_apis(image, targets);
    Address first_wrapper = 0;
    Address first_native = 0;
    const bool have_first = find_detail::locate_first(image, first_wrapper, first_native);
    Address add_wrapper = 0, insert_tag = 0, remove_wrapper = 0, erase_tag = 0;
    const bool have_add = find_detail::locate_tag_mutation(image, true, add_wrapper, insert_tag);
    const bool have_remove = find_detail::locate_tag_mutation(image, false, remove_wrapper, erase_tag);
    const bool ordinary_installed = install(image, targets, QueryKind::Ordinary, targets.get(Symbol::query), 0, apis.tags);
    if (ordinary_installed) {
        fl_server_patch::log_install("[fl_server_patch] installed find-entities-v2: direct tag equality, per-call cell snapshot reuse, cached-distance sort with native fallback\n");
        if (apis.tags) fl_server_patch::log_install("[fl_server_patch] installed query-tags-v1: ordinary query inline all/any matching\n");
    } else {
        std::fprintf(stderr, "[fl_server_patch] find-entities-v2 skipped: installation failed before changing code\n");
    }
    // Registered shares the allocator/sort configuration published by ordinary.
    if (registered != 0) {
        if (ordinary_installed) {
            if (install(image, targets, QueryKind::Registered, registered, 0, apis.tags)) {
                fl_server_patch::log_install("[fl_server_patch] installed find-registered-v1: per-call cell snapshot reuse, cached-distance sort with native fallback\n");
                if (apis.tags) fl_server_patch::log_install("[fl_server_patch] installed query-tags-v1: registered query inline all/any matching\n");
            }
        } else {
            std::fprintf(stderr, "[fl_server_patch] find-registered-v1 skipped: ordinary query helpers unavailable\n");
        }
    }
    // Light reuses the same allocator pair and nested Scratch scopes.
    if (light != 0) {
        if (ordinary_installed) {
            if (install(image, targets, QueryKind::Light, light)) {
                fl_server_patch::log_install("[fl_server_patch] installed light-at-point-v1: per-call light snapshot reuse, native accumulation and threshold exits\n");
            }
        } else {
            std::fprintf(stderr, "[fl_server_patch] light-at-point-v1 skipped: ordinary query allocators unavailable\n");
        }
    }
    if (have_first && install(image, targets, QueryKind::FirstTag, first_wrapper, first_native)) {
        fl_server_patch::log_install("[fl_server_patch] installed find-first-tag-v1: direct tag search in native list order, no persistent cache\n");
    }
    if (have_add && install(image, targets, QueryKind::AddTag, add_wrapper, insert_tag)) {
        fl_server_patch::log_install("[fl_server_patch] installed tag-add-v1: invalidate query cache only when native tag count changes\n");
    }
    if (have_remove && install(image, targets, QueryKind::RemoveTag, remove_wrapper, erase_tag)) {
        fl_server_patch::log_install("[fl_server_patch] installed tag-remove-v1: invalidate query cache only when native tag count changes\n");
    }
    if (ordinary_installed && apis.count_wrapper != 0) {
        if (install_count_query(image, targets, apis.count_wrapper)) {
            fl_server_patch::log_install("[fl_server_patch] installed count-entities-v2: direct native-filtered count without result vector or sorting\n");
        }
    }
    if (apis.client_list != 0) {
        // At the native CALL the list size is [rsp+0x40]. The preserving relay
        // adds an 8-byte return address, nine pushes and 256 XMM-save bytes:
        // 0x40+8+72+256 = 0x190. Use only a bounded capacity hint; filtering,
        // host removal, Lua fields and the native result order stay unchanged.
        constexpr unsigned char list_arguments[] = {
            0x48,0x8b,0xb4,0x24,0x90,0x01,0,0, // mov rsi,[rsp+0x190]
            0x48,0x81,0xfe,0x00,0x10,0,0,      // cmp rsi,4096
            0x76,0x02,0x31,0xf6,               // jbe +2; xor esi,esi
        };
        constexpr unsigned char record_arguments[] = {0xba,24,0,0,0}; // mov edx,24
        const ApiCall calls[] = {
            {apis.client_list+api_profile::client_list_create, apis.create_table, apis.create_table,
             list_arguments, sizeof(list_arguments)},
            {apis.client_record+api_profile::client_record_create, apis.create_table, apis.create_table,
             record_arguments, sizeof(record_arguments)},
        };
        if (install_api_calls(image, targets, "client-table-v1", calls, 2)) {
            fl_server_patch::log_install("[fl_server_patch] installed client-table-v1: pre-sized fresh Lua list and player tables\n");
        }
    }
    if (ordinary_installed && apis.path_wrapper != 0) {
        find_detail::configure_path(apis.path_fetch, apis.path_copy);
        const ApiCall calls[] = {
            {apis.path_fetch+api_profile::path_copy_call, apis.path_copy,
             reinterpret_cast<Address>(&find_detail::copy_path)},
            {apis.path_wrapper+api_profile::path_release_call, targets.get(Symbol::game_delete),
             reinterpret_cast<Address>(&find_detail::release_path)},
            {apis.path_wrapper+api_profile::path_fetch_call, apis.path_fetch,
             reinterpret_cast<Address>(&find_detail::fetch_path)},
        };
        if (install_api_calls(image, targets, "path-result-v1", calls, 3)) {
            fl_server_patch::log_install("[fl_server_patch] installed path-result-v1: bounded small-path snapshot buffers with native allocation fallback\n");
        }
    }
}

} // namespace fl_server_patch
