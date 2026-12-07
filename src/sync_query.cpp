#include "sync_detail.hpp"

#include <cstdint>
#include <limits>

namespace fl_server_patch::sync_detail {
namespace {

Targets api{};
Query original_query = nullptr;
bool cache_enabled = false;
bool batch_enabled = false;
bool batch_insert_enabled = false;

template <typename Function>
Function native(Symbol symbol)
{
    return reinterpret_cast<Function>(api.get(symbol));
}

using Lookup = Address (*)(Address, Address);
using Predicate = std::uint32_t (*)(Address, Address, Address);
using Getter = std::uint8_t (*)(Address);
using Compare = int (*)(const Address*, const void*);
using Find = std::uint32_t (*)(Address, const Address*, unsigned char*, Compare);
using Insert = void (*)(Address, const Address*, const Address*);

Address method(Address replica, std::size_t slot)
{
    return read<Address>(read<Address>(replica), slot);
}

Address map_for(Symbol symbol, Address manager, unsigned int slot)
{
    return native<Address (*)(Address, unsigned int)>(symbol)(manager, slot);
}

std::uint32_t map_count(Address map) { return read<std::uint32_t>(map, 8); }
Address map_key(Address map, std::uint32_t index) { return read<Address>(read<Address>(map), 16ULL * index); }
Address map_value(Address map, std::uint32_t index) { return read<Address>(read<Address>(map), 16ULL * index + 8); }

bool contains(Address map, Address key)
{
    unsigned char found = 0;
    native<Find>(Symbol::map_find)(map, &key, &found, native<Compare>(Symbol::map_compare));
    return found != 0;
}

void insert(Address map, Address key)
{
    native<Insert>(Symbol::map_insert)(map, &key, &key);
}

void erase_original(Address map, Address key)
{
    unsigned char found = 0;
    const auto index = native<Find>(Symbol::map_find)(map, &key, &found, native<Compare>(Symbol::map_compare));
    // Match QueryReplicaList exactly, including its lower-bound behavior for a
    // missing key. Native collection guarantees that the keys are present.
    const auto count = map_count(map);
    if (index < count) {
        // The native helper has no ENDBR64. Move its overlapping suffix here
        // instead of introducing an indirect call to that helper.
        const auto data = read<Address>(map);
        const auto tail = count - index - 1;
        if (tail != 0) {
            std::memmove(reinterpret_cast<void*>(data + 16ULL * index),
                         reinterpret_cast<const void*>(data + 16ULL * (index + 1)), 16ULL * tail);
        }
        write<std::uint32_t>(map, 8, count-1);
    }
    write<unsigned char>(map, 32, 0);
}

void append_output(Address list, Address replica, unsigned int source_line)
{
    native<void (*)(Address, const Address*, Address, unsigned int)>(Symbol::list_append)(
        list, &replica, api.get(Symbol::query_file), source_line);
}

// Native query callbacks do not reenter this query. Sequential connections on
// one thread reuse this vector; allocation/growth/release use the game's helpers.
struct ReplicaList {
    Address begin = 0;
    Address end = 0;
    Address capacity = 0;

    explicit ReplicaList(std::size_t initial = 50000)
    {
        if (initial == 0) return;
        const auto bytes = initial * sizeof(Address);
        begin = native<Address (*)(std::size_t)>(Symbol::game_new)(bytes);
        end = begin;
        capacity = begin + bytes;
    }

