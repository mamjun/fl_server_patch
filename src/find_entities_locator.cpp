#include "patch_locator.hpp"
#include "diagnostics.hpp"
#include "find_entities_detail.hpp"
#include "find_entities_extra_profile.hpp"
#include "find_entities_tag_profile.hpp"
#include "find_entities_light_profile.hpp"
#include "find_entities_api_profile.hpp"

#include <cstdio>

namespace fl_server_patch::find_detail {
namespace {

using find_profile::Kind;
using find_profile::Pattern;
namespace extra = find_extra_profile;

template <std::size_t N>
bool extra_matches(const dst::Image& image, Address address, const dst::signatures::HexPattern<N>& pattern)
{
    return dst::locator::matches(image, address, dst::locator::prepare(pattern.bytes));
}

template <std::size_t N>
Address find_extra(const dst::Image& image, const dst::signatures::HexPattern<N>& pattern)
{
    return dst::locator::unique(image, dst::locator::prepare(pattern.bytes));
}

Address relative_target(Address instruction, std::size_t displacement, std::size_t size)
{
    return static_cast<Address>(static_cast<std::int64_t>(instruction+size)
        + read<std::int32_t>(instruction, displacement));
}

template <std::size_t N, std::size_t R>
bool api_matches(const dst::Image& image, Address address,
                 const dst::signatures::HexPattern<N>& pattern,
                 const find_api_profile::Reference (&references)[R], const Targets& targets)
{
    if (!extra_matches(image, address, pattern)) return false;
    Address groups[R]{};
    for (const auto& ref : references) {
        if (ref.size == 0) continue; // Leaf helper sentinel.
        if (ref.group >= R) return false;
        const auto target = relative_target(address+ref.at, ref.displacement, ref.size);
        const auto flags = ref.kind == Kind::Executable ? PF_R | PF_X
            : ref.kind == Kind::Writable ? PF_R | PF_W : PF_R;
        if (target < image.base || !dst::mapped(image, target-image.base, 1, flags,
                                              ref.kind == Kind::Executable ? PF_W : 0)
            || (groups[ref.group] != 0 && groups[ref.group] != target)
            || (ref.shared != Symbol::count && targets.get(ref.shared) != target)) return false;
        groups[ref.group] = target;
    }
    return true;
}

bool indirect_target(const dst::Image& image, Address address)
{
    return address >= image.base && dst::mapped(image, address-image.base, 4, PF_R | PF_X, PF_W)
        && read<std::uint32_t>(address) == 0xfa1e0ff3U;
}

bool matches(const dst::Image& image, Address address, const Pattern& p)
{
    return dst::locator::matches(image, address, dst::locator::prepare(p.bytes, p.size));
}

bool bind_graph(const dst::Image& image, Targets& targets)
{
    constexpr std::size_t count = sizeof(find_profile::patterns)/sizeof(find_profile::patterns[0]);
    bool checked[count]{};
    std::size_t remaining = count;
    while (remaining != 0) {
        bool progress = false;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& p = find_profile::patterns[i];
            const auto address = targets.get(p.symbol);
            if (checked[i] || address == 0) continue;
            if (!matches(image, address, p)) {
                std::fprintf(stderr, "[fl_server_patch] find-entities-v2 skipped: %s shape/layout mismatch\n", p.name);
                return false;
            }
            for (std::size_t j = 0; j < p.reference_count; ++j) {
                const auto& r = p.references[j];
                const auto instruction = address + r.at;
                const std::int64_t delta = r.width == 1 ? read<std::int8_t>(instruction, r.displacement)
                                                       : read<std::int32_t>(instruction, r.displacement);
                const auto target = static_cast<Address>(static_cast<std::int64_t>(instruction + r.size) + delta);
                const auto flags = r.kind == Kind::Executable ? PF_R | PF_X
                    : r.kind == Kind::Writable ? PF_R | PF_W : PF_R;
                auto& bound = targets.addresses[static_cast<std::size_t>(r.target)];
                if (target < image.base || !dst::mapped(image, target-image.base, r.kind == Kind::Writable ? 8 : 1,
                                                       flags, r.kind == Kind::Executable ? PF_W : 0)
                    || (bound != 0 && bound != target)) {
                    std::fprintf(stderr, "[fl_server_patch] find-entities-v2 skipped: %s inconsistent reference at +0x%zx\n",
                                 p.name, r.at);
                    return false;
                }
                bound = target;
            }
            checked[i] = true;
            --remaining;
            progress = true;
        }
        if (!progress) {
            std::fprintf(stderr, "[fl_server_patch] find-entities-v2 skipped: unresolved helper graph\n");
            return false;
        }
    }
    return true;
}

} // namespace

