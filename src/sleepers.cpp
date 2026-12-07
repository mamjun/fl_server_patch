#include "sleepers.hpp"

#include <algorithm>
#include <utility>

namespace fl_server_patch::sleepers {
namespace {
using sync_detail::read;
Native api{};
bool index_enabled = false;

struct Change {
    Address map;
    Address key;
    std::size_t sequence;
    bool insert;
};

struct Batch {
    std::vector<Change> changes;
    std::vector<Address> added;
    std::vector<Address> removed;

    void flush()
    {
        if (changes.empty()) return;
        if (changes.size() == 1) {
            const auto& change = changes.front();
            if (change.insert) api.insert(change.map, &change.key, &change.key);
            else api.erase(change.map, &change.key);
            changes.clear();
            return;
        }
        std::sort(changes.begin(), changes.end(), [](const Change& left, const Change& right) {
            if (left.map != right.map) return left.map < right.map;
            if (left.key != right.key) return left.key < right.key;
            return left.sequence < right.sequence;
        });
        auto next = changes.cbegin();
        while (next != changes.cend()) {
            const auto map = next->map;
            bool erased = false;
            added.clear();
            removed.clear();
            do {
                const auto key = next->key;
                const bool initial = sync_detail::candidate_present(map, key);
                bool present = initial;
                do {
                    if (present && !next->insert) erased = true;
                    present = next->insert;
                    ++next;
                } while (next != changes.cend() && next->map == map && next->key == key);
                // Every producer of this native pending map stores {replica, replica}.
                if (initial != present) (present ? added : removed).push_back(key);
            } while (next != changes.cend() && next->map == map);
            sync_detail::apply_candidate_changes(map, removed, added, erased);
        }
        changes.clear();
    }
};

thread_local Batch* active = nullptr;

// A scope can nest via a native lifecycle callback. Commit first, so the
// nested scope can reuse the empty scratch buffers and see the native maps.
class Scope {
    Batch* previous = active;
public:
    Scope()
    {
        static thread_local Batch scratch;
        if (previous) previous->flush();
        active = &scratch;
    }
    ~Scope() { active->flush(); active = previous; }
};

class CallbackBoundary {
    Batch* previous = std::exchange(active, nullptr);
public:
    CallbackBoundary() { if (previous) previous->flush(); }
    ~CallbackBoundary() { active = previous; }
};

bool listed_awake(Address manager, Address entity)
{
    const auto begin = read<Address>(manager, 248);
    const auto count = (read<Address>(manager, 256) - begin) / sizeof(Address);
    std::uint32_t* hint = nullptr;
    if (index_enabled) {
        // Store indices only. Re-read the native bounds and actual pointer on
        // every hit, including after swap-removal, vector growth and GUID reuse.
        constexpr std::size_t slots = 1u << 15;
        static thread_local std::vector<std::uint32_t> positions(slots);
        hint = &positions[read<std::uint32_t>(entity, 8) & (slots - 1)];
        if (*hint < count && read<Address>(begin, sizeof(Address) * *hint) == entity) return true;
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (read<Address>(begin, i * sizeof(Address)) == entity) {
            if (hint) *hint = static_cast<std::uint32_t>(i);
            return true;
        }
    }
    // Normal registration appends here. This is only a hint on the next visit.
    if (hint) *hint = static_cast<std::uint32_t>(count);
    return false;
}
} // namespace

void configure(const Native& native, bool awake_index)
{
    api = native;
    index_enabled = awake_index;
}

void wake_child(Address manager, Address entity, unsigned char asleep)
{
    if (!index_enabled && !active) {
        api.wake(manager, entity, asleep);
        return;
    }
    // Only the validated recursive call passes here (edx = 0). Registration,
    // state changes and birth-frame notifications can run game code.
    if (asleep == 0 &&
        read<unsigned char>(entity, 428) == 0 &&
        read<std::uint32_t>(entity, 252) != read<std::uint32_t>(read<Address>(entity, 200), 168) &&
        listed_awake(manager, entity)) {
        // The native state helper is a proven no-op for this branch. The
        // caller supplied asleep = 0, the entity is already awake, and its
        // registration generation is current.
        return;
    }
    CallbackBoundary boundary;
    api.wake(manager, entity, asleep);
}

void visit_root(Address component, std::uint64_t clients)
{
    Scope scope;
    api.root(component, clients);
}

void setup(Address manager, Address grid, Address history, float inner, float outer, float padding)
{
    Scope scope;
    api.setup(manager, grid, history, inner, outer, padding);
}

void finish_setup(unsigned char* marker)
{
    CallbackBoundary boundary;
    api.profile_leave(marker);
}

void execute(Address predicate)
{
    CallbackBoundary boundary;
    api.execute(predicate);
}

// The native setter prefix has stored next at +448 and taken its changed
// branch. RDI is the component, RDX is next and RCX still holds the old mask.
std::uint64_t change_mask(Address component, unsigned char, std::uint64_t next, std::uint64_t previous)
{
    const auto replica = component + 32;
    const auto manager = read<Address>(read<Address>(api.network_slot), 592);
    auto changed = previous ^ next;
    if (!active) return api.change_mask(manager, replica, next, changed);

    sync_detail::write(replica, 400, next);
    const auto first_map = manager + 2216;
    do {
        const auto slot = static_cast<unsigned int>(__builtin_ctzll(changed));
        const auto bit = std::uint64_t{1} << slot;
        active->changes.push_back({first_map + 40 * slot, replica, active->changes.size(), (next & bit) == 0});
        changed &= changed - 1;
    } while (changed != 0);
    return 0; // Native changed-mask helper returns zero on normal completion.
}
} // namespace fl_server_patch::sleepers
