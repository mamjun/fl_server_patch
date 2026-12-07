#include "patch_locator.hpp"
#include "shard_rpc_routing.hpp"
#include "shard_rpc_routing_profile.hpp"
#include "native_call_relay.hpp"
#include "diagnostics.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {
using Address = std::uintptr_t;
namespace profile = shard_rpc_routing_profile;
constexpr std::size_t routing_call_count = 2;
// Both matched Master calls pass the same four stack arguments: 0,1,3,0.
// Our preserving relays receive only the six register arguments; C++ supplies
// the verified stack arguments when calling the original transport.
using Transport = Address (*)(void*, unsigned char, void*, std::uint32_t,
                              unsigned char, const void*, const void*,
                              unsigned int, unsigned int, char);
Transport transport = nullptr;
const unsigned char* endian_guard = nullptr;
const unsigned char* native_byte_order = nullptr;

template <typename T>
T read(const void* object, std::size_t offset)
{
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(object) + offset, sizeof(value));
    return value;
}

void read_position(void* stream, std::uint32_t position)
{
    std::memcpy(static_cast<unsigned char*>(stream) + profile::stream_read,
                &position, sizeof(position));
}

// Read the existing header without changing its BitStream or allocating memory.
// RakNet reads bits MSB first, right-aligning fields shorter than one byte.
struct Cursor {
    const unsigned char* data;
    std::uint32_t size;
    std::uint32_t position;

    bool available(std::uint32_t count) const
    {
        return position <= size && count <= size - position;
    }

    // Caller validates the containing region first. Only used for 6/8-bit fields.
    std::uint32_t small(unsigned int count)
    {
        const auto byte = position >> 3;
        const auto shift = position & 7u;
        std::uint32_t value = static_cast<std::uint32_t>(data[byte]) << 8;
        if (shift + count > 8) value |= data[byte + 1];
        position += count;
        return (value >> (16 - shift - count)) & ((1u << count) - 1u);
    }

    // Caller validates all 32 bits. Unaligned fields need exactly five bytes;
    // aligned fields read only four, including at the end of a short buffer.
    std::uint32_t integer(bool native_order)
    {
        const auto* bytes = data + (position >> 3);
        const auto shift = position & 7u;
        std::uint32_t value = (static_cast<std::uint32_t>(bytes[0]) << 24)
            | (static_cast<std::uint32_t>(bytes[1]) << 16)
            | (static_cast<std::uint32_t>(bytes[2]) << 8) | bytes[3];
        if (shift != 0)
            value = (value << shift) | (static_cast<std::uint32_t>(bytes[4]) >> (8 - shift));
        position += 32;
        // Native Write<uint32> either copies x86 bytes directly, or reverses
        // them, depending on the same cached flag used by the transport.
        return native_order ? __builtin_bswap32(value) : value;
    }
};

struct Targets {
    std::uint32_t sender = 0;
    std::uint32_t count = 0;
    std::uint32_t ids[63]{};
    std::uint32_t position = 0;
    std::uint32_t used = 0;
};

bool parse(void* stream, Targets& targets)
{
    if (!stream || !*endian_guard) return false;
    const auto used = read<std::uint32_t>(stream, profile::stream_used);
    const auto capacity = read<std::uint32_t>(stream, profile::stream_capacity);
    const auto position = read<std::uint32_t>(stream, profile::stream_read);
    const auto* data = read<const unsigned char*>(stream, profile::stream_data);
    if (!data || used > capacity || position > used) return false;
    Cursor cursor{data, used, position};
    if (!cursor.available(8)) return false;
    const auto slot = cursor.small(8);
    if (slot != 4 && slot != 5) return false;
    // sender + tick + optional Mod namespace + code + target count.
    const std::uint32_t skipped_bits = slot == 5 ? 40u : 8u;
    if (!cursor.available(32 + skipped_bits + 6)) return false;
    const bool native_order = *native_byte_order != 0;
    targets.sender = cursor.integer(native_order);
    cursor.position += skipped_bits;
    targets.count = cursor.small(6);
    // Six-bit count bounds both multiplication and ids[]. Validate the entire
    // target region before decoding, without per-byte/per-target checks.
    if (!targets.count || !cursor.available(targets.count * 32u)) return false;
    for (std::uint32_t i = 0; i < targets.count; ++i)
        targets.ids[i] = cursor.integer(native_order);
    targets.position = position;
    targets.used = used;
    return true;
}