ApiTargets locate_apis(const dst::Image& image, const Targets& targets)
{
    namespace api = find_api_profile;
    ApiTargets result{};
    const auto count = find_extra(image, api::count_wrapper);
    if (count != 0 && api_matches(image, count, api::count_wrapper, api::count_wrapper_references, targets)
        && relative_target(count+api::count_call, 1, 5) == targets.get(Symbol::query)) {
        result.count_wrapper = count;
    } else {
        std::fprintf(stderr, "[fl_server_patch] count-entities-v1 skipped: wrapper shape/reference mismatch\n");
    }

    const auto all = targets.get(Symbol::ref_3458a0);
    const auto any = targets.get(Symbol::ref_345930);
    if (api_matches(image, all, api::tags_all, api::tags_all_references, targets)
        && api_matches(image, any, api::tags_any, api::tags_any_references, targets)) {
        // Both matched helpers must call the same contains implementation.
        const auto contains = relative_target(all+0x56, 1, 5);
        result.tags = contains == relative_target(any+0x56, 1, 5)
            && api_matches(image, contains, api::tag_contains, api::tag_contains_references, targets);
    }
    if (!result.tags) std::fprintf(stderr, "[fl_server_patch] query-tags-v1 skipped: helper shape/reference mismatch\n");

    const auto list = find_extra(image, api::client_list);
    if (list != 0 && api_matches(image, list, api::client_list, api::client_list_references, targets)) {
        const auto record = relative_target(list+api::client_record_call, 1, 5);
        const auto create = relative_target(list+api::client_list_create, 1, 5);
        if (api_matches(image, record, api::client_record, api::client_record_references, targets)
            && relative_target(record+api::client_record_create, 1, 5) == create
            && indirect_target(image, create)) {
            result.client_list = list;
            result.client_record = record;
            result.create_table = create;
        }
    }
    if (result.client_list == 0) std::fprintf(stderr, "[fl_server_patch] client-table-v1 skipped: shape/reference mismatch\n");

    const auto path = find_extra(image, api::path_wrapper);
    if (path != 0 && api_matches(image, path, api::path_wrapper, api::path_wrapper_references, targets)) {
        const auto fetch = relative_target(path+api::path_fetch_call, 1, 5);
        if (api_matches(image, fetch, api::path_fetch, api::path_fetch_references, targets)) {
            const auto copy = relative_target(fetch+api::path_copy_call, 1, 5);
            if (api_matches(image, copy, api::path_copy, api::path_copy_references, targets)
                && indirect_target(image, fetch) && indirect_target(image, copy)
                && relative_target(path+api::path_release_call, 1, 5) == targets.get(Symbol::game_delete)) {
                result.path_wrapper = path;
                result.path_fetch = fetch;
                result.path_copy = copy;
            }
        }
    }
    if (result.path_wrapper == 0) std::fprintf(stderr, "[fl_server_patch] path-result-v1 skipped: shape/reference mismatch\n");
    return result;
}

Address locate_registered(const dst::Image& image, const Targets& targets)
{
    const auto entry = find_extra(image, extra::registered_query);
    if (entry == 0) {
        std::fprintf(stderr, "[fl_server_patch] find-registered-v1 skipped: query shape missing/ambiguous\n");
        return 0;
    }
    Address groups[extra::reference_groups]{};
    for (const auto& ref : extra::registered_references) {
        const auto target = relative_target(entry+ref.at, ref.displacement, ref.size);
        const auto flags = ref.kind == Kind::Executable ? PF_R | PF_X
            : ref.kind == Kind::Writable ? PF_R | PF_W : PF_R;
        auto& bound = groups[ref.group];
        if (target < image.base || !dst::mapped(image, target-image.base, 1, flags,
                                               ref.kind == Kind::Executable ? PF_W : 0)
            || (bound != 0 && bound != target)
            || (ref.shared != Symbol::count && targets.get(ref.shared) != target)) {
            std::fprintf(stderr, "[fl_server_patch] find-registered-v1 skipped: inconsistent reference at +0x%zx\n", ref.at);
            return 0;
        }
        bound = target;
    }
    return entry;
}

