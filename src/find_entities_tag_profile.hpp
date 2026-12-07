#pragma once
#include "rpc_signatures.hpp"

namespace fl_server_patch::find_tag_profile {
// Linux 762172 shapes, matched without fixed runtime RVAs.
// External branch/RIP operands masked; internal branches and layout exact.
inline constexpr dst::signatures::HexPattern add_wrapper{
    "F3 0F 1E FA 53 49 89 F0 48 83 EC 30 48 8B 1F 64 48 8B 04 25 28 00 00 00 "
    "48 89 44 24 28 31 C0 48 8B 47 08 48 85 C0 74 0F 8B 90 A8 00 00 00 3B 57 "
    "14 0F 87 89 00 00 00 48 85 DB 74 65 4C 89 C7 31 D2 BE 01 00 00 00 E8 ?? "
    "?? ?? ?? 48 89 E7 C7 04 24 00 00 00 00 48 89 C6 48 8B 05 ?? ?? ?? ?? 48 "
    "89 44 24 08 E8 ?? ?? ?? ?? 8B 04 24 48 8D 74 24 10 48 8D BB 20 01 00 00 "
    "89 44 24 10 48 8B 44 24 08 48 89 44 24 18 E8 ?? ?? ?? ?? 48 C7 83 00 01 "
    "00 00 FF FF FF FF 48 C7 83 08 01 00 00 FF FF FF FF 48 8B 44 24 28 64 48 "
    "33 04 25 28 00 00 00 75 44 48 83 C4 30 31 C0 5B C3 0F 1F 80 00 00 00 00 "
    "48 85 DB 74 2B 8B 4F 10 39 4B 08 74 13 48 C7 07 00 00 00 00 8B 80 A8 00 "
    "00 00 89 47 14 EB C2 90 89 57 14 E9 54 FF FF FF 0F 1F 84 00 00 00 00 00 "
    "89 57 14 EB AC E8 ?? ?? ?? ??"
};
static_assert(add_wrapper.valid && add_wrapper.bytes.size() == 250);

inline constexpr dst::signatures::HexPattern remove_wrapper{
    "F3 0F 1E FA 53 49 89 F0 48 83 EC 30 48 8B 1F 64 48 8B 04 25 28 00 00 00 "
    "48 89 44 24 28 31 C0 48 8B 47 08 48 85 C0 74 0B 8B 90 A8 00 00 00 3B 57 "
    "14 77 75 48 85 DB 74 52 4C 89 C7 31 D2 BE 01 00 00 00 E8 ?? ?? ?? ?? 48 "
    "89 E7 48 89 C6 E8 ?? ?? ?? ?? 8B 04 24 48 8D 74 24 10 48 8D BB 20 01 00 "
    "00 89 44 24 10 48 8B 44 24 08 48 89 44 24 18 E8 ?? ?? ?? ?? 48 C7 83 00 "
    "01 00 00 FF FF FF FF 48 C7 83 08 01 00 00 FF FF FF FF 48 8B 44 24 28 64 "
    "48 33 04 25 28 00 00 00 75 4B 48 83 C4 30 31 C0 5B C3 66 0F 1F 44 00 00 "
    "48 85 DB 74 33 8B 4F 10 39 4B 08 74 1B 48 C7 07 00 00 00 00 8B 80 A8 00 "
    "00 00 89 47 14 EB C3 66 0F 1F 84 00 00 00 00 00 89 57 14 E9 60 FF FF FF "
    "0F 1F 84 00 00 00 00 00 89 57 14 EB A5 E8 ?? ?? ?? ??"
};
static_assert(remove_wrapper.valid && remove_wrapper.bytes.size() == 234);

inline constexpr dst::signatures::HexPattern insert_tag{
    "F3 0F 1E FA 41 56 41 55 41 54 49 89 FC 41 8B 44 24 40 55 53 48 8B 7F 30 "
    "48 89 C2 8B 2E 48 C1 E0 02 4C 8D 2C 07 48 89 FB 48 C1 F8 02 0F 1F 40 00 "
    "48 85 C0 7E 1E 48 89 C1 48 D1 F9 48 8D 34 8B 3B 2E 76 6D 48 29 C8 48 8D "
    "5E 04 48 83 E8 01 48 85 C0 7F E2 49 39 DD 74 04 39 2B 74 45 49 89 DE 49 "
    "29 FE 49 39 FC 75 05 83 FA 0B 77 71 48 89 DE 49 39 7C 24 38 74 4A 49 39 "
    "DD 74 18 4C 89 EA 4A 8D 7C 37 04 48 29 DA E8 ?? ?? ?? ?? 49 8B 74 24 30 "
    "4C 01 F6 89 2E 41 83 44 24 40 01 41 C6 44 24 48 01 5B 5D 41 5C 41 5D 41 "
    "5E C3 66 0F 1F 44 00 00 48 89 C8 E9 78 FF FF FF 0F 1F 84 00 00 00 00 00 "
    "41 3B 54 24 44 75 AF 8D 72 10 4C 89 E7 E8 ?? ?? ?? ?? 49 8B 7C 24 30 4A "
    "8D 34 37 EB 99 BE 20 00 00 00 4C 89 E7 E8 ?? ?? ?? ?? 49 8B 7C 24 30 4A "
    "8D 34 37 EB 81"
};
static_assert(insert_tag.valid && insert_tag.bytes.size() == 245);

inline constexpr dst::signatures::HexPattern erase_tag{
    "F3 0F 1E FA 8B 57 40 49 89 F1 48 8B 47 30 41 8B 09 48 89 D6 48 C1 E2 02 "
    "49 89 D1 4C 8D 04 10 49 C1 F9 02 48 C1 FA 04 0F 84 8D 00 00 00 48 C1 E2 "
    "04 48 01 C2 EB 2E 66 2E 0F 1F 84 00 00 00 00 00 3B 48 04 0F 84 A7 00 00 "
    "00 3B 48 08 0F 84 AE 00 00 00 3B 48 0C 0F 84 B5 00 00 00 48 83 C0 10 48 "
    "39 C2 74 4C 3B 08 75 D8 49 39 C0 74 6D 48 8D 50 04 49 39 D0 74 27 66 2E "
    "0F 1F 84 00 00 00 00 00 8B 32 39 F1 74 06 89 30 48 83 C0 04 48 83 C2 04 "
    "49 39 D0 75 EB 49 39 C0 74 40 8B 77 40 83 EE 01 C6 47 48 01 89 77 40 C3 "
    "0F 1F 84 00 00 00 00 00 4D 89 C1 49 29 C1 49 C1 F9 02 49 83 F9 02 74 0E "
    "49 83 F9 03 75 1A 3B 08 74 9E 48 83 C0 04 3B 08 74 96 48 83 C0 04 3B 08 "
    "74 8E C3 0F 1F 44 00 00 49 83 F9 01 74 F0 C3 66 0F 1F 84 00 00 00 00 00 "
    "48 83 C0 04 E9 6F FF FF FF 0F 1F 80 00 00 00 00 48 83 C0 08 E9 5F FF FF "
    "FF 0F 1F 80 00 00 00 00 48 83 C0 0C E9 4F FF FF FF"
};
static_assert(erase_tag.valid && erase_tag.bytes.size() == 281);

inline constexpr std::size_t add_call = 0x86;
inline constexpr std::size_t remove_call = 0x6F;
inline constexpr unsigned char clear_ids[] = {0x48, 0xC7, 0x83, 0x00, 0x01, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x48, 0xC7, 0x83, 0x08, 0x01, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
inline constexpr std::size_t block_size = 5 + sizeof(clear_ids);
} // namespace fl_server_patch::find_tag_profile