bool same_shard(std::uint32_t left, std::uint32_t right)
{
    // The original validity and receive filters accept ID 1 for local ID 0.
    return left == right || (left <= 1 && right <= 1);
}

enum class Leg { master, forward };

Address route(Leg leg, void* manager, unsigned char message, void* stream,
              std::uint32_t destination, unsigned char broadcast, const void* exclude)
{
    auto original = [&]() {
        return transport(manager, message, stream, destination, broadcast, exclude,
                         nullptr, 1, 3, 0);
    };
    // Both call-site profiles fix message=A7 and broadcast=1 before the CALL.
    // Other slots, unusual state and malformed headers keep the original
    // complete call. No fallback to broadcast is allowed after the first send.
    if (!manager
        || read<std::uint32_t>(manager, profile::mode_offset) != 2u
        || read<std::uint32_t>(manager, profile::state_offset) != 4) return original();
    Targets targets;
    if (!parse(stream, targets)) return original();
    const auto local = read<std::uint32_t>(manager, profile::shard_id_offset);
    if ((leg != Leg::forward) != same_shard(local, targets.sender)) return original();

    // Native encoding already supplies unique IDs. Only 0/1 need alias folding;
    // do not rescan targets or support duplicate lists from custom encoders.
    bool seen_master_alias = false;
    for (std::uint32_t i = 0; i < targets.count; ++i) {
        const auto target = targets.ids[i];
        if (same_shard(target, local)
            || (leg == Leg::forward && same_shard(target, targets.sender))) continue;
        if (target <= 1) {
            if (seen_master_alias) continue;
            seen_master_alias = true;
        }
        // Native Send consumes the source read cursor while framing. Rewind to
        // the ORIGINAL cursor for each target, retaining exact payload bit count.
        read_position(stream, targets.position);
        transport(manager, message, stream, target, 0, exclude, nullptr, 1, 3, 0);
    }
    read_position(stream, targets.used);
    return 0;
}

Address master_send(void* manager, unsigned char message, void* stream,
                    std::uint32_t destination, unsigned char broadcast, const void* exclude)
{
    return route(Leg::master, manager, message, stream, destination, broadcast, exclude);
}

Address forward_send(void* manager, unsigned char message, void* stream,
                     std::uint32_t destination, unsigned char broadcast, const void* exclude)
{
    return route(Leg::forward, manager, message, stream, destination, broadcast, exclude);
}

