#pragma once
#include "rpc_signatures.hpp"
#include "find_entities_profile.hpp"

namespace fl_server_patch::find_light_profile {
// Linux 762172 full shape; runtime uses no fixed RVA or build-ID gate.
inline constexpr dst::signatures::HexPattern query{
    "F3 0F 1E FA 41 57 41 56 41 55 41 54 49 89 F4 55 53 48 83 EC 78 F3 0F 10 "
    "3D ?? ?? ?? ?? 4C 8B AF B8 01 00 00 48 89 54 24 30 48 89 4C 24 38 64 48 "
    "8B 04 25 28 00 00 00 48 89 44 24 68 31 C0 0F 2F 3D ?? ?? ?? ?? F3 0F 11 "
    "7C 24 08 0F 87 3F 05 00 00 F3 0F 58 FF F3 0F 11 7C 24 2C F3 41 0F 10 34 "
    "24 F3 41 0F 10 65 48 F3 0F 10 05 ?? ?? ?? ?? F3 0F 10 1D ?? ?? ?? ?? F3 "
    "41 0F 10 7C 24 08 F3 0F 11 74 24 14 F3 0F 5C 74 24 08 F3 0F 11 64 24 10 "
    "F3 0F 11 7C 24 0C 0F 28 CE F3 0F 5E CC 0F 28 E0 0F 28 D1 0F 54 D0 0F 2E "
    "DA 76 2C F3 0F 2C C1 66 0F EF D2 F3 0F 10 35 ?? ?? ?? ?? 0F 55 E1 F3 0F "
    "2A D0 0F 28 EA F3 0F C2 E9 06 0F 28 CC 0F 54 EE F3 0F 5C D5 0F 56 CA F3 "
    "0F 2C E9 F3 0F 10 4C 24 0C F3 0F 5C 4C 24 08 0F 28 E0 F3 0F 5E 4C 24 10 "
    "0F 28 D1 0F 54 D0 0F 2E DA 76 2C F3 0F 2C C1 66 0F EF D2 F3 0F 10 35 ?? "
    "?? ?? ?? 0F 55 E1 F3 0F 2A D0 0F 28 EA F3 0F C2 E9 06 0F 28 CC 0F 54 EE "
    "F3 0F 5C D5 0F 56 CA F3 0F 2C C1 F3 0F 10 4C 24 08 F3 0F 58 4C 24 14 0F "
    "28 E0 F3 0F 5E 4C 24 10 0F 28 D1 0F 54 D0 0F 2E DA 89 44 24 28 76 2C F3 "
    "0F 2C C1 66 0F EF D2 F3 0F 10 35 ?? ?? ?? ?? 0F 55 E1 F3 0F 2A D0 0F 28 "
    "EA F3 0F C2 E9 06 0F 28 CC 0F 54 EE F3 0F 5C D5 0F 56 CA F3 0F 2C C1 F3 "
    "0F 10 4C 24 08 F3 0F 58 4C 24 0C F3 0F 5E 4C 24 10 0F 28 D1 0F 54 D0 0F "
    "2E DA 89 44 24 18 76 2C F3 0F 2C C1 66 0F EF D2 F3 0F 10 25 ?? ?? ?? ?? "
    "0F 55 C1 F3 0F 2A D0 0F 28 DA F3 0F C2 D9 06 0F 54 DC F3 0F 5C D3 0F 56 "
    "D0 0F 28 CA F3 0F 2C C1 89 44 24 1C 39 6C 24 18 0F 8C B2 02 00 00 4C 89 "
    "64 24 48 8B 44 24 28 41 89 C4 39 44 24 1C 0F 8D BD 00 00 00 E9 BF 02 00 "
    "00 0F 1F 80 00 00 00 00 66 0F EF DB F3 41 0F 10 45 48 66 0F EF D2 F3 0F "
    "10 6C 24 14 F3 0F 2A DD F3 41 0F 2A D4 0F 28 C8 F3 0F 59 D8 F3 0F 59 D0 "
    "0F 2F EB F3 0F 58 CB F3 0F 58 C2 72 09 0F 2F CD 0F 87 8D 00 00 00 F3 0F "
    "10 74 24 0C 0F 2F F2 72 05 0F 2F C6 77 7D F3 0F 10 7C 24 14 F3 0F 10 6C "
    "24 0C 0F 28 F7 F3 0F 5D F1 0F 28 CE 0F 28 F5 F3 0F 5D F0 F3 0F 5F CB 0F "
    "28 C6 F3 0F 5C F9 F3 0F 5F C2 0F 28 CF F3 0F 5C E8 F3 0F 59 CF 0F 28 C5 "
    "F3 0F 59 C5 F3 0F 10 6C 24 08 F3 0F 58 C8 0F 28 C5 F3 0F 59 C5 0F 2F C1 "
    "73 29 41 83 C4 01 44 3B 64 24 1C 0F 8F 07 02 00 00 F3 0F 10 5C 24 10 0F "
    "2F 5C 24 2C 89 6C 24 60 44 89 64 24 64 0F 86 35 FF FF FF 49 8B 75 08 49 "
    "8B 7D 00 48 8D 54 24 60 E8 ?? ?? ?? ?? 48 89 C3 49 3B 45 08 74 BC 8B 44 "
    "24 60 39 03 75 B4 8B 44 24 64 39 43 04 75 AB 48 8B 43 10 48 8B 73 08 48 "
    "89 C7 48 29 F7 48 89 F9 48 C1 F9 03 0F 84 6E 02 00 00 48 B8 FF FF FF FF "
    "FF FF FF 0F 48 39 C1 0F 87 A2 02 00 00 E8 ?? ?? ?? ?? 48 8B 73 08 49 89 "
    "C6 48 8B 43 10 48 89 C7 48 29 F7 49 8D 0C 3E 48 89 4C 24 20 48 89 CB 48 "
    "39 F0 0F 84 F0 01 00 00 48 89 FA 4C 89 F7 E8 ?? ?? ?? ?? 49 39 DE 0F 84 "
    "F4 01 00 00 89 6C 24 5C 4C 89 F5 4C 89 6C 24 50 44 89 64 24 58 EB 18 66 "
    "0F 1F 84 00 00 00 00 00 48 83 C5 08 48 39 6C 24 20 0F 84 D9 01 00 00 4C "
    "8B 6D 00 41 80 7D 34 00 74 E6 49 8B 45 18 48 8B 54 24 48 66 0F EF ED F3 "
    "0F 10 88 F0 01 00 00 F3 0F 10 80 E8 01 00 00 F3 0F 5C 4A 08 F3 0F 5C 02 "
    "F3 0F 59 C9 F3 0F 59 C0 F3 0F 58 C1 0F 2E E8 0F 28 D8 F3 0F 51 DB 0F 87 "
    "D5 01 00 00 F3 41 0F 10 45 20 0F 2F C3 72 99 66 0F EF E4 45 0F B6 7D 30 "
    "41 0F B6 5D 31 0F 2F DC 45 0F B6 65 32 0F 87 CD 00 00 00 F3 0F 10 15 ?? "
    "?? ?? ?? 66 0F EF C0 66 0F EF C9 41 0F B6 C4 F3 41 0F 2A C7 F3 0F 5E 05 "
    "?? ?? ?? ?? F3 0F 59 05 ?? ?? ?? ?? F3 0F 2A CB F3 0F 5E 0D ?? ?? ?? ?? "
    "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C1 66 0F EF C9 F3 0F 2A C8 F3 0F 5E 0D "
    "?? ?? ?? ?? 48 8B 44 24 30 F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C1 F3 0F 59 "
    "C2 F3 0F 58 00 F3 0F 11 00 48 8B 44 24 38 F3 0F 10 08 0F 2F C8 0F 87 FD "
    "FE FF FF 4D 85 F6 74 08 4C 89 F7 E8 ?? ?? ?? ?? 48 8B 44 24 68 64 48 33 "
    "04 25 28 00 00 00 0F 85 28 01 00 00 48 83 C4 78 5B 5D 41 5C 41 5D 41 5E "
    "41 5F C3 0F 1F 44 00 00 83 C5 01 3B 6C 24 18 0F 8E 1E FD FF FF EB C9 66 "
    "0F 1F 84 00 00 00 00 00 F3 41 0F 10 45 28 F3 0F 11 5C 24 44 E8 ?? ?? ?? "
    "?? F3 0F 11 44 24 40 E8 ?? ?? ?? ?? F3 0F 10 54 24 40 F3 0F 10 5C 24 44 "
    "84 C0 0F 85 03 FF FF FF F3 41 0F 10 4D 24 F3 41 0F 5E 5D 2C 0F 28 C3 F3 "
    "0F 5E CA 0F 57 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? F3 0F 10 54 24 40 F3 0F 59 "
    "C2 E8 ?? ?? ?? ?? 0F 28 D0 E9 D5 FE FF FF 66 2E 0F 1F 84 00 00 00 00 00 "
    "4C 3B 74 24 20 0F 85 19 FE FF FF 4D 85 F6 0F 84 4E FD FF FF 0F 1F 40 00 "
    "4C 89 F7 E8 ?? ?? ?? ?? E9 3D FD FF FF 0F 1F 00 4C 8B 6C 24 50 44 8B 64 "
    "24 58 8B 6C 24 5C 4D 85 F6 75 DD E9 22 FD FF FF 45 31 F6 E9 B3 FD FF FF "
    "0F 1F 84 00 00 00 00 00 F3 0F 10 1D ?? ?? ?? ?? F3 0F 10 3D ?? ?? ?? ?? "
    "F3 0F 11 5C 24 2C F3 0F 11 7C 24 08 E9 AA FA FF FF F3 0F 11 5C 24 40 E8 "
    "?? ?? ?? ?? F3 0F 10 5C 24 40 E9 15 FE FF FF E8 ?? ?? ?? ?? E8 ?? ?? ?? "
    "??"
};
static_assert(query.valid && query.bytes.size() == 1489);
struct Reference { std::size_t at, displacement, size; find_profile::Symbol shared;
                   std::size_t group; find_profile::Kind kind; };
inline constexpr Reference references[] = {
    {0x15, 4, 8, find_profile::Symbol::count, 0, find_profile::Kind::Writable},
    {0x3E, 3, 7, find_profile::Symbol::count, 1, find_profile::Kind::Readable},
    {0x67, 4, 8, find_profile::Symbol::ref_43f100, 2, find_profile::Kind::Readable},
    {0x6F, 4, 8, find_profile::Symbol::ref_43f0c8, 3, find_profile::Kind::Readable},
    {0xB3, 4, 8, find_profile::Symbol::ref_43dc1c, 4, find_profile::Kind::Readable},
    {0x103, 4, 8, find_profile::Symbol::ref_43dc1c, 4, find_profile::Kind::Readable},
    {0x157, 4, 8, find_profile::Symbol::ref_43dc1c, 4, find_profile::Kind::Readable},
    {0x1A8, 4, 8, find_profile::Symbol::ref_43dc1c, 4, find_profile::Kind::Readable},
    {0x2D8, 1, 5, find_profile::Symbol::count, 5, find_profile::Kind::Executable},
    {0x325, 1, 5, find_profile::Symbol::game_new, 6, find_profile::Kind::Executable},
    {0x356, 1, 5, find_profile::Symbol::ref_3f940, 7, find_profile::Kind::Executable},
    {0x403, 4, 8, find_profile::Symbol::ref_43dc1c, 4, find_profile::Kind::Readable},
    {0x41C, 4, 8, find_profile::Symbol::count, 8, find_profile::Kind::Readable},
    {0x424, 4, 8, find_profile::Symbol::count, 9, find_profile::Kind::Readable},
    {0x430, 4, 8, find_profile::Symbol::count, 8, find_profile::Kind::Readable},
    {0x438, 4, 8, find_profile::Symbol::count, 10, find_profile::Kind::Readable},
    {0x44C, 4, 8, find_profile::Symbol::count, 8, find_profile::Kind::Readable},
    {0x459, 4, 8, find_profile::Symbol::count, 11, find_profile::Kind::Readable},
    {0x48B, 1, 5, find_profile::Symbol::game_delete, 12, find_profile::Kind::Executable},
    {0x4DC, 1, 5, find_profile::Symbol::count, 13, find_profile::Kind::Executable},
    {0x4E7, 1, 5, find_profile::Symbol::count, 14, find_profile::Kind::Executable},
    {0x513, 3, 7, find_profile::Symbol::count, 15, find_profile::Kind::Readable},
    {0x51A, 1, 5, find_profile::Symbol::count, 16, find_profile::Kind::Executable},
    {0x529, 1, 5, find_profile::Symbol::count, 17, find_profile::Kind::Executable},
    {0x55B, 1, 5, find_profile::Symbol::game_delete, 12, find_profile::Kind::Executable},
    {0x590, 4, 8, find_profile::Symbol::count, 18, find_profile::Kind::Readable},
    {0x598, 4, 8, find_profile::Symbol::count, 1, find_profile::Kind::Readable},
    {0x5B7, 1, 5, find_profile::Symbol::count, 19, find_profile::Kind::Executable},
    {0x5C7, 1, 5, find_profile::Symbol::ref_3f820, 20, find_profile::Kind::Executable},
    {0x5CC, 1, 5, find_profile::Symbol::ref_3fba0, 21, find_profile::Kind::Executable},
};
inline constexpr std::size_t reference_groups = 22;
inline constexpr unsigned char prologue[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x49, 0x89, 0xF4, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x78};
inline constexpr std::size_t allocate_offset = 0x325;
// Threshold early return, then normal cell completion.
inline constexpr std::size_t release_offsets[] = {0x48B, 0x55B};
} // namespace fl_server_patch::find_light_profile