    ~ReplicaList() { if (begin != 0) native<void (*)(Address)>(Symbol::game_delete)(begin); }
    std::size_t size() const { return (end - begin) / sizeof(Address); }
    Address at(std::size_t i) const { return read<Address>(begin, i * sizeof(Address)); }
    void clear() { end = begin; }
    void push(Address replica)
    {
        if (end == capacity) {
            native<void (*)(ReplicaList*, Address, const Address*)>(Symbol::vector_push)(this, end, &replica);
        } else {
            write<Address>(end, 0, replica);
            end += sizeof(Address);
        }
    }
};
static_assert(sizeof(ReplicaList) == 24);

// Additions are an ordered, unique subset of the phase source and have been
// checked absent from this target. Native callbacks do not change the maps.
// Preserve the 16-byte record layout and the game's array allocator pair.
template<class Keys>
void merge_insertions(Address map, const Keys& additions)
{
    const auto number = additions.size();
    if (number == 0) return;
    const auto count = map_count(map);
    const auto required = static_cast<std::uint64_t>(count) + number;
    constexpr auto limit = std::numeric_limits<std::uint32_t>::max();
    if (required > limit) {
        native<void (*)(const char*)>(Symbol::length_error)("visibility map capacity exceeded");
        __builtin_unreachable();
    }
    auto data = read<Address>(map);
    auto capacity = static_cast<std::uint64_t>(read<std::uint32_t>(map, 12));
    if (required > capacity) {
        if (capacity == 0) capacity = 16;
        while (capacity < required) capacity *= 2;
        if (capacity > limit) capacity = required;
        const auto replacement = native<Address (*)(std::size_t)>(Symbol::game_new_array)(16ULL * capacity);
        if (count != 0)
            std::memcpy(reinterpret_cast<void*>(replacement), reinterpret_cast<const void*>(data), 16ULL * count);
        if (data != 0) native<void (*)(Address)>(Symbol::game_delete_array)(data);
        data = replacement;
        write<Address>(map, 0, data);
        write<std::uint32_t>(map, 12, static_cast<std::uint32_t>(capacity));
    }

    if (number == 1) {
        // A single insertion still uses one memmove for its suffix, without
        // native map_insert's second search for the same absent key.
        const auto key = additions.at(0);
        unsigned char found = 0;
        const auto index = native<Find>(Symbol::map_find)(map, &key, &found, native<Compare>(Symbol::map_compare));
        if (index < count) {
            std::memmove(reinterpret_cast<void*>(data + 16ULL * (index + 1)),
                         reinterpret_cast<const void*>(data + 16ULL * index), 16ULL * (count - index));
        }
        write<Address>(data, 16ULL * index, key);
        write<Address>(data, 16ULL * index + 8, key);
    } else {
        auto source = count;
        auto added = number;
        auto destination = required;
        while (added != 0) {
            const auto key = additions.at(added - 1);
            --destination;
            if (source != 0 && read<Address>(data, 16ULL * (source - 1)) > key) {
                --source;
                std::memcpy(reinterpret_cast<void*>(data + 16ULL * destination),
                            reinterpret_cast<const void*>(data + 16ULL * source), 16);
            } else {
                --added;
                write<Address>(data, 16ULL * destination, key);
                write<Address>(data, 16ULL * destination + 8, key);
            }
        }
        // Once all additions are placed, the untouched old prefix is already
        // correct. Every shifted record was copied at most once.
    }
    write<std::uint32_t>(map, 8, static_cast<std::uint32_t>(required));
    // Native insertion leaves +32 unchanged; only the erase path resets it.
}

// Native insertion and phase traversal produce an ordered, unique subset of
// this map; native query callbacks do not change the source map. Compact only
// after all phase callbacks finish, preserving unsigned-pointer key ordering.
template<class Keys>
void compact_known(Address map, const Keys& removed)
{
    const auto number = removed.size();
    if (number == 0) return;
    const auto count = map_count(map);
    if (number == count) {
        write<std::uint32_t>(map, 8, 0);
        write<unsigned char>(map, 32, 0);
        return;
    }

    unsigned char found = 0;
    const auto first_key = removed.at(0);
    const auto first = native<Find>(Symbol::map_find)(
        map, &first_key, &found, native<Compare>(Symbol::map_compare));

    const auto records = read<Address>(map);
    std::uint32_t destination = first;
    std::size_t key_index = 0;
    for (std::uint32_t source = first; source < count; ++source) {
        const auto key = read<Address>(records, 16ULL * source);
        if (key == removed.at(key_index)) {
            ++key_index;
            if (key_index == number) {
                const auto tail = count - source - 1;
                if (tail != 0) {
                    std::memmove(reinterpret_cast<void*>(records + 16ULL * destination),
                                 reinterpret_cast<const void*>(records + 16ULL * (source + 1)), 16ULL * tail);
                }
                destination += tail;
                break;
            }
        } else {
            if (destination != source) {
                // Two disjoint 16-byte records; memcpy also avoids aliasing a
                // foreign C++ object through a locally declared container type.
                std::memcpy(reinterpret_cast<void*>(records + 16ULL * destination),
                            reinterpret_cast<const void*>(records + 16ULL * source), 16);
            }
            ++destination;
        }
    }
    write<std::uint32_t>(map, 8, destination);
    write<unsigned char>(map, 32, 0);
}

bool compact(Address map, const ReplicaList& removed)
{
    if (removed.size() == 0) return true;
    if (!batch_enabled || removed.size() < 2) return false;
    compact_known(map, removed);
    return true;
}

struct ProfileScope {
    unsigned char marker = 0;
    ProfileScope()
    {
        native<void (*)(unsigned char*, Address, Address, unsigned int)>(Symbol::profile_enter)(
            &marker, api.get(Symbol::query_label), api.get(Symbol::query_file), api.source_lines.profile_enter);
    }
    ~ProfileScope() { native<void (*)(unsigned char*)>(Symbol::profile_leave)(&marker); }
};

struct ClientScope {
    Address connection;
    Address manager;
    std::uint64_t client_mask;
    bool alternate_mode;
    bool handshake_complete;
    alignas(8) unsigned char address[16]{};
    std::uint32_t attachment_type = 0;
    bool attachment_type_ready = false;

