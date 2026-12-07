#include "netvar_dirty_detail.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fl_server_patch::netvar_dirty {
namespace {
Native api;

template<class T> T read(Address address, std::size_t offset = 0)
{
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address + offset), sizeof(value));
    return value;
}
template<class T> void write(Address address, std::size_t offset, T value)
{
    std::memcpy(reinterpret_cast<void*>(address + offset), &value, sizeof(value));
}
template<class Function> Function original(Hook hook)
{
    return reinterpret_cast<Function>(api.original[static_cast<std::size_t>(hook)]);
}

struct State {
    bool ready = false;
    bool any_dirty = false;
    bool any_local_dirty = false;
    std::vector<Address> variables;
    std::vector<std::uint64_t> dirty;
    std::vector<std::uint64_t> local_dirty;
};
struct Binding { State* state; std::size_t index; };
// Rehash preserves references/pointers to unordered_map elements. Bindings
// can point into the node without a separate allocation for each State.
std::unordered_map<Address, State> entities;
std::unordered_map<Address, Binding> bindings;

void clear(State& state)
{
    if (state.any_dirty) std::fill(state.dirty.begin(), state.dirty.end(), std::uint64_t{0});
    if (state.any_local_dirty) std::fill(state.local_dirty.begin(), state.local_dirty.end(), std::uint64_t{0});
    state.any_dirty = false;
    state.any_local_dirty = false;
}
unsigned char consume_dirty(State& state)
{
    unsigned char cleared_flags = 0;
    if (!state.any_dirty) return 0;
    for (std::size_t word = 0; word < state.dirty.size(); ++word) {
        auto bits = state.dirty[word];
        if (bits == 0) continue;
        state.dirty[word] = 0;
        while (bits != 0) {
            const auto bit = static_cast<unsigned int>(__builtin_ctzll(bits));
            bits &= bits - 1;
            const auto variable = state.variables[64 * word + bit];
            const auto flags = read<unsigned char>(variable, 8);
            cleared_flags |= flags;
            write<unsigned char>(variable, 8, static_cast<unsigned char>(flags & ~2U));
        }
    }
    state.any_dirty = false;
    return cleared_flags & 2;
}
void invalidate(State& state)
{
    for (const auto variable : state.variables) bindings.erase(variable);
    state.variables.clear();
    state.dirty.clear();
    state.local_dirty.clear();
    state.any_dirty = false;
    state.any_local_dirty = false;
    state.ready = false;
}
void mark(const Binding& binding, unsigned char flags)
{
    const auto word = binding.index / 64;
    const auto bit = std::uint64_t{1} << (binding.index % 64);
    if ((flags & 2) != 0) {
        binding.state->dirty[word] |= bit;
        binding.state->any_dirty = true;
    }
    if ((flags & 1) != 0) {
        binding.state->local_dirty[word] |= bit;
        binding.state->any_local_dirty = true;
    }
}

State& get_state(Address entity)
{
    auto& state = entities.try_emplace(entity).first->second;
    if (state.ready) return state;

    // Native registration orders unsigned name hashes in this tree. Reuse the
    // exact in-order traversal; neither Lua declaration nor pointer order is
    // the wire order. Registration invalidates this layout even for replacement
    // under an existing hash (unchanged native count).
    state.variables.reserve(static_cast<std::size_t>(read<std::uint64_t>(entity, 416)));
    const auto next = reinterpret_cast<Address (*)(Address)>(api.tree_next);
    const Address end = entity + 384;
    for (auto node = read<Address>(entity, 400); node != end; node = next(node))
        state.variables.push_back(read<Address>(node, 40));
    state.dirty.assign((state.variables.size() + 63) / 64, 0);
    state.local_dirty.assign(state.dirty.size(), 0);
    for (std::size_t i = 0; i < state.variables.size(); ++i) {
        const Binding binding{&state, i};
        bindings.insert_or_assign(state.variables[i], binding);
        mark(binding, read<unsigned char>(state.variables[i], 8));
    }
    state.ready = true;
    return state;
}

