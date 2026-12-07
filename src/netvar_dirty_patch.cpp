#include "netvar_dirty.hpp"
#include "netvar_dirty_detail.hpp"
#include "netvar_dirty_profile.hpp"
#include "native_call_relay.hpp"
#include "patch_locator.hpp"
#include "diagnostics.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {
using netvar_dirty::Address;
namespace profile = netvar_dirty_profile;
constexpr std::size_t set_slot = 64;
constexpr std::size_t count = netvar_dirty::hook_count;
static_assert(sizeof(profile::entries) / sizeof(profile::entries[0]) == count);
static_assert(sizeof(profile::types) / sizeof(profile::types[0]) == netvar_dirty::type_count);

template<class T> T read(Address address)
{
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
    return value;
}
const dst::locator::PreparedPattern& prepare(const profile::Pattern& p)
{
    return dst::locator::prepare(p.bytes, p.size);
}
bool reference(const dst::Image& image, Address source, const profile::Pattern& p,
               profile::Ref r, Address& target, std::size_t size, bool code)
{
    const dst::locator::Reference ref{r.displacement, r.next, 4, -1,
        static_cast<ElfW(Word)>(code ? PF_R | PF_X : PF_R),
        static_cast<ElfW(Word)>(code ? PF_W : 0), size};
    return dst::locator::reference(image, source, prepare(p), ref, target);
}

struct Targets {
    std::array<Address, count> entries{};
    std::array<Address, netvar_dirty::type_count> tables{};
    netvar_dirty::Native api;
};

bool locate(const dst::Image& image, Targets& targets)
{
    for (std::size_t i = 0; i < count; ++i) {
        const auto& p = profile::entries[i];
        targets.entries[i] = dst::locator::unique(image, prepare(p.shape));
        if (!targets.entries[i]) {
            std::fprintf(stderr, "[fl_server_patch] netvar-dirty-v1 skipped: %s missing/ambiguous\n", p.name);
            return false;
        }
    }
    for (std::size_t i = 0; i < netvar_dirty::type_count; ++i) {
        const auto& p = profile::types[i];
        const auto ctor = dst::locator::unique(image, prepare(p.constructor), [&](Address candidate) {
            Address label = 0;
            if (!reference(image, candidate, p.constructor, p.label, label, sizeof(Address), false)) return false;
            const auto name = read<Address>(label);
            const auto size = std::strlen(p.name) + 1;
            return name >= image.base && dst::mapped(image, name - image.base, size, PF_R, PF_W)
                && std::memcmp(reinterpret_cast<const void*>(name), p.name, size) == 0;
        });
        Address table = 0;
        if (!ctor || !reference(image, ctor, p.constructor, p.table, table, 72, false)) {
            std::fprintf(stderr, "[fl_server_patch] netvar-dirty-v1 skipped: %s constructor/table mismatch\n", p.name);
            return false;
        }
        targets.tables[i] = table;
        // The unmodified set_local must preserve both dirty bits.
        constexpr std::size_t slots[] = {set_slot, 56};
        for (std::size_t j = 0; j < 2; ++j) {
            const auto method = read<Address>(table + slots[j]);
            if (!dst::locator::matches(image, method, prepare(p.methods[j]))) {
                std::fprintf(stderr, "[fl_server_patch] netvar-dirty-v1 skipped: %s slot %zu mismatch\n", p.name, slots[j]);
                return false;
            }
            if (j == 0) targets.api.setters[i] = reinterpret_cast<netvar_dirty::Setter>(method);
        }
    }
    const auto encode = targets.entries[static_cast<std::size_t>(netvar_dirty::Hook::encode)];
    const auto pristine = targets.entries[static_cast<std::size_t>(netvar_dirty::Hook::pristine)];
    Address write_zero = 0, write_one = 0;
    struct Helper { profile::Ref ref; Address* value; };
    const Helper helpers[] = {{profile::write_zero, &write_zero},
        {profile::write_one, &write_one}, {profile::set_used, &targets.api.set_used},
        {profile::tree_next, &targets.api.tree_next}, {profile::logger, &targets.api.logger}};
    for (const auto& h : helpers) {
        if (!reference(image, encode, profile::entries[0].shape, h.ref, *h.value, 4, true)
            || read<std::uint32_t>(*h.value) != 0xfa1e0ff3U) return false;
    }
    // The batched marker writer depends on these native stream fields and bit
    // order. Validate both writer bodies and their shared capacity helper once.
    Address one_capacity = 0;
    if (!dst::locator::matches(image, write_zero, prepare(profile::zero_writer))
        || !dst::locator::matches(image, write_one, prepare(profile::one_writer))
        || !reference(image, write_zero, profile::zero_writer, profile::reserve_from_zero,
                      targets.api.reserve_bits, 4, true)
        || !reference(image, write_one, profile::one_writer, profile::reserve_from_one,
                      one_capacity, 4, true)
        || one_capacity != targets.api.reserve_bits
        || !dst::locator::matches(image, targets.api.reserve_bits, prepare(profile::bit_capacity))) return false;
    const auto event_index = static_cast<std::size_t>(netvar_dirty::Hook::local_events);
    const auto event_entry = targets.entries[event_index];
    const auto& event_shape = profile::entries[event_index].shape;
    struct EventHelper { profile::Ref ref; const profile::Pattern* shape; Address* value; };
    const EventHelper event_helpers[] = {
        {profile::event_insert, &profile::event_insert_body, &targets.api.event_insert},
        {profile::event_emit, &profile::event_emit_body, &targets.api.event_emit},
        {profile::event_destroy, &profile::event_destroy_body, &targets.api.event_destroy}};
    for (const auto& helper : event_helpers) {
        if (!reference(image, event_entry, event_shape, helper.ref, *helper.value, 4, true)
            || read<std::uint32_t>(*helper.value) != 0xfa1e0ff3U
            || !dst::locator::matches(image, *helper.value, prepare(*helper.shape))) return false;
    }
    Address event_next = 0;
    if (!reference(image, event_entry, event_shape, profile::event_tree_next, event_next, 4, true)
        || event_next != targets.api.tree_next) return false;
    Address manager = 0;
    if (!reference(image, encode, profile::entries[0].shape, profile::logger_slot,
                   targets.api.logger_slot, sizeof(Address), false)
        || !reference(image, pristine, profile::entries[2].shape, profile::manager_slot,
                      manager, sizeof(Address), false)) return false;
    if (read<Address>(manager) != 0) {
        std::fprintf(stderr, "[fl_server_patch] netvar-dirty-v1 skipped: startup loading required\n");
        return false;
    }
    return true;
}

