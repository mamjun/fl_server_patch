#include "sleepers.hpp"
#include "sleepers_reference_check.hpp"
#include "diagnostics.hpp"
#include "native_call_sites.hpp"
#include "patch_locator.hpp"

#include <algorithm>

namespace fl_server_patch::sleepers {
namespace {
namespace loc = dst::locator;
using sync_detail::Symbol;
using namespace refs;

loc::Reference edge(std::size_t operand, refs::Node target)
{
    return {operand, operand + 4, 4, target};
}
loc::Reference manager_slot(std::size_t operand)
{
    return {operand, operand + 4, 4, -1, PF_R | PF_W, PF_X, sizeof(Address)};
}

bool locate(const dst::Image& image, const sync_detail::SearchRoots& roots, const sync_detail::Targets* maps, std::vector<Address>& functions)
{
    if (!roots.sleep_root || (maps && !roots.sleep_check)) return false;
    using loc::prepare;
    std::vector<loc::Node> nodes{
        {&refs::shape(Root), {manager_slot(7), edge(0x32, Children)}, false, roots.sleep_root},
        {&refs::shape(Children), {edge(0x59, Wake), edge(0x75, Children)}},
        {&refs::shape(Wake), {edge(0x1f5, GameDelete), edge(0x36e, State)}},
        {&refs::shape(State), {edge(0xe2, LuaGetfield), edge(0x101, LuaPushnumber)}},
        {&refs::shape(GameDelete), {}},
        {&refs::shape(LuaGetfield), {edge(0x2e, StrlenPlt), edge(0x7d, StackFailPlt)}},
        {&refs::shape(LuaPushnumber), {}},
        {&refs::shape(StrlenPlt), {}},
        {&refs::shape(StackFailPlt), {}},
    };
    if (maps) {
        nodes[Root].refs.push_back(edge(0x4d, SetMask));
        nodes[Children].refs.push_back(edge(0xa1, SetMask));
        nodes.insert(nodes.end(), {
            {&refs::shape(Check), {edge(0x52b, Root), edge(0x647, Setup)}, false, roots.sleep_check},
            {&refs::shape(Setup), {edge(0x5a4, Predicate), edge(0x6db, History), edge(0x74e, Execute)}},
            {&refs::shape(Execute), {edge(0x4b, Wake)}},
            {&refs::shape(History), {edge(0x624, Predicate), edge(0xadc, Predicate)}},
            {&refs::shape(Predicate), {edge(0xac, Distance), edge(0xcb, SetBits), edge(0x114, SetMask),
                                            edge(0x15d, SetBits), edge(0x1b5, Distance)}},
            {&refs::shape(Distance), {}},
            {&refs::shape(SetBits), {manager_slot(0x33), edge(0x46, ChangeMask)}},
            {&refs::shape(SetMask), {manager_slot(0x2b), edge(0x3e, ChangeMask)}},
            {&refs::shape(ChangeMask), {edge(0x4c, Erase), edge(0x83, Insert)}},
            {&refs::shape(Erase), {edge(8, Compare), edge(0x29, Find)}},
            {&prepare(sync_profile::map_insert_bytes), {}, false, maps->get(Symbol::map_insert)},
            {&prepare(sync_profile::map_find_bytes), {}, false, maps->get(Symbol::map_find)},
            {&prepare(sync_profile::map_compare_bytes), {}, false, maps->get(Symbol::map_compare)},
        });
    }
    loc::Failure failure;
    if (!loc::resolve(image, nodes, functions, failure)) {
        std::fprintf(stderr, "[fl_server_patch] sleepers profile node %zu +0x%zx: %s\n",
                     failure.node, failure.displacement, loc::status_name(failure.status));
        return false;
    }
    if (!refs::verify(image, functions, nodes, maps)) {
        std::fprintf(stderr, "[fl_server_patch] sleepers reference target mismatch\n");
        return false;
    }
    Address slot;
    if (!loc::reference(image, functions[Root], *nodes[Root].shape, manager_slot(7), slot) ||
        sync_detail::read<Address>(slot) != 0) return false;
    if (maps) {
        Address bits_slot, mask_slot, leave;
        const loc::Reference setup_leave{0x726, 0x72a};
        if (slot != maps->get(Symbol::manager_slot) ||
            !loc::reference(image, functions[SetBits], *nodes[SetBits].shape, manager_slot(0x33), bits_slot) ||
            !loc::reference(image, functions[SetMask], *nodes[SetMask].shape, manager_slot(0x2b), mask_slot) ||
            slot != bits_slot || slot != mask_slot ||
            !loc::reference(image, functions[Setup], *nodes[Setup].shape, setup_leave, leave) ||
            leave != maps->get(Symbol::profile_leave)) return false;
    }
    return true;
}

struct Redirect {
    Address original, callback;
    std::vector<Address> sites;
    std::size_t setter_prefix = 0;
    bool use_absolute_relay = false;
};

bool redirect(const dst::Image& image, const std::vector<Redirect>& calls)
{
    constexpr std::size_t stride = 448;
    constexpr std::size_t absolute_stride = 32;
    const long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) return false;
    const auto size = static_cast<std::size_t>(page);
    std::size_t required = 0;
    Address relay_site = 0;
    for (const auto& call : calls) {
        required += call.use_absolute_relay ? absolute_stride : call.setter_prefix + stride;
        if (relay_site == 0 && !call.sites.empty()) relay_site = call.sites.front();
    }
    if (required > size || relay_site == 0) return false;
    auto* relays = required == 0 ? nullptr : native_patch::near_page(relay_site, size);
    if (required != 0 && !relays) return false;
    auto* entry = relays;
    std::vector<native_patch::Patch> patches;
    std::vector<Address> pages;
    for (const auto& call : calls) {
        if (call.use_absolute_relay) {
            if (native_patch::absolute_relay(entry, call.callback) > absolute_stride) {
                if (relays) munmap(relays, size);
                return false;
            }
        } else {
            // Both matched prefixes are position independent, including
            // their RET and the short JNE to the relay continuation.
            if (call.setter_prefix)
                std::memcpy(entry, reinterpret_cast<const void*>(call.original), call.setter_prefix);
            if (native_patch::preserving_relay(entry + call.setter_prefix, call.callback) > stride) {
                if (relays) munmap(relays, size);
                return false;
            }
        }
        for (auto site : call.sites) {
            native_patch::Patch patch;
            const auto destination = reinterpret_cast<Address>(entry);
            if (!native_patch::prepare(patch, site, call.original, destination)) {
                if (relays) munmap(relays, size);
                return false;
            }
            patches.push_back(patch);
            for (auto byte : {site, site + 4}) {
                const auto start = byte - byte % size;
                if (start < image.base || !dst::mapped(image, start - image.base, size, PF_R | PF_X, PF_W)) {
                    if (relays) munmap(relays, size);
                    return false;
                }
                if (std::find(pages.begin(), pages.end(), start) == pages.end()) pages.push_back(start);
            }
        }
        entry += call.use_absolute_relay ? absolute_stride : call.setter_prefix + stride;
    }
    if (required != 0 && mprotect(relays, size, PROT_READ | PROT_EXEC) != 0) { munmap(relays, size); return false; }
    for (std::size_t i = 0; i < pages.size(); ++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]), size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
            native_patch::restore(pages.data(), i, size);
            if (relays) munmap(relays, size);
            return false;
        }
    }
    for (const auto& p : patches) std::memcpy(reinterpret_cast<void*>(p.address), p.after, sizeof(p.after));
    native_patch::restore(pages.data(), pages.size(), size);
    return true;
}
} // namespace