    // Native query callbacks only read this connection state. Keep the snapshot
    // within one query; entity visibility and owner state are still read live.
    ClientScope(Address connection_in, Address manager_in, Address client_in, std::uint64_t mask_in)
        : connection(connection_in), manager(manager_in), client_mask(mask_in),
          alternate_mode(read<unsigned char>(manager_in, 720) != 0),
          handshake_complete(read<unsigned char>(client_in, 809) != 0)
    {
        std::memcpy(address, reinterpret_cast<const void*>(connection + 32), 10);
    }

    std::uint32_t wanted_type()
    {
        if (!attachment_type_ready) {
            attachment_type = native<std::uint32_t (*)()>(Symbol::component_type)();
            attachment_type_ready = true;
        }
        return attachment_type;
    }

    std::uint32_t type_id(Address component)
    {
        // Native getters return a type constant, including tail-jump getters.
        return reinterpret_cast<std::uint32_t (*)(Address)>(method(component, 56))(component);
    }

    bool visible(Address component, Address destination, std::uint64_t mask)
    {
        // E4FE0's existing predicate, including recursive parent/platform and
        // attachment checks. Only the constant target type is cached here.
        const auto unequal = native<std::uint8_t (*)(Address, Address)>(Symbol::address_unequal);
        while (true) {
            if ((mask & read<std::uint64_t>(component, 448)) != 0) return false;
            auto entity = read<Address>(component, 24);
            if (read<unsigned char>(entity, 428) != 0 || read<unsigned char>(entity, 500) != 0) return false;
            const auto restricted = component + 472;
            if (unequal(restricted, api.get(Symbol::unassigned)) != 0
                    ? unequal(restricted, destination) != 0
                    : read<unsigned char>(read<Address>(component, 24), 432) != 0) return false;

            entity = read<Address>(component, 24);
            if ((read<Address>(entity, 168) | read<Address>(entity, 136)) != 0) {
                if (unequal(component + 456, destination) != 0) {
                    entity = read<Address>(component, 24);
                    auto parent = read<Address>(entity, 168);
                    if (parent == 0) parent = read<Address>(entity, 136);
                    const auto parent_network = read<Address>(parent, 440);
                    if (parent_network == 0 || !visible(parent_network, destination, mask)) return false;
                }
                entity = read<Address>(component, 24);
            }

            const auto wanted = wanted_type();
            auto first = read<Address>(entity, 208);
            const auto last = read<Address>(entity, 216);
            auto count = static_cast<std::ptrdiff_t>(last - first) / 8;
            while (count > 0) {
                const auto half = count / 2;
                const auto middle = first + static_cast<Address>(half) * 8;
                if (type_id(read<Address>(middle)) < wanted) {
                    first = middle + 8;
                    count -= half + 1;
                } else {
                    count = half;
                }
            }
            if (first == read<Address>(entity, 216)) return true;
            const auto candidate_type = type_id(read<Address>(first));
            if (candidate_type != wanted) return true;
            const auto attachment_component = read<Address>(first);
            if (attachment_component == 0) return true;
            const auto attached_entity = read<Address>(attachment_component, 80);
            if (attached_entity == 0) return true;
            component = read<Address>(attached_entity, 440);
            if (component == 0) return false;
        }
    }

    std::uint32_t construction(Address replica)
    {
        // Exact native E5210 semantics, with this adjusted from the Replica3
        // subobject. Reuse the connection snapshot, not visibility/owner results.
        if (alternate_mode) return 3;
        if (!handshake_complete) return 4;
        const Address component = replica - 32;
        const Address address_ptr = reinterpret_cast<Address>(address);
        if (!visible(component, address_ptr, client_mask)) return 4;
        const Address owner_address = component + 456;
        if (native<std::uint8_t (*)(Address, Address)>(Symbol::address_unequal)(
                owner_address, api.get(Symbol::unassigned)) == 0) return 0;
        const auto owner = native<Lookup>(Symbol::lookup)(manager, owner_address);
        return owner != 0 && read<unsigned char>(owner, 810) == 0 ? 0 : 4;
    }