bool relative(Address next, Address target, std::int32_t& delta)
{
    const auto value = static_cast<std::int64_t>(target) - static_cast<std::int64_t>(next);
    if (value < std::numeric_limits<std::int32_t>::min()
        || value > std::numeric_limits<std::int32_t>::max()) return false;
    delta = static_cast<std::int32_t>(value);
    return true;
}

unsigned char* near_page(const Targets& targets, std::size_t page_size, std::size_t size)
{
    constexpr Address step = 16 * 1024 * 1024;
    const auto aligned = targets.entries[0] - targets.entries[0] % page_size;
    for (Address i = 1; i <= 64; ++i) for (unsigned int direction = 0; direction < 2; ++direction) {
        const auto distance = i * step;
        if ((!direction && aligned > std::numeric_limits<Address>::max() - distance)
            || (direction && aligned < distance + size)) continue;
        const auto hint = direction ? aligned - distance : aligned + distance;
        auto* memory = mmap(reinterpret_cast<void*>(hint), size, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (memory == MAP_FAILED) continue;
        const auto first = reinterpret_cast<Address>(memory), last = first + size - 1;
        bool fits = true;
        for (const auto entry : targets.entries) {
            std::int32_t delta;
            if (!relative(entry + 5, first, delta) || !relative(entry + 5, last, delta)) { fits = false; break; }
        }
        if (fits) return static_cast<unsigned char*>(memory);
        munmap(memory, size);
    }
    return nullptr;
}

std::size_t jump(unsigned char* output, Address target)
{
    constexpr unsigned char opcode[] = {0xff, 0x25, 0, 0, 0, 0};
    std::memcpy(output, opcode, sizeof(opcode));
    std::memcpy(output + sizeof(opcode), &target, sizeof(target));
    return sizeof(opcode) + sizeof(target);
}

struct Page { Address address; int protection; };
bool add_pages(const dst::Image& image, std::vector<Page>& pages, Address address,
               std::size_t size, std::size_t page_size)
{
    if (address < image.base || !dst::mapped(image, address - image.base, size, PF_R)) return false;
    const auto first = address - address % page_size;
    const auto last = address + size - 1;
    for (auto page = first; page <= last; page += page_size) {
        if (std::any_of(pages.begin(), pages.end(), [page](const Page& p) { return p.address == page; })) continue;
        int protection = 0;
        for (ElfW(Half) i = 0; i < image.count; ++i) {
            const auto& h = image.headers[i];
            if (h.p_type != PT_LOAD) continue;
            const auto begin = image.base + h.p_vaddr;
            const auto end = begin + h.p_memsz;
            if (page < begin - begin % page_size || page >= end) continue;
            if (h.p_flags & PF_R) protection |= PROT_READ;
            if (h.p_flags & PF_W) protection |= PROT_WRITE;
            if (h.p_flags & PF_X) protection |= PROT_EXEC;
        }
        // The loader has already made GNU_RELRO pages read-only. ELF PT_LOAD
        // flags alone would incorrectly restore these vtable pages writable.
        for (ElfW(Half) i = 0; i < image.count; ++i) {
            const auto& h = image.headers[i];
            if (h.p_type != PT_GNU_RELRO) continue;
            const auto begin = image.base + h.p_vaddr;
            const auto end = begin + h.p_memsz;
            if (page >= begin - begin % page_size && page < end - end % page_size)
                protection &= ~PROT_WRITE;
        }
        if ((protection & PROT_READ) == 0) return false;
        pages.push_back({page, protection});
    }
    return true;
}
void restore(const std::vector<Page>& pages, std::size_t count_pages, std::size_t page_size)
{
    for (std::size_t i = 0; i < count_pages; ++i)
        if (mprotect(reinterpret_cast<void*>(pages[i].address), page_size, pages[i].protection) != 0) {
            std::fprintf(stderr, "[fl_server_patch] netvar-dirty-v1 failed restoring page protection; aborting startup\n");
            _exit(EXIT_FAILURE);
        }
}

bool install(const dst::Image& image, Targets& targets)
{
    const auto query = sysconf(_SC_PAGESIZE);
    if (query <= 0) return false;
    const auto page_size = static_cast<std::size_t>(query);
    constexpr std::size_t stride = 640, relay_offset = 64;
    const auto size = (stride * count + page_size - 1) / page_size * page_size;
    auto* memory = near_page(targets, page_size, size);
    if (!memory) return false;
    std::array<std::array<unsigned char, 16>, count> replacements{};
    std::vector<Page> pages;
    const auto& callbacks = netvar_dirty::hook_callbacks();
    for (std::size_t i = 0; i < count; ++i) {
        const auto& p = profile::entries[i];
        const auto at = targets.entries[i] + p.offset;
        auto* trampoline = memory + i * stride;
        auto* relay = trampoline + relay_offset;
        // Prefixes end at whole instructions and contain no relative operands.
        // They are generated/checked from the same bodies used for location.
        std::memcpy(trampoline, native_patch::endbr, sizeof(native_patch::endbr));
        std::memcpy(trampoline + 4, reinterpret_cast<void*>(at), p.displaced);
        trampoline[4 + p.displaced] = 0x3e; // NOTRACK continuation inside native body.
        jump(trampoline + 5 + p.displaced, at + p.displaced);
        // The native encode and post callers use the ordinary return ABI.
        const auto hook = static_cast<netvar_dirty::Hook>(i);
        const auto used = (hook == netvar_dirty::Hook::encode || hook == netvar_dirty::Hook::post)
            ? jump(relay, callbacks[i]) : native_patch::preserving_relay(relay, callbacks[i]);
        std::int32_t delta;
        if (p.displaced > replacements[i].size() || relay_offset + used > stride
            || !relative(at + 5, reinterpret_cast<Address>(relay), delta)
            || !add_pages(image, pages, at, p.displaced, page_size)) {
            munmap(memory, size);
            return false;
        }
        targets.api.original[i] = reinterpret_cast<Address>(trampoline);
        replacements[i].fill(0x90);
        replacements[i][0] = 0xe9;
        std::memcpy(replacements[i].data() + 1, &delta, sizeof(delta));
    }
    for (const auto table : targets.tables)
        if (!add_pages(image, pages, table + set_slot, sizeof(netvar_dirty::Setter), page_size)) { munmap(memory, size); return false; }
    __builtin___clear_cache(reinterpret_cast<char*>(memory), reinterpret_cast<char*>(memory + size));
    if (mprotect(memory, size, PROT_READ | PROT_EXEC) != 0) { munmap(memory, size); return false; }
    // Prepare every page before publishing any callback or patching native code.
    std::size_t writable = 0;
    for (const auto& page : pages) {
        if (mprotect(reinterpret_cast<void*>(page.address), page_size, page.protection | PROT_WRITE) != 0) {
            restore(pages, writable, page_size);
            munmap(memory, size);
            return false;
        }
        ++writable;
    }
    netvar_dirty::configure(targets.api);
    const auto& setters = netvar_dirty::setter_callbacks();
    for (std::size_t i = 0; i < targets.tables.size(); ++i) {
        std::memcpy(reinterpret_cast<void*>(targets.tables[i] + set_slot), &setters[i], sizeof(setters[i]));
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto at = targets.entries[i] + profile::entries[i].offset;
        const auto displaced = profile::entries[i].displaced;
        std::memcpy(reinterpret_cast<void*>(at), replacements[i].data(), displaced);
        __builtin___clear_cache(reinterpret_cast<char*>(at), reinterpret_cast<char*>(at + displaced));
    }
    restore(pages, pages.size(), page_size);
    return true; // Executable relays retained until exit; the library is NODELETE.
}
} // namespace

void install_netvar_dirty_index(const dst::Image& image, const Config& config)
{
    if (!config.netvar_dirty_index) return;
    Targets targets{};
    if (!locate(image, targets)) {
        std::fprintf(stderr, "[fl_server_patch] netvar-dirty-v1 skipped: native profile not accepted\n");
        return;
    }
    if (!install(image, targets)) {
        std::fprintf(stderr, "[fl_server_patch] netvar-dirty-v1 skipped: installation failed before native writes\n");
        return;
    }
    log_install("[fl_server_patch] installed netvar-dirty-v1: 15 native set hooks, indexed delta encoding and local events\n");
}
} // namespace fl_server_patch