template<std::size_t Type>
Address set(Address variable, Address lua)
{
    // Keep conversion, equality, force-after-set_local, event flags and the
    // native dirty-entity queue exactly in the existing type-specific method.
    const auto before = read<unsigned char>(variable, 8);
    const auto result = api.setters[Type](variable, lua);
    const auto after = read<unsigned char>(variable, 8);
    // net_entity conversion accepts tables and can invoke __index. That Lua
    // callback may flush or pristine this owner before the outer setter writes
    // its final flags, making before/after edge detection see no rising edge.
    // Re-register the final low flags for this type; mark() is idempotent and
    // the other 14 hot paths retain the cheaper rising-edge check.
    if constexpr (Type == 9) {
        if ((after & 3) != 0) {
            const auto found = bindings.find(variable);
            if (found != bindings.end()) mark(found->second, static_cast<unsigned char>(after & 3));
        }
        return result;
    }
    const auto added = static_cast<unsigned char>((after & ~before) & 3);
    if (added != 0) {
        const auto found = bindings.find(variable);
        if (found != bindings.end()) mark(found->second, added);
    }
    // Either bit can become dirty independently. Unindexed/new layouts are
    // seeded from native flags on first encoding OR local event processing.
    return result;
}

// Exact native temporary event-set layout: comparator/padding, RB header
// (color/padding, root, leftmost, rightmost), then count. Native helpers own
// string copies and nodes, preserving content-based deduplication and order.
struct EventNames {
    std::array<Address, 6> storage{};

    EventNames()
    {
        storage[3] = storage[4] = reinterpret_cast<Address>(storage.data() + 1);
    }
    ~EventNames()
    {
        reinterpret_cast<void (*)(Address, Address)>(api.event_destroy)(
            reinterpret_cast<Address>(storage.data()), storage[2]);
    }
    EventNames(const EventNames&) = delete;
    EventNames& operator=(const EventNames&) = delete;

    void insert(Address variable)
    {
        reinterpret_cast<Address (*)(Address, Address)>(api.event_insert)(
            reinterpret_cast<Address>(storage.data()), variable + 16);
    }
    void emit(Address entity)
    {
        const auto end = reinterpret_cast<Address>(storage.data() + 1);
        const auto next = reinterpret_cast<Address (*)(Address)>(api.tree_next);
        for (auto node = storage[3]; node != end; node = next(node)) {
            reinterpret_cast<void (*)(Address, Address, std::uint32_t)>(api.event_emit)(
                read<Address>(entity, 200), read<Address>(node, 32), read<std::uint32_t>(entity, 8));
        }
    }
};
static_assert(sizeof(EventNames) == 48);

Address local_events(Address entity)
{
    if (read<std::uint64_t>(entity, 416) == 0) return 0;
    auto& state = get_state(entity);
    if (!state.any_local_dirty) return 0;

    EventNames events;
    for (std::size_t word = 0; word < state.local_dirty.size(); ++word) {
        auto bits = state.local_dirty[word];
        state.local_dirty[word] = 0;
        while (bits != 0) {
            const auto bit = static_cast<unsigned int>(__builtin_ctzll(bits));
            bits &= bits - 1;
            const auto variable = state.variables[64 * word + bit];
            auto flags = read<unsigned char>(variable, 8);
            if ((flags & 1) == 0) continue;
            if (read<Address>(variable, 24) != 0) {
                events.insert(variable);
                flags = read<unsigned char>(variable, 8);
            }
            write<unsigned char>(variable, 8, static_cast<unsigned char>(flags & ~1U));
        }
    }
    // Clear the entire batch before calling Lua. A callback can set variables,
    // flush again, replace the layout, or retire this entity. Do not access
    // state after dispatch; new local bits and network bits remain untouched.
    state.any_local_dirty = false;
    events.emit(entity);
    return 0; // Native normal stack-canary XOR result.
}