Address locate_light(const dst::Image& image, const Targets& targets)
{
    namespace light = find_light_profile;
    const auto entry = find_extra(image, light::query);
    if (entry == 0) {
        std::fprintf(stderr, "[fl_server_patch] light-at-point-v1 skipped: query shape missing/ambiguous\n");
        return 0;
    }
    Address groups[light::reference_groups]{};
    for (const auto& ref : light::references) {
        const auto target = relative_target(entry+ref.at, ref.displacement, ref.size);
        const auto flags = ref.kind == Kind::Executable ? PF_R | PF_X
            : ref.kind == Kind::Writable ? PF_R | PF_W : PF_R;
        auto& bound = groups[ref.group];
        if (target < image.base || !dst::mapped(image, target-image.base, 1, flags,
                                               ref.kind == Kind::Executable ? PF_W : 0)
            || (bound != 0 && bound != target)
            || (ref.shared != Symbol::count && targets.get(ref.shared) != target)) {
            std::fprintf(stderr, "[fl_server_patch] light-at-point-v1 skipped: inconsistent reference at +0x%zx\n", ref.at);
            return 0;
        }
        bound = target;
    }
    return entry;
}

bool locate_first(const dst::Image& image, Address& wrapper, Address& query)
{
    wrapper = find_extra(image, extra::first_wrapper);
    if (wrapper != 0) {
        query = relative_target(wrapper+extra::first_query_call, 1, 5);
        if (extra_matches(image, query, extra::first_query)) {
            Address contains = 0;
            bool valid = true;
            for (const auto offset : extra::contains_calls) {
                const auto target = relative_target(query+offset, 1, 5);
                if (contains != 0 && contains != target) { valid = false; break; }
                contains = target;
            }
            if (valid && extra_matches(image, contains, extra::contains_tag)) return true;
        }
    }
    wrapper = query = 0;
    std::fprintf(stderr, "[fl_server_patch] find-first-tag-v1 skipped: wrapper/query/contains shape or reference mismatch\n");
    return false;
}

bool locate_tag_mutation(const dst::Image& image, bool adding, Address& wrapper, Address& operation)
{
    namespace tag = find_tag_profile;
    wrapper = adding ? find_extra(image, tag::add_wrapper) : find_extra(image, tag::remove_wrapper);
    if (wrapper != 0) {
        operation = relative_target(wrapper+(adding ? tag::add_call : tag::remove_call), 1, 5);
        // Both complete helper shapes start with ENDBR64. The relay calls the
        // original set operation, including growth/dirty-state side effects.
        if (adding ? extra_matches(image, operation, tag::insert_tag)
                   : extra_matches(image, operation, tag::erase_tag)) return true;
    }
    wrapper = operation = 0;
    std::fprintf(stderr, "[fl_server_patch] tag-%s-v1 skipped: wrapper/set-operation shape or reference mismatch\n",
                 adding ? "add" : "remove");
    return false;
}

bool locate(const dst::Image& image, Targets& result)
{
    if (image.headers == nullptr) {
        std::fprintf(stderr, "[fl_server_patch] find-entities-v2 skipped: no main ELF\n");
        return false;
    }
    Targets targets{};
    for (const auto& p : find_profile::patterns) {
        if (p.symbol != Symbol::query && p.symbol != Symbol::server_mode) continue;
        const auto found = dst::locator::unique(image, dst::locator::prepare(p.bytes, p.size));
        if (!found) {
            std::fprintf(stderr, "[fl_server_patch] find-entities-v2 skipped: %s signature missing/ambiguous\n", p.name);
            return false;
        }
        targets.addresses[static_cast<std::size_t>(p.symbol)] = found;
    }
    if (!bind_graph(image, targets)) return false;
    const auto entry = targets.get(Symbol::query);
    if (std::memcmp(reinterpret_cast<const void*>(entry+4), find_profile::prologue,
                    sizeof(find_profile::prologue)) != 0) {
        std::fprintf(stderr, "[fl_server_patch] find-entities-v2 skipped: unsafe prologue\n");
        return false;
    }
    // Native allocators and fallback sort entries become indirect calls from
    // our helpers. Require IBT landing pads for all of them.
    for (const auto symbol : {Symbol::game_new, Symbol::game_delete,
                              Symbol::sort_partition, Symbol::sort_finish}) {
        const auto address = targets.get(symbol);
        if (address < image.base || !dst::mapped(image, address-image.base, 4, PF_R | PF_X, PF_W)
            || read<std::uint32_t>(address) != 0xfa1e0ff3U) {
            std::fprintf(stderr, "[fl_server_patch] find-entities-v2 skipped: indirect helper has no ENDBR64\n");
            return false;
        }
    }
    result = targets;
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] matched find-entities-v2: query=%p equal=%p sort_partition=%p sort_finish=%p manager_slot=%p\n",
                 reinterpret_cast<void*>(entry), reinterpret_cast<void*>(targets.get(Symbol::equal)),
                 reinterpret_cast<void*>(targets.get(Symbol::sort_partition)),
                 reinterpret_cast<void*>(targets.get(Symbol::sort_finish)),
                 reinterpret_cast<void*>(targets.get(Symbol::manager_slot)));
    return true;
}

} // namespace fl_server_patch::find_detail
