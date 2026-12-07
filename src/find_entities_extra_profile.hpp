#pragma once

#include "rpc_signatures.hpp"
#include "find_entities_profile.hpp"

namespace fl_server_patch::find_extra_profile {
// Linux 762172 code shapes. No runtime fixed RVA or build-ID gate.
// Only external branch/RIP displacements are masked.
// Evidence: analysis/ida/find-entities/extra-signatures.json.
inline constexpr dst::signatures::HexPattern registered_query{
    "F3 0F 1E FA 41 57 41 56 41 55 41 54 55 53 48 81 EC 98 00 00 00 48 89 4C "
    "24 18 64 48 8B 04 25 28 00 00 00 48 89 84 24 88 00 00 00 31 C0 0F B7 05 "
    "?? ?? ?? ?? 66 39 C2 72 37 80 3D ?? ?? ?? ?? 00 0F 84 3A 06 00 00 48 8B "
    "84 24 88 00 00 00 64 48 33 04 25 28 00 00 00 0F 85 5B 06 00 00 48 81 C4 "
    "98 00 00 00 5B 5D 41 5C 41 5D 41 5E 41 5F C3 90 F3 0F 10 3E 4C 8B BF B0 "
    "01 00 00 89 D1 0F 28 F0 48 8B 57 10 66 0F EF C9 F3 0F 10 66 08 49 89 F6 "
    "F3 0F 11 7C 24 04 F3 0F 5C F8 F3 41 0F 10 6F 48 F3 0F 59 F0 8B 82 B8 00 "
    "00 00 F3 0F 11 24 24 F3 0F 10 25 ?? ?? ?? ?? F3 0F 11 6C 24 08 0F 28 D7 "
    "F3 48 0F 2A C8 F3 0F 5E D5 F3 0F 10 2D ?? ?? ?? ?? F3 0F 59 0D ?? ?? ?? "
    "?? F3 0F 11 74 24 10 F3 0F 58 8A BC 00 00 00 F3 0F 2C D1 0F 28 CD 48 63 "
    "C2 48 69 C0 89 88 88 88 48 C1 E8 20 01 D0 C1 FA 1F C1 F8 05 29 D0 99 C1 "
    "EA 18 0F 28 DA 01 D0 0F 54 DD 0F B6 C0 29 D0 0F 2E E3 89 44 24 54 76 2C "
    "F3 0F 2C C2 66 0F EF DB F3 0F 10 3D ?? ?? ?? ?? 0F 55 CA F3 0F 2A D8 0F "
    "28 F3 F3 0F C2 F2 06 0F 28 D1 0F 54 F7 F3 0F 5C DE 0F 56 D3 F3 44 0F 2C "
    "EA F3 0F 10 14 24 0F 28 CD F3 0F 5C D0 F3 0F 5E 54 24 08 0F 28 DA 0F 54 "
    "DD 0F 2E E3 76 2C F3 0F 2C C2 66 0F EF DB F3 0F 10 3D ?? ?? ?? ?? 0F 55 "
    "CA F3 0F 2A D8 0F 28 F3 F3 0F C2 F2 06 0F 28 D1 0F 54 F7 F3 0F 5C DE 0F "
    "56 D3 F3 0F 2C C2 F3 0F 10 54 24 04 0F 28 CD F3 0F 58 D0 F3 0F 5E 54 24 "
    "08 0F 28 DA 0F 54 DD 0F 2E E3 89 44 24 50 76 2C F3 0F 2C C2 66 0F EF DB "
    "F3 0F 10 3D ?? ?? ?? ?? 0F 55 CA F3 0F 2A D8 0F 28 F3 F3 0F C2 F2 06 0F "
    "28 D1 0F 54 F7 F3 0F 5C DE 0F 56 D3 F3 0F 10 0C 24 F3 0F 2C C2 F3 0F 58 "
    "C8 89 44 24 48 0F 28 D1 F3 0F 5E 54 24 08 0F 28 DA 0F 28 CD 0F 54 DD 0F "
    "2E E3 76 2C F3 0F 2C C2 66 0F EF DB F3 0F 10 2D ?? ?? ?? ?? 0F 55 CA F3 "
    "0F 2A D8 0F 28 E3 F3 0F C2 E2 06 0F 54 E5 F3 0F 5C DC 0F 56 D9 0F 28 D3 "
    "F3 0F 2C C2 F3 0F 58 C0 F3 0F 11 44 24 4C 89 44 24 14 44 39 6C 24 48 0F "
    "8C 47 03 00 00 0F B7 D1 66 81 C9 00 80 48 89 D0 48 C1 E0 04 48 29 D0 48 "
    "8D 15 ?? ?? ?? ?? 48 C1 E0 04 48 8D 9C 02 A8 00 00 00 48 89 5C 24 28 48 "
    "8D 5C 02 08 48 8D 44 02 58 48 89 44 24 38 0F B7 C1 48 89 5C 24 30 89 44 "
    "24 60 8B 44 24 50 41 89 C4 39 44 24 14 0F 8C E2 02 00 00 44 89 6C 24 0C "
    "E9 AB 00 00 00 0F 1F 00 66 0F EF DB F3 41 0F 10 47 48 66 0F EF D2 F3 0F "
    "10 74 24 04 F3 0F 2A D8 F3 41 0F 2A D4 0F 28 C8 F3 0F 59 D8 F3 0F 59 D0 "
    "0F 2F F3 F3 0F 58 CB F3 0F 58 C2 72 09 0F 2F CE 0F 87 8E 00 00 00 F3 0F "
    "10 24 24 0F 2F E2 72 05 0F 2F C4 77 7F F3 0F 10 7C 24 04 F3 0F 10 2C 24 "
    "0F 28 F7 0F 28 E5 F3 0F 5D F1 F3 0F 5D E0 0F 28 CE 0F 28 C4 F3 0F 5F CB "
    "F3 0F 5F C2 F3 0F 5C F9 F3 0F 5C E8 0F 28 CF 0F 28 C5 F3 0F 59 CF F3 0F "
    "10 7C 24 10 F3 0F 59 C5 F3 0F 58 C8 0F 2F F9 73 33 41 83 C4 01 44 3B 64 "
    "24 14 0F 8F 28 02 00 00 F3 0F 10 7C 24 08 0F 2F 7C 24 4C 44 89 A4 24 84 "
    "00 00 00 8B 44 24 0C 89 84 24 80 00 00 00 0F 86 34 FF FF FF 49 8B 77 08 "
    "49 8B 3F 48 8D 94 24 80 00 00 00 E8 ?? ?? ?? ?? 48 89 C3 49 3B 47 08 74 "
    "B0 8B 84 24 80 00 00 00 39 03 75 A5 8B 84 24 84 00 00 00 39 43 04 75 99 "
    "48 8B 43 10 48 8B 73 08 48 89 C7 48 29 F7 48 89 FA 48 C1 FA 03 0F 84 95 "
    "02 00 00 48 B8 FF FF FF FF FF FF FF 0F 48 39 C2 0F 87 CF 02 00 00 E8 ?? "
    "?? ?? ?? 48 8B 73 08 49 89 C5 48 8B 43 10 48 89 C7 48 29 F7 49 8D 4C 3D "
    "00 48 89 4C 24 20 48 89 CB 48 39 F0 0F 84 46 02 00 00 48 89 FA 4C 89 EF "
    "E8 ?? ?? ?? ?? 4C 39 EB 0F 84 4A 01 00 00 48 8D 44 24 77 44 89 64 24 64 "
    "0F B6 6C 24 54 4C 89 EB 48 89 44 24 40 44 8B 64 24 60 4C 89 7C 24 58 4C "
    "89 6C 24 68 EB 19 66 2E 0F 1F 84 00 00 00 00 00 48 83 C3 08 48 39 5C 24 "
    "20 0F 84 F1 00 00 00 4C 8B 2B 41 80 BD F4 01 00 00 00 75 E4 F3 41 0F 10 "
    "0E F3 41 0F 10 5E 04 F3 41 0F 5C 8D E8 01 00 00 F3 41 0F 10 56 08 F3 41 "
    "0F 5C 9D EC 01 00 00 F3 41 0F 5C 95 F0 01 00 00 0F 28 C1 F3 0F 59 C1 F3 "
    "0F 59 DB F3 0F 59 D2 F3 0F 58 C3 F3 0F 58 C2 0F 2F 44 24 10 77 9A 48 8B "
    "4C 24 40 89 EA 44 89 E6 4C 89 EF E8 ?? ?? ?? ?? 41 89 C7 84 C0 75 4D 48 "
    "8B 44 24 28 8B 48 40 85 C9 0F 85 11 01 00 00 48 8B 44 24 30 8B 50 40 85 "
    "D2 0F 85 21 01 00 00 48 8B 44 24 38 B9 01 00 00 00 41 BF 01 00 00 00 8B "
    "40 40 85 C0 0F 85 26 01 00 00 89 EA 44 89 E6 4C 89 EF 44 88 7C 24 77 E8 "
    "?? ?? ?? ?? 80 7C 24 77 00 0F 84 29 FF FF FF 48 8B 7C 24 18 48 8D 74 24 "
    "78 4C 89 6C 24 78 48 83 C3 08 E8 ?? ?? ?? ?? 48 39 5C 24 20 0F 85 15 FF "
    "FF FF 66 0F 1F 44 00 00 4C 8B 7C 24 58 44 8B 64 24 64 4C 8B 6C 24 68 4D "
    "85 ED 0F 84 E1 FD FF FF 4C 89 EF 41 83 C4 01 E8 ?? ?? ?? ?? 44 3B 64 24 "
    "14 0F 8E D9 FD FF FF 90 44 8B 6C 24 0C 41 83 C5 01 44 3B 6C 24 48 0F 8E "
    "FE FC FF FF 48 8B 44 24 18 4C 8B 60 08 48 8B 28 4C 39 E5 0F 84 8D FA FF "
    "FF 4C 89 E0 BA 3F 00 00 00 4C 89 E6 48 89 EF 48 29 E8 4C 89 F1 48 C1 F8 "
    "03 48 0F BD C0 48 83 F0 3F 29 C2 48 63 D2 48 01 D2 E8 ?? ?? ?? ?? 4C 89 "
    "F2 4C 89 E6 48 89 EF E8 ?? ?? ?? ?? E9 4D FA FF FF 0F 1F 80 00 00 00 00 "
    "48 8B 74 24 28 49 8D BD 20 01 00 00 E8 ?? ?? ?? ?? 84 C0 0F 85 D6 FE FF "
    "FF 31 C9 E9 FA FE FF FF 48 8B 74 24 30 49 8D BD 20 01 00 00 E8 ?? ?? ?? "
    "?? 84 C0 0F 85 C6 FE FF FF EB DE 0F 1F 44 00 00 48 8B 74 24 38 49 8D BD "
    "20 01 00 00 E8 ?? ?? ?? ?? 83 F0 01 0F B6 C8 41 89 CF E9 BB FE FF FF 90 "
    "4C 39 6C 24 20 0F 85 C3 FD FF FF E9 FF FE FF FF 45 31 ED E9 8C FD FF FF "
    "0F 1F 84 00 00 00 00 00 48 8B 05 ?? ?? ?? ?? 44 0F B7 C2 31 F6 BA 01 00 "
    "00 00 44 0F B7 0D ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? C6 05 ?? ?? ?? ?? 01 "
    "48 8D 78 08 31 C0 E8 ?? ?? ?? ?? E9 8E F9 FF FF E8 ?? ?? ?? ?? E8 ?? ?? "
    "?? ??"
};
static_assert(registered_query.valid && registered_query.bytes.size() == 0x6C2);

inline constexpr dst::signatures::HexPattern first_wrapper{
    "F3 0F 1E FA 55 48 89 F5 31 D2 BE 01 00 00 00 53 48 89 FB 48 89 EF 48 83 "
    "EC 38 64 48 8B 04 25 28 00 00 00 48 89 44 24 28 31 C0 E8 ?? ?? ?? ?? 48 "
    "89 E7 48 89 C6 E8 ?? ?? ?? ?? 48 8B 03 48 8D 74 24 10 48 8B B8 A0 00 00 "
    "00 8B 04 24 89 44 24 10 48 8B 44 24 08 48 89 44 24 18 E8 ?? ?? ?? ?? 48 "
    "85 C0 74 64 48 8D 15 ?? ?? ?? ?? BE EE D8 FF FF 48 89 C3 48 89 EF E8 ?? "
    "?? ?? ?? 8B 43 08 66 0F EF C0 48 89 EF F2 48 0F 2A C0 E8 ?? ?? ?? ?? BE "
    "FE FF FF FF 48 89 EF E8 ?? ?? ?? ?? BE FE FF FF FF 48 89 EF E8 ?? ?? ?? "
    "?? 48 8B 44 24 28 64 48 33 04 25 28 00 00 00 75 19 48 83 C4 38 B8 01 00 "
    "00 00 5B 5D C3 0F 1F 00 48 89 EF E8 ?? ?? ?? ?? EB D7 E8 ?? ?? ?? ??"
};
static_assert(first_wrapper.valid && first_wrapper.bytes.size() == 0xD7);

inline constexpr dst::signatures::HexPattern first_query{
    "F3 0F 1E FA 41 55 41 54 49 89 FC 55 48 89 F5 53 48 83 EC 28 48 8B 9F F8 "
    "00 00 00 64 48 8B 04 25 28 00 00 00 48 89 44 24 18 31 C0 48 3B 9F 00 01 "
    "00 00 74 64 49 89 E5 EB 15 0F 1F 80 00 00 00 00 48 83 C3 08 49 39 9C 24 "
    "00 01 00 00 74 4A 48 8B 03 4C 89 EE 48 8D B8 20 01 00 00 8B 45 00 89 04 "
    "24 48 8B 45 08 48 89 44 24 08 E8 ?? ?? ?? ?? 84 C0 74 CD 48 8B 03 48 8B "
    "54 24 18 64 48 33 14 25 28 00 00 00 0F 85 BD 00 00 00 48 83 C4 28 5B 5D "
    "41 5C 41 5D C3 0F 1F 00 49 8B 9C 24 A8 00 00 00 49 3B 9C 24 B0 00 00 00 "
    "74 3E 49 89 E5 EB 0F 90 48 83 C3 08 49 39 9C 24 B0 00 00 00 74 2A 48 8B "
    "03 4C 89 EE 48 8D B8 20 01 00 00 8B 45 00 89 04 24 48 8B 45 08 48 89 44 "
    "24 08 E8 ?? ?? ?? ?? 84 C0 74 CD EB 8E 0F 1F 00 49 8B 9C 24 D8 00 00 00 "
    "49 39 9C 24 E0 00 00 00 74 46 49 89 E5 EB 0F 90 48 83 C3 08 49 39 9C 24 "
    "E0 00 00 00 74 32 48 8B 03 4C 89 EE 48 8D B8 20 01 00 00 8B 45 00 89 04 "
    "24 48 8B 45 08 48 89 44 24 08 E8 ?? ?? ?? ?? 84 C0 74 CD E9 3B FF FF FF "
    "0F 1F 84 00 00 00 00 00 31 C0 E9 2F FF FF FF E8 ?? ?? ?? ??"
};
static_assert(first_query.valid && first_query.bytes.size() == 0x14C);

inline constexpr dst::signatures::HexPattern contains_tag{
    "F3 0F 1E FA 8B 47 40 45 31 C0 85 C0 75 0A 44 89 C0 C3 66 0F 1F 44 00 00 "
    "48 8B 4F 30 48 C1 E0 02 44 8B 0E 48 8D 3C 01 48 C1 F8 02 0F 1F 44 00 00 "
    "48 85 C0 7E 1F 48 89 C2 48 D1 FA 48 8D 34 91 44 3B 0E 76 2C 48 29 D0 48 "
    "8D 4E 04 48 83 E8 01 48 85 C0 7F E1 45 31 C0 48 39 CF 74 B2 44 3B 09 41 "
    "0F 93 C0 44 89 C0 C3 66 0F 1F 84 00 00 00 00 00 48 89 D0 EB BB"
};
static_assert(contains_tag.valid && contains_tag.bytes.size() == 0x75);

// Shared operands must resolve to the already validated ordinary-query graph.
struct Reference { std::size_t at, displacement, size; find_profile::Symbol shared;
                   std::size_t group; find_profile::Kind kind; };
inline constexpr Reference registered_references[] = {
    {0x2D, 3, 7, find_profile::Symbol::count, 0, find_profile::Kind::Writable},
    {0x39, 2, 7, find_profile::Symbol::count, 1, find_profile::Kind::Writable},
    {0xAF, 4, 8, find_profile::Symbol::ref_43f0c8, 2, find_profile::Kind::Readable},
    {0xC9, 4, 8, find_profile::Symbol::ref_43f100, 3, find_profile::Kind::Readable},
    {0xD1, 4, 8, find_profile::Symbol::ref_43e4c4, 4, find_profile::Kind::Readable},
    {0x128, 4, 8, find_profile::Symbol::ref_43dc1c, 5, find_profile::Kind::Readable},
    {0x176, 4, 8, find_profile::Symbol::ref_43dc1c, 5, find_profile::Kind::Readable},
    {0x1C8, 4, 8, find_profile::Symbol::ref_43dc1c, 5, find_profile::Kind::Readable},
    {0x21C, 4, 8, find_profile::Symbol::ref_43dc1c, 5, find_profile::Kind::Readable},
    {0x26F, 3, 7, find_profile::Symbol::count, 0, find_profile::Kind::Writable},
    {0x39B, 1, 5, find_profile::Symbol::ref_1b5f50, 6, find_profile::Kind::Executable},
    {0x3EE, 1, 5, find_profile::Symbol::game_new, 7, find_profile::Kind::Executable},
    {0x420, 1, 5, find_profile::Symbol::ref_3f940, 8, find_profile::Kind::Executable},
    {0x4D3, 1, 5, find_profile::Symbol::ref_1aa5b0, 9, find_profile::Kind::Executable},
    {0x527, 1, 5, find_profile::Symbol::ref_1aa600, 10, find_profile::Kind::Executable},
    {0x54A, 1, 5, find_profile::Symbol::ref_1b4c90, 11, find_profile::Kind::Executable},
    {0x57F, 1, 5, find_profile::Symbol::game_delete, 12, find_profile::Kind::Executable},
    {0x5E1, 1, 5, find_profile::Symbol::sort_partition, 13, find_profile::Kind::Executable},
    {0x5EF, 1, 5, find_profile::Symbol::sort_finish, 14, find_profile::Kind::Executable},
    {0x60C, 1, 5, find_profile::Symbol::ref_345930, 15, find_profile::Kind::Executable},
    {0x62C, 1, 5, find_profile::Symbol::ref_3458a0, 16, find_profile::Kind::Executable},
    {0x64C, 1, 5, find_profile::Symbol::ref_345930, 15, find_profile::Kind::Executable},
    {0x680, 3, 7, find_profile::Symbol::count, 17, find_profile::Kind::Writable},
    {0x692, 4, 8, find_profile::Symbol::count, 0, find_profile::Kind::Writable},
    {0x69A, 3, 7, find_profile::Symbol::count, 18, find_profile::Kind::Readable},
    {0x6A1, 2, 7, find_profile::Symbol::count, 1, find_profile::Kind::Writable},
    {0x6AE, 1, 5, find_profile::Symbol::count, 19, find_profile::Kind::Executable},
    {0x6B8, 1, 5, find_profile::Symbol::ref_3fba0, 20, find_profile::Kind::Executable},
    {0x6BD, 1, 5, find_profile::Symbol::ref_3f820, 21, find_profile::Kind::Executable},
};
inline constexpr std::size_t reference_groups = 22;

// Four CALLs in the registered query; the Lua wrapper is left intact.
inline constexpr std::size_t allocate_offset = 0x3EE;
inline constexpr std::size_t release_offset = 0x57F;
inline constexpr std::size_t sort_partition_offset = 0x5E1;
inline constexpr std::size_t sort_finish_offset = 0x5EF;
inline constexpr std::size_t first_query_call = 0x5A;
inline constexpr std::size_t contains_calls[] = {0x6A, 0xDA, 0x12A};
// After ENDBR64: push r15/r14/r13/r12/rbp/rbx; sub rsp,0x98.
inline constexpr unsigned char registered_prologue[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x98, 0x00, 0x00, 0x00};
inline constexpr std::size_t entity_tag_set = 0x120;
inline constexpr std::size_t tag_data = 0x30;
inline constexpr std::size_t tag_count = 0x40;
// Native order, not a distance order; no persistent entity/tag index.
inline constexpr std::size_t first_list_offsets[] = {0xF8, 0xA8, 0xD8};

} // namespace fl_server_patch::find_extra_profile