bool write_markers(Address stream, std::size_t zeroes)
{
    const auto used = read<std::uint32_t>(stream);
    const auto required = static_cast<std::uint64_t>(used) + zeroes + 1;
    if (required > std::numeric_limits<std::uint32_t>::max()) return false;
    const auto end = static_cast<std::uint32_t>(required);
    if (end > read<std::uint32_t>(stream, 4)) {
        reinterpret_cast<void (*)(Address, std::uint32_t)>(api.reserve_bits)(stream, end - used);
        if (end > read<std::uint32_t>(stream, 4)) return false;
    }
    // Native Write0 only initializes a byte when it crosses into that byte.
    // Preserve the existing partial byte, including after a stream rewind.
    auto* data = reinterpret_cast<unsigned char*>(read<Address>(stream, 16));
    const auto first = (static_cast<std::uint64_t>(used) + 7) / 8;
    const auto last = (required + 7) / 8;
    if (first != last) std::memset(data + first, 0, last - first);
    const auto one = end - 1;
    data[one / 8] |= static_cast<unsigned char>(0x80U >> (one & 7));
    write<std::uint32_t>(stream, 0, end);
    return true;
}

Address encode(Address entity, Address stream, std::uint32_t full)
{
    // First-send/full-state selection uses more than the delta dirty bit.
    // Leave it with the native encoder, including its error/state behavior.
    if (static_cast<unsigned char>(full) != 0)
        return original<Address (*)(Address, Address, std::uint32_t)>(Hook::encode)(entity, stream, full);
    const auto flags = read<unsigned char>(entity, 425);
    if ((flags & 2) == 0) return 0;
    write<unsigned char>(entity, 425, static_cast<unsigned char>(flags & ~2U));
    if (read<std::uint64_t>(entity, 416) == 0) return 0;

    auto& state = get_state(entity);
    if (!state.any_dirty) return 0;
    const auto set_used = reinterpret_cast<void (*)(Address, std::uint32_t)>(api.set_used);
    const auto initial = read<std::uint32_t>(stream);
    auto committed = initial;
    std::size_t cursor = 0;
    for (std::size_t word = 0; word < state.dirty.size(); ++word) {
        auto bits = state.dirty[word];
        while (bits != 0) {
            const auto bit = static_cast<unsigned int>(__builtin_ctzll(bits));
            bits &= bits - 1;
            const auto index = 64 * word + bit;
            const auto variable = state.variables[index];
            if ((read<unsigned char>(variable, 8) & 2) == 0) continue;
            if (cursor == 0)
                write<unsigned char>(entity, 425,
                    static_cast<unsigned char>(read<unsigned char>(entity, 425) | 2));
            // Preserve the original marker positions. Do not write the clean
            // suffix that native encoding writes and subsequently truncates.
            const auto method = read<Address>(read<Address>(variable), 16);
            if (!write_markers(stream, index - cursor)
                || reinterpret_cast<std::uint8_t (*)(Address, Address)>(method)(variable, stream) == 0) {
                using Log = void (*)(Address, int, int, const char*, ...);
                reinterpret_cast<Log>(api.logger)(read<Address>(api.logger_slot) + 8, 2, 512,
                    "Error serializing lua state for entity %s[%u]",
                    reinterpret_cast<const char*>(read<Address>(entity, 48)), read<std::uint32_t>(entity, 8));
                set_used(stream, committed);
                return committed != initial;
            }
            cursor = index + 1;
            committed = read<std::uint32_t>(stream);
        }
    }
    // No clean suffix was written, so the stream is already at committed.
    // Dirty bits stay available for another connection/mode until native post.
    return committed != initial;
}

Address finish_post(Address entity, unsigned char summary)
{
    // The matched native tail changes bit 4 by XOR, not by replacing the byte.
    const auto flags = read<unsigned char>(entity, 424);
    write<unsigned char>(entity, 425, 2);
    write<unsigned char>(entity, 424,
        static_cast<unsigned char>((flags | (summary & 0xfbU)) ^ (summary & 4U)));
    return 0; // Native post's normal stack-canary XOR result.
}