    std::uint32_t destruction(Address replica)
    {
        if (alternate_mode) return 1;
        const Address component = replica - 32;
        if (read<unsigned char>(read<Address>(component, 24), 500) != 0) return 2;
        return visible(component, reinterpret_cast<Address>(address), client_mask) ? 2 : 0;
    }
};

bool dead(Address replica)
{
    const auto callback = method(replica, 320);
    if (callback == api.get(Symbol::default_dead)) return false;
    return reinterpret_cast<Getter>(callback)(replica) != 0;
}

std::uint32_t query_predicate(Address replica, std::size_t slot, ClientScope& cache)
{
    const auto callback = method(replica, slot);
    if (cache_enabled) {
        if (slot == 72 && callback == api.construction_thunk) return cache.construction(replica);
        if (slot == 80 && callback == api.destruction_thunk) return cache.destruction(replica);
    }
    return reinterpret_cast<Predicate>(callback)(replica, cache.connection, 0);
}

} // namespace

void configure_map_api(const Targets& targets)
{
    api = targets;
}

bool candidate_present(Address map, Address key)
{
    return contains(map, key);
}

void apply_candidate_changes(Address map, const std::vector<Address>& removed,
                             const std::vector<Address>& added, bool erased)
{
    // A key inserted and then erased can invalidate the native lookup cache
    // even when its membership at the two ends of the batch is identical.
    if (erased) write<unsigned char>(map, 32, 0);
    compact_known(map, removed);
    merge_insertions(map, added);
}

void configure(const Targets& targets, Query original, bool cache_client, bool batch_erase, bool batch_insert)
{
    configure_map_api(targets);
    original_query = original;
    cache_enabled = cache_client;
    batch_enabled = batch_erase;
    batch_insert_enabled = batch_insert;
}

void query(Address connection, Address constructions, Address destructions)
{
    const auto network = read<Address>(api.get(Symbol::manager_slot));
    if (network == 0 || read<unsigned char>(network, 721) == 0) {
        original_query(connection, constructions, destructions);
        return;
    }
    ProfileScope profile;
    const auto manager = read<Address>(network, 592);
    const auto client = native<Lookup>(Symbol::lookup)(network, connection + 32);
    if (client == 0) return;
    const auto client_mask = read<std::uint64_t>(client, 432);
    if (client_mask == 0) return;
    unsigned int slot = 0;
    while ((client_mask & (std::uint64_t{1} << slot)) == 0) ++slot;
    const auto pending = map_for(Symbol::pending, manager, slot);
    const auto active = map_for(Symbol::active, manager, slot);
    const auto other = map_for(Symbol::other, manager, slot);
    ClientScope cache(connection, network, client, client_mask);
    thread_local ReplicaList removed;
    // Grow these only when needed, then reuse across sequential connections.
    thread_local ReplicaList added_active(0), added_other(0);
    removed.clear();
    added_active.clear();
    added_other.clear();

    // The original captures pending's size once, but re-reads its data pointer
    // for each record. Keep this behavior and the native callback/output order.
    const auto pending_count = map_count(pending);
    for (std::uint32_t i = 0; i < pending_count; ++i) {
        const auto replica = map_value(pending, i);
        if (dead(replica)) {
            removed.push(replica);
            continue;
        }
        const auto decision = query_predicate(replica, 72, cache);
        if (decision == 0) {
            if (!contains(active, replica)) {
                append_output(constructions, replica, api.source_lines.construction_to_active);
                removed.push(replica);
                if (batch_insert_enabled) added_active.push(replica);
                else insert(active, replica);
            } else {
                removed.push(replica);
            }
        } else if (decision == 1 || decision == 2) {
            const bool exists = (decision == 1 || batch_insert_enabled) && contains(other, replica);
            if (decision == 1 && !exists) append_output(constructions, replica, api.source_lines.construction_to_other);
            removed.push(replica);
            if (batch_insert_enabled) {
                if (!exists) added_other.push(replica);
            } else {
                insert(other, replica);
            }
        } else if (decision == 3) {
            removed.push(replica);
        }
    }
    if (!compact(pending, removed)) {
        for (std::size_t i = 0; i < removed.size(); ++i) erase_original(pending, removed.at(i));
    }
    // Newly active replicas must participate in this query's destruction pass.
    // Predicates and output appends do not observe deferred target insertions.
    merge_insertions(active, added_active);
    merge_insertions(other, added_other);
    added_active.clear();
    removed.clear();

    // Unlike the pending loop, native code re-reads the active count each time.
    for (std::uint32_t i = 0; i < map_count(active); ++i) {
        const auto replica = map_key(active, i);
        if (replica == 0 || method(replica, 80) == api.get(Symbol::default_destroy)) continue;
        if (query_predicate(replica, 80, cache) == 0) {
            append_output(destructions, replica, api.source_lines.destruction);
            removed.push(replica);
        }
    }
    const bool compacted = compact(active, removed);
    for (std::size_t i = 0; i < removed.size(); ++i) {
        const auto replica = removed.at(i);
        if (!compacted) erase_original(active, replica);
        // Native reinsertion only touches pending, and contains no replica/game
        // callbacks. Keep its order after stable compression of the active map.
        if ((read<std::uint64_t>(replica, 400) & (std::uint64_t{1} << slot)) == 0) {
            if (batch_insert_enabled) {
                if (!contains(pending, replica)) added_active.push(replica);
            } else {
                insert(pending, replica);
            }
        }
    }
    merge_insertions(pending, added_active);
}

} // namespace fl_server_patch::sync_detail