const dst::locator::PreparedPattern& root_shape(bool check)
{
    return refs::shape(check ? refs::Check : refs::Root);
}

void install(const dst::Image& image, const sync_detail::SearchRoots& roots, bool awake_index, const sync_detail::Targets* maps)
{
    std::vector<Address> f;
    if (!locate(image, roots, maps, f)) {
        if (!maps || !awake_index || !locate(image, roots, nullptr, f)) {
            std::fprintf(stderr, "[fl_server_patch] sleepers skipped: profile or startup state mismatch\n");
            return;
        }
        maps = nullptr;
    }
    Native api{};
    api.wake = reinterpret_cast<decltype(api.wake)>(f[Wake]);
    std::vector<Redirect> calls{{f[Wake], reinterpret_cast<Address>(&wake_child), {f[Children] + 0x58}, 0, true}};
    if (maps) {
        api.network_slot = maps->get(Symbol::manager_slot);
        api.change_mask = reinterpret_cast<decltype(api.change_mask)>(f[ChangeMask]);
        api.profile_leave = reinterpret_cast<decltype(api.profile_leave)>(maps->get(Symbol::profile_leave));
        api.root = reinterpret_cast<decltype(api.root)>(f[Root]);
        api.setup = reinterpret_cast<decltype(api.setup)>(f[Setup]);
        api.execute = reinterpret_cast<decltype(api.execute)>(f[Execute]);
        api.erase = reinterpret_cast<decltype(api.erase)>(f[Erase]);
        api.insert = reinterpret_cast<decltype(api.insert)>(f[Insert]);
        calls.insert(calls.end(), {
            {f[Root], reinterpret_cast<Address>(&visit_root), {f[Check] + 0x52a}},
            {f[Setup], reinterpret_cast<Address>(&setup), {f[Check] + 0x646}},
            {maps->get(Symbol::profile_leave), reinterpret_cast<Address>(&finish_setup), {f[Setup] + 0x725}},
            {f[Execute], reinterpret_cast<Address>(&execute), {f[Setup] + 0x74d}},
            {f[SetMask], reinterpret_cast<Address>(&change_mask),
             {f[Root] + 0x4c, f[Children] + 0xa0, f[Predicate] + 0x113}, 0x28},
            {f[SetBits], reinterpret_cast<Address>(&change_mask),
             {f[Predicate] + 0xca, f[Predicate] + 0x15c}, 0x30},
        });
    }
    configure(api, awake_index);
    if (redirect(image, calls))
        log_install("[fl_server_patch] installed sleepers-v1: sleep_awake_index=%d sleep_candidate_batch=%d\n",
                    awake_index, maps != nullptr);
    else std::fprintf(stderr, "[fl_server_patch] sleepers skipped: could not install call sites\n");
}
} // namespace fl_server_patch::sleepers