Address post(Address entity)
{
    const auto native = original<Address (*)(Address)>(Hook::post);
    const auto flags = read<unsigned char>(entity, 425);
    const bool tags_changed = read<unsigned char>(entity, 360) != 0;
    // A closed gate preserves both native dirty bits and our bitmap. Native
    // post still resets +425 to 2, so this decision must precede the call.
    if ((flags & 2) == 0 || read<std::uint64_t>(entity, 416) == 0) {
        if (tags_changed) return native(entity);
        return finish_post(entity, static_cast<unsigned char>(flags & ~2U));
    }
    const auto found = entities.find(entity);
    if (found == entities.end() || !found->second.ready) return native(entity);

    auto& state = found->second;
    if (!tags_changed)
        return finish_post(entity, static_cast<unsigned char>((flags & ~2U) | consume_dirty(state)));

    // Native tag maintenance only adds 0x01 to this byte. Suppress the NetVar
    // gate to keep its tags and summary handling without walking the tree.
    write<unsigned char>(entity, 425, static_cast<unsigned char>(flags & ~2U));
    const auto result = native(entity);
    const auto cleared_flags = consume_dirty(state);
    // The native tree loop reports whether it actually cleared any bit 2 in
    // +424. Its other summary bits and unconditional +425=2 are already done.
    if ((cleared_flags & 2) != 0)
        write<unsigned char>(entity, 424,
            static_cast<unsigned char>(read<unsigned char>(entity, 424) | 2));
    return result;
}
Address pristine(Address entity)
{
    const auto result = original<Address (*)(Address)>(Hook::pristine)(entity);
    const auto found = entities.find(entity);
    if (found != entities.end()) clear(found->second);
    return result;
}
Address mark_all(Address entity)
{
    const auto result = original<Address (*)(Address)>(Hook::mark_all)(entity);
    const auto found = entities.find(entity);
    if (found != entities.end() && found->second.ready) {
        auto& state = found->second;
        std::fill(state.dirty.begin(), state.dirty.end(), ~std::uint64_t{0});
        std::fill(state.local_dirty.begin(), state.local_dirty.end(), ~std::uint64_t{0});
        const auto tail = state.variables.size() % 64;
        if (tail != 0) state.dirty.back() = state.local_dirty.back() = (std::uint64_t{1} << tail) - 1;
        state.any_dirty = !state.variables.empty();
        state.any_local_dirty = state.any_dirty;
    }
    return result;
}
Address registration(Address entity, std::uint32_t hash, Address variable)
{
    const auto found = entities.find(entity);
    if (found != entities.end()) invalidate(found->second);
    return original<Address (*)(Address, std::uint32_t, Address)>(Hook::registration)(entity, hash, variable);
}
void erase(Address entity)
{
    const auto found = entities.find(entity);
    if (found != entities.end()) {
        invalidate(found->second);
        entities.erase(found);
    }
}
Address destroy(Address entity)
{
    erase(entity);
    return original<Address (*)(Address)>(Hook::destroy)(entity);
}
Address retire(Address entity)
{
    erase(entity);
    return original<Address (*)(Address)>(Hook::retire)(entity);
}

template<std::size_t... I>
std::array<Setter, type_count> setters(std::index_sequence<I...>)
{
    return {{&set<I>...}};
}
} // namespace

void configure(const Native& native) { api = native; }
const std::array<Setter, type_count>& setter_callbacks()
{
    static const auto callbacks = setters(std::make_index_sequence<type_count>{});
    return callbacks;
}
const std::array<Address, hook_count>& hook_callbacks()
{
    static const std::array<Address, hook_count> callbacks{{
        reinterpret_cast<Address>(&encode), reinterpret_cast<Address>(&post),
        reinterpret_cast<Address>(&pristine), reinterpret_cast<Address>(&mark_all),
        reinterpret_cast<Address>(&registration), reinterpret_cast<Address>(&destroy),
        reinterpret_cast<Address>(&retire), reinterpret_cast<Address>(&local_events)}};
    return callbacks;
}
} // namespace fl_server_patch::netvar_dirty