void skip(const char* reason)
{
    std::fprintf(stderr, "[fl_server_patch] shard-rpc-target-routing-v1 skipped: %s\n", reason);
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

struct Locations {
    Address calls[routing_call_count]{};
    Address send = 0;
    Address guard = 0;
    Address order = 0;
    Address shard_slot = 0;
};

bool locate(const dst::Image& image, const dst::RpcTargets& rpc, Locations& result)
{
    const auto sender = unique(image, profile::sender);
    const auto receiver = unique(image, profile::receiver);
    const auto encoder = unique(image, profile::encoder);
    if (!sender || !receiver || !encoder) return false;
    // Leave the secondary's A6 upload CALL untouched, including self-only RPCs.
    result.calls[0] = sender + profile::master_call;
    result.calls[1] = receiver + profile::forward_call;
    result.send = relative(result.calls[0], 1, 5);
    if (!executable(image, result.send, profile::transport.bytes.size())
        || !matches(reinterpret_cast<const unsigned char*>(result.send), profile::transport)) return false;
    for (const auto call : result.calls)
        if (relative(call, 1, 5) != result.send) return false;
    const auto view = relative(receiver + profile::receiver_view_call, 1, 5);
    if (!executable(image, view, profile::stream_view.bytes.size())
        || !matches(reinterpret_cast<const unsigned char*>(view), profile::stream_view)) return false;

    const auto network = reinterpret_cast<Address>(rpc.network_manager_slot);
    if (relative(encoder + profile::encoder_network_slot, 3, 7) != network
        || relative(receiver + profile::receiver_network_slot, 3, 7) != network) return false;
    result.shard_slot = relative(encoder + profile::encoder_shard_slot, 3, 7);
    result.guard = relative(result.send + profile::endian_guard_reference, 3, 7);
    result.order = relative(result.send + profile::endian_value_reference, 2, 7);
    // Tie our bit reader to the exact cached byte order used by BOTH the
    // ShardRPC encoder and its transport. Uninitialized cache uses native fallback.
    if (relative(encoder + 0x80, 3, 7) != result.guard || result.order != result.guard + 8) return false;
    const Address globals[] = {result.shard_slot, result.guard, result.order};
    for (const auto global : globals)
        if (global < image.base || !dst::mapped(image, global - image.base, sizeof(Address), PF_R | PF_W))
            return false;
    return true;
}

bool displacement(Address site, Address target, std::int32_t& delta)
{
    const auto value = static_cast<std::int64_t>(target) - static_cast<std::int64_t>(site + 5);
    if (value < std::numeric_limits<std::int32_t>::min()
        || value > std::numeric_limits<std::int32_t>::max()) return false;
    delta = static_cast<std::int32_t>(value);
    return true;
}

unsigned char* allocate_relays(const Locations& locations, std::size_t page_size)
{
    const auto aligned = locations.calls[0] - locations.calls[0] % page_size;
    constexpr Address step = 16 * 1024 * 1024;
    for (Address i = 1; i <= 64; ++i) {
        for (unsigned int direction = 0; direction < 2; ++direction) {
            const auto distance = i * step;
            if (direction && aligned <= distance) continue;
            const auto hint = direction ? aligned - distance : aligned + distance;
            auto* memory = mmap(reinterpret_cast<void*>(hint), page_size, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (memory == MAP_FAILED) continue;
            std::int32_t unused;
            bool reachable = true;
            for (std::size_t j = 0; j < routing_call_count; ++j)
                reachable = reachable && displacement(locations.calls[j],
                    reinterpret_cast<Address>(memory) + j * 768, unused);
            if (reachable) return static_cast<unsigned char*>(memory);
            munmap(memory, page_size);
        }
    }
    return nullptr;
}

void restore_rx(const Address* pages, std::size_t count, std::size_t page_size)
{
    for (std::size_t i = 0; i < count; ++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]), page_size, PROT_READ | PROT_EXEC) != 0) {
            std::fprintf(stderr, "[fl_server_patch] shard-rpc-target-routing-v1 cannot restore RX; aborting startup\n");
            _exit(EXIT_FAILURE);
        }
    }
}
} // namespace

