#include "patch_locator.hpp"
#include "diagnostics.hpp"
#include "sync_search.hpp"

#include <cstdio>

namespace fl_server_patch::sync_detail {
namespace {

using sync_profile::Kind;
using sync_profile::Pattern;

bool valid_address(const dst::Image& image, Address address, Kind kind)
{
    if (address < image.base) return false;
    const auto flags = kind == Kind::Executable ? PF_R | PF_X
        : kind == Kind::Writable ? PF_R | PF_W : PF_R;
    return dst::mapped(image, address - image.base, kind == Kind::Writable ? 8 : 1,
                       flags, kind == Kind::Executable ? PF_W : 0);
}

bool matches(const dst::Image& image, Address address, const Pattern& pattern)
{
    return dst::locator::matches(image, address, dst::locator::prepare(pattern.bytes, pattern.size));
}

const Pattern& pattern_for(Symbol symbol)
{
    // All callers pass symbols with a generated function profile.
    for (const auto& p : sync_profile::patterns) {
        if (p.symbol == symbol) return p;
    }
    return sync_profile::patterns[0];
}

Address relative(Address instruction, std::size_t displacement, std::size_t size)
{
    const auto delta = read<std::int32_t>(instruction, displacement);
    return static_cast<Address>(static_cast<std::intptr_t>(instruction + size) + delta);
}

} // namespace

bool locate(const dst::Image& image, const SearchRoots& roots, Targets& targets)
{
    if (image.headers == nullptr) {
        std::fprintf(stderr, "[fl_server_patch] sync-query-v1 skipped: no main ELF image\n");
        return false;
    }
    Targets result{};
    // Small shared helpers are resolved through references, not ambiguous scans
    // for a generic return-0, return-1, or tail-jump function.
    for (std::size_t i = 0; i < roots.sync.size(); ++i) {
        const auto symbol = root_symbols[i];
        const auto& p = pattern_for(symbol);
        const Address address = roots.sync[i];
        if (address == 0) {
            std::fprintf(stderr, "[fl_server_patch] sync-query-v1 skipped: %s signature missing/ambiguous\n", p.name);
            return false;
        }
        result.addresses[static_cast<std::size_t>(symbol)] = address;
    }

    bool checked[sizeof(sync_profile::patterns) / sizeof(sync_profile::patterns[0])]{};
    std::size_t remaining = sizeof(checked) / sizeof(checked[0]);
    while (remaining != 0) {
        bool progress = false;
        for (std::size_t i = 0; i < sizeof(checked) / sizeof(checked[0]); ++i) {
            const auto& p = sync_profile::patterns[i];
            const Address address = result.get(p.symbol);
            if (checked[i] || address == 0) continue;
            if (!matches(image, address, p)) {
                std::fprintf(stderr, "[fl_server_patch] sync-query-v1 skipped: %s body/layout mismatch\n", p.name);
                return false;
            }
            for (std::size_t j = 0; j < p.reference_count; ++j) {
                const auto& ref = p.references[j];
                const Address resolved = relative(address + ref.at, ref.displacement, ref.size);
                auto& bound = result.addresses[static_cast<std::size_t>(ref.target)];
                if (!valid_address(image, resolved, ref.kind) || (bound != 0 && bound != resolved)) {
                    std::fprintf(stderr, "[fl_server_patch] sync-query-v1 skipped: inconsistent %s reference at +0x%zx\n",
                                 p.name, ref.at);
                    return false;
                }
                bound = resolved;
            }
            checked[i] = true;
            --remaining;
            progress = true;
        }
        if (!progress) {
            std::fprintf(stderr, "[fl_server_patch] sync-query-v1 skipped: unresolved profile graph\n");
            return false;
        }
    }
    const Address query = result.get(Symbol::query);
    result.source_lines.profile_enter = read<unsigned int>(query, 0x007);
    result.source_lines.construction_to_active = read<unsigned int>(query, 0x196);
    result.source_lines.construction_to_other = read<unsigned int>(query, 0x51e);
    result.source_lines.destruction = read<unsigned int>(query, 0x2ef);
    result.construction_thunk = roots.thunks[0];
    result.destruction_thunk = roots.thunks[1];
    result.dead_thunk = roots.thunks[2];
    if (!matches_thunk(image, result.construction_thunk, result.get(Symbol::construction))
        || !matches_thunk(image, result.destruction_thunk, result.get(Symbol::destruction))
        || !matches_thunk(image, result.dead_thunk, result.get(Symbol::entity_dead))) {
        std::fprintf(stderr, "[fl_server_patch] sync-query-v1 skipped: this-adjusting thunk missing or ambiguous\n");
        return false;
    }
    targets = result;
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] matched sync-query-v1: query=%p manager_slot=%p\n",
                 reinterpret_cast<void*>(result.get(Symbol::query)),
                 reinterpret_cast<void*>(result.get(Symbol::manager_slot)));
    return true;
}

} // namespace fl_server_patch::sync_detail
