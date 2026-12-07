#pragma once
#include "rpc_signatures.hpp"
#include <cstdint>

namespace fl_server_patch::raknet_wrapper_profile {
// Generated from the analyzed Linux 762172 sample; no runtime fixed RVAs.
// External calls and RIP-relative data references are resolved by the locator.
// Stack/register layout, list offsets and local branches remain exact.
inline constexpr dst::signatures::HexPattern update{
    "F3 0F 1E FA 41 57 49 89 FF 41 56 41 55 41 54 55 53 48 81 EC 08 09 00 00 "
    "48 89 74 24 18 64 48 8B 04 25 28 00 00 00 48 89 84 24 F8 08 00 00 31 C0 "
    "48 8D 84 24 C0 00 00 00 48 89 C7 48 89 44 24 40 E8 ?? ?? ?? ?? 49 8B 87 "
    "68 05 00 00 48 8B 00 83 38 01 0F 84 C7 19 00 00 4C 8B 64 24 18 48 8D 1D "
    "?? ?? ?? ?? EB 7E 66 2E 0F 1F 84 00 00 00 00 00 4C 8B A8 D0 04 00 00 BF "
    "18 00 00 00 E8 ?? ?? ?? ?? 4C 89 FA 48 89 EF 4D 89 E1 C7 00 01 00 00 00 "
    "48 89 C1 4C 89 78 08 4C 89 68 10 8B B5 B0 04 00 00 4C 8B 85 C8 04 00 00 "
    "6A 00 F3 0F 6F 8D B4 04 00 00 48 83 EC 18 0F 11 0C 24 8B 85 C4 04 00 00 "
    "89 44 24 10 E8 ?? ?? ?? ?? 49 8B 07 48 83 C4 20 48 89 DA B9 45 18 00 00 "
    "48 89 EE 4C 89 FF FF 90 F0 02 00 00 4C 89 FF E8 ?? ?? ?? ?? 48 89 C5 48 "
    "85 C0 0F 85 78 FF FF FF"
};
static_assert(update.valid && update.bytes.size() == 0xF8);

inline constexpr dst::signatures::HexPattern startup_wrapper{
    "BF 18 00 00 00 83 C3 01 49 83 C5 38 E8 ?? ?? ?? ?? 48 8D BD 68 05 00 00 "
    "B9 22 03 00 00 4C 89 F6 C7 00 01 00 00 00 48 8D 15 ?? ?? ?? ?? 48 89 68 "
    "08 4C 89 78 10 48 89 44 24 10 E8 ?? ?? ?? ?? 41 39 DC 0F 87 FD FE FF FF"
};
static_assert(startup_wrapper.valid && startup_wrapper.bytes.size() == 0x48);

inline constexpr dst::signatures::HexPattern indexed_socket{
    "F3 0F 1E FA 31 C0 3B B7 70 05 00 00 73 0D 48 8B 87 68 05 00 00 89 F6 48 "
    "8B 04 F0 C3"
};
static_assert(indexed_socket.valid && indexed_socket.bytes.size() == 0x1C);

inline constexpr dst::signatures::HexPattern append_socket{
    "F3 0F 1E FA 41 54 49 89 F4 55 53 48 89 FB 8B 4F 08 3B 4F 0C 74 1A 48 8B "
    "2F 49 8B 04 24 48 89 44 CD 00 83 43 08 01 5B 5D 41 5C C3"
};
static_assert(append_socket.valid && append_socket.bytes.size() == 0x2B);

inline constexpr std::size_t patch_offset = 0x77;
inline constexpr std::size_t patch_size = 0x24;
inline constexpr std::size_t allocation_call = 0x7C;
inline constexpr std::size_t process_call = 0xC4;
inline constexpr std::size_t queue_pop_call = 0xE7;
inline constexpr std::size_t source_reference = 0x5D;
inline constexpr std::size_t startup_allocation_call = 0x0C;
inline constexpr std::size_t startup_append_call = 0x3A;
inline constexpr std::size_t startup_source_reference = 0x26;
inline constexpr std::size_t socket_list = 0x568;
inline constexpr std::size_t socket_count = 0x570;
inline constexpr std::size_t socket_capacity = 0x574;
inline constexpr std::size_t wrapper_size = 24;
// Bound abnormal scans; exceeding this limit retains native allocation.
inline constexpr std::uint32_t maximum_socket_count = 4096;
}