void install_shard_rpc_target_routing(const dst::Image& image, const Config& config)
{
    if (!config.shard_rpc_optimization) return;
    dst::RpcTargets rpc{};
    if (!dst::locate_rpc_targets(image, rpc)) { skip("startup guard unavailable"); return; }
    if (read<void*>(rpc.network_manager_slot, 0)) {
        skip("network manager already initialized; use LD_PRELOAD at startup"); return;
    }
    Locations locations;
    if (!locate(image, rpc, locations)) { skip("routing signatures/references missing or ambiguous"); return; }
    if (read<void*>(reinterpret_cast<const void*>(locations.shard_slot), 0)) {
        skip("shard manager already initialized; use LD_PRELOAD at startup"); return;
    }
    const long query = sysconf(_SC_PAGESIZE);
    if (query < 4096) { skip("invalid page size"); return; }
    const auto page_size = static_cast<std::size_t>(query);
    auto* relays = allocate_relays(locations, page_size);
    if (!relays) { skip("near relay allocation failed"); return; }
    const Address callbacks[routing_call_count] = {
        reinterpret_cast<Address>(&master_send), reinterpret_cast<Address>(&forward_send)};
    unsigned char original[routing_call_count][5], replacement[routing_call_count][5];
    Address pages[routing_call_count * 2]{};
    std::size_t page_count = 0;
    for (std::size_t i = 0; i < routing_call_count; ++i) {
        const auto call = locations.calls[i];
        auto* relay = relays + i * 768;
        const auto size = native_patch::preserving_relay(relay, callbacks[i]);
        std::int32_t delta;
        if (size > 768 || !displacement(call, reinterpret_cast<Address>(relay), delta)) {
            munmap(relays, page_size); skip("relay size/range invalid"); return;
        }
        std::memcpy(original[i], reinterpret_cast<const void*>(call), 5);
        replacement[i][0] = 0xe8;
        std::memcpy(replacement[i] + 1, &delta, sizeof(delta));
        const auto first = call - call % page_size;
        const auto last = (call + 4) - (call + 4) % page_size;
        for (auto page = first;; page += page_size) {
            if (!executable(image, page, page_size)) {
                munmap(relays, page_size); skip("patch pages outside RX segment"); return;
            }
            bool seen = false;
            for (std::size_t j = 0; j < page_count; ++j) seen = seen || pages[j] == page;
            if (!seen) pages[page_count++] = page;
            if (page == last) break;
        }
    }
    __builtin___clear_cache(reinterpret_cast<char*>(relays), reinterpret_cast<char*>(relays + page_size));
    if (mprotect(relays, page_size, PROT_READ | PROT_EXEC) != 0) {
        munmap(relays, page_size); skip("cannot seal relays"); return;
    }
    std::size_t writable = 0;
    for (; writable < page_count; ++writable)
        if (mprotect(reinterpret_cast<void*>(pages[writable]), page_size,
                     PROT_READ | PROT_WRITE | PROT_EXEC) != 0) break;
    if (writable != page_count) {
        restore_rx(pages, writable, page_size);
        munmap(relays, page_size); skip("cannot make patch pages writable"); return;
    }
    bool unchanged = !read<void*>(rpc.network_manager_slot, 0)
        && !read<void*>(reinterpret_cast<const void*>(locations.shard_slot), 0);
    for (std::size_t i = 0; i < routing_call_count; ++i)
        unchanged = unchanged && !std::memcmp(reinterpret_cast<const void*>(locations.calls[i]), original[i], 5);
    if (!unchanged) {
        restore_rx(pages, page_count, page_size);
        munmap(relays, page_size); skip("startup state or calls changed"); return;
    }
    transport = reinterpret_cast<Transport>(locations.send);
    endian_guard = reinterpret_cast<const unsigned char*>(locations.guard);
    native_byte_order = reinterpret_cast<const unsigned char*>(locations.order);
    for (std::size_t i = 0; i < routing_call_count; ++i) {
        std::memcpy(reinterpret_cast<void*>(locations.calls[i]), replacement[i], 5);
        __builtin___clear_cache(reinterpret_cast<char*>(locations.calls[i]),
                                reinterpret_cast<char*>(locations.calls[i] + 5));
    }
    restore_rx(pages, page_count, page_size);
    fl_server_patch::log_install("[fl_server_patch] installed shard-rpc-target-routing-v1: "
                       "slots 4/5 targeted on Master, native secondary upload, local dispatch retained\n");
    // The library and its two RX relays live until process exit (NODELETE).
}
} // namespace fl_server_patch
