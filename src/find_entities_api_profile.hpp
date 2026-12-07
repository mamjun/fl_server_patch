#pragma once
#include "rpc_signatures.hpp"
#include "find_entities_profile.hpp"

namespace fl_server_patch::find_api_profile {
// Linux 762172 full shapes; client_record refreshed from Linux 765779.
// No fixed RVA is used at runtime.
struct Reference { std::size_t at, displacement, size; find_profile::Symbol shared;
                   std::size_t group; find_profile::Kind kind; };
inline constexpr dst::signatures::HexPattern count_wrapper{
    "F3 0F 1E FA 41 57 49 89 FF 48 89 F7 41 56 41 55 41 54 55 48 89 F5 53 48 "
    "81 EC 58 01 00 00 64 48 8B 04 25 28 00 00 00 48 89 84 24 48 01 00 00 31 "
    "C0 4C 8D 64 24 50 4C 8D B4 24 A0 00 00 00 E8 ?? ?? ?? ?? 4C 89 E7 4C 8D "
    "AC 24 F0 00 00 00 89 C3 E8 ?? ?? ?? ?? 4C 89 F7 E8 ?? ?? ?? ?? 4C 89 EF "
    "E8 ?? ?? ?? ?? BE 03 00 00 00 48 89 EF E8 ?? ?? ?? ?? BE 02 00 00 00 48 "
    "89 EF F2 0F 11 44 24 08 E8 ?? ?? ?? ?? BE 01 00 00 00 48 89 EF F2 0F 11 "
    "04 24 E8 ?? ?? ?? ?? F2 0F 10 14 24 BE 04 00 00 00 48 89 EF F2 0F 10 4C "
    "24 08 F2 0F 5A C0 F3 0F 11 44 24 14 F2 0F 5A D2 F3 0F 11 54 24 18 F2 0F "
    "5A C9 F3 0F 11 4C 24 1C E8 ?? ?? ?? ?? 66 0F EF DB F2 0F 5A D8 F3 0F 11 "
    "1C 24 83 FB 04 0F 8F 0D 01 00 00 48 8D 74 24 20 4C 89 E7 C7 44 24 20 13 "
    "0C 1A 32 48 8D 5C 24 30 48 C7 44 24 28 00 00 00 00 E8 ?? ?? ?? ?? 84 C0 "
    "0F 84 42 01 00 00 BE 14 00 00 00 48 89 DF 48 C7 44 24 30 00 00 00 00 48 "
    "C7 44 24 38 00 00 00 00 48 C7 44 24 40 00 00 00 00 E8 ?? ?? ?? ?? 49 8B "
    "07 31 D2 F3 0F 10 04 24 8B 8C 24 E0 00 00 00 8B B4 24 90 00 00 00 49 89 "
    "D0 49 89 D9 48 8B B8 A0 00 00 00 8B 84 24 30 01 00 00 85 C0 4D 0F 45 C5 "
    "85 C9 48 89 D1 49 0F 45 CE 85 F6 49 0F 45 D4 48 8D 74 24 14 E8 ?? ?? ?? "
    "?? 48 8B 74 24 38 48 2B 74 24 30 48 89 EF 48 C1 FE 03 E8 ?? ?? ?? ?? 48 "
    "8B 7C 24 30 48 85 FF 74 05 E8 ?? ?? ?? ?? 4C 89 EF E8 ?? ?? ?? ?? 4C 89 "
    "F7 E8 ?? ?? ?? ?? 4C 89 E7 E8 ?? ?? ?? ?? 48 8B 84 24 48 01 00 00 64 48 "
    "33 04 25 28 00 00 00 0F 85 C0 00 00 00 48 81 C4 58 01 00 00 B8 01 00 00 "
    "00 5B 5D 41 5C 41 5D 41 5E 41 5F C3 0F 1F 40 00 BE 05 00 00 00 48 89 EF "
    "E8 ?? ?? ?? ?? 4C 89 E6 48 89 EF E8 ?? ?? ?? ?? 83 FB 05 0F 84 D2 FE FF "
    "FF BE 06 00 00 00 48 89 EF E8 ?? ?? ?? ?? 4C 89 F6 48 89 EF E8 ?? ?? ?? "
    "?? 83 FB 06 0F 84 B1 FE FF FF 48 89 EF BE 07 00 00 00 E8 ?? ?? ?? ?? 4C "
    "89 EE 48 89 EF E8 ?? ?? ?? ?? E9 94 FE FF FF 90 48 89 DE 4C 89 EF C7 44 "
    "24 30 13 0C 1A 32 48 C7 44 24 38 00 00 00 00 E8 ?? ?? ?? ?? 84 C0 0F 85 "
    "9A FE FF FF 48 89 DE 4C 89 F7 C7 44 24 30 13 0C 1A 32 48 C7 44 24 38 00 "
    "00 00 00 E8 ?? ?? ?? ?? E9 79 FE FF FF E8 ?? ?? ?? ??"
};
static_assert(count_wrapper.valid && count_wrapper.bytes.size() == 666);
inline constexpr Reference count_wrapper_references[] = {
    {0x3E, 1, 5, find_profile::Symbol::count, 0, find_profile::Kind::Executable},
    {0x50, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0x58, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0x60, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0x6D, 1, 5, find_profile::Symbol::count, 2, find_profile::Kind::Executable},
    {0x80, 1, 5, find_profile::Symbol::count, 2, find_profile::Kind::Executable},
    {0x92, 1, 5, find_profile::Symbol::count, 2, find_profile::Kind::Executable},
    {0xC8, 1, 5, find_profile::Symbol::count, 2, find_profile::Kind::Executable},
    {0x101, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x131, 1, 5, find_profile::Symbol::count, 4, find_profile::Kind::Executable},
    {0x17C, 1, 5, find_profile::Symbol::count, 5, find_profile::Kind::Executable},
    {0x192, 1, 5, find_profile::Symbol::count, 6, find_profile::Kind::Executable},
    {0x1A1, 1, 5, find_profile::Symbol::game_delete, 7, find_profile::Kind::Executable},
    {0x1A9, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x1B1, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x1B9, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x1F8, 1, 5, find_profile::Symbol::count, 9, find_profile::Kind::Executable},
    {0x203, 1, 5, find_profile::Symbol::count, 10, find_profile::Kind::Executable},
    {0x219, 1, 5, find_profile::Symbol::count, 9, find_profile::Kind::Executable},
    {0x224, 1, 5, find_profile::Symbol::count, 10, find_profile::Kind::Executable},
    {0x23A, 1, 5, find_profile::Symbol::count, 9, find_profile::Kind::Executable},
    {0x245, 1, 5, find_profile::Symbol::count, 10, find_profile::Kind::Executable},
    {0x267, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x28B, 1, 5, find_profile::Symbol::count, 11, find_profile::Kind::Executable},
    {0x295, 1, 5, find_profile::Symbol::ref_3fba0, 12, find_profile::Kind::Executable},
};
inline constexpr dst::signatures::HexPattern client_list{
    "F3 0F 1E FA 41 57 41 56 41 55 49 89 F5 41 54 55 53 48 83 EC 58 48 89 7C "
    "24 18 48 8B 3D ?? ?? ?? ?? 48 8D 5C 24 30 64 48 8B 04 25 28 00 00 00 48 "
    "89 44 24 48 31 C0 48 89 5C 24 38 48 89 5C 24 30 48 C7 44 24 40 00 00 00 "
    "00 E8 ?? ?? ?? ?? 48 8D 4C 24 20 4C 8B 60 18 48 83 C0 08 48 89 4C 24 10 "
    "48 89 04 24 49 39 C4 75 1C E9 32 01 00 00 66 90 4C 89 E7 E8 ?? ?? ?? ?? "
    "49 89 C4 48 3B 04 24 0F 84 1B 01 00 00 4D 8B 7C 24 30 41 0F B6 AF 2A 03 "
    "00 00 40 84 ED 75 D9 48 8B 3D ?? ?? ?? ?? E8 ?? ?? ?? ?? 49 8B BF A0 01 "
    "00 00 48 89 C6 41 0F B7 87 A8 01 00 00 48 89 7C 24 20 48 8B 7C 24 10 66 "
    "89 44 24 28 E8 ?? ?? ?? ?? 4C 8B 35 ?? ?? ?? ?? 88 44 24 08 41 80 BE D1 "
    "02 00 00 00 74 6A 48 8B 3D ?? ?? ?? ?? E8 ?? ?? ?? ?? 49 8B 97 C8 01 00 "
    "00 48 3B 50 08 0F 84 3D 02 00 00 41 80 BF 2A 03 00 00 00 BF 20 00 00 00 "
    "41 0F 94 C6 E8 ?? ?? ?? ?? 49 8D 8F C0 01 00 00 48 89 DE 48 89 C7 0F B6 "
    "44 24 08 40 88 6F 11 88 47 10 44 88 77 12 48 89 4F 18 E8 ?? ?? ?? ?? 48 "
    "83 44 24 40 01 E9 2E FF FF FF 66 0F 1F 44 00 00 4C 89 F7 E8 ?? ?? ?? ?? "
    "4C 89 F7 48 89 C6 E8 ?? ?? ?? ?? 48 85 C0 74 9B 48 8B 90 C8 01 00 00 49 "
    "3B 97 C8 01 00 00 75 8B 48 85 D2 0F 84 57 03 00 00 49 8B B7 C0 01 00 00 "
    "48 8B B8 C0 01 00 00 E8 ?? ?? ?? ?? 85 C0 40 0F 94 C5 E9 64 FF FF FF 66 "
    "0F 1F 84 00 00 00 00 00 4C 8B 35 ?? ?? ?? ?? 41 83 7E 08 01 0F 8E AE 01 "
    "00 00 4D 8B A6 F0 00 00 00 49 8D 86 E0 00 00 00 48 89 44 24 08 49 39 C4 "
    "0F 84 EE 00 00 00 66 90 48 8B 6C 24 30 4D 8B 74 24 40 48 39 DD 74 17 49 "
    "8B 56 08 4C 8B 7D 18 49 39 57 08 74 7B 48 8B 6D 00 48 39 DD 75 ED 48 8B "
    "2D ?? ?? ?? ?? 80 BD D1 02 00 00 00 0F 85 EE 00 00 00 48 89 EF E8 ?? ?? "
    "?? ?? 48 89 EF 48 89 C6 E8 ?? ?? ?? ?? 48 85 C0 74 11 48 8B 90 C8 01 00 "
    "00 49 3B 56 08 0F 84 AD 02 00 00 31 ED BF 20 00 00 00 E8 ?? ?? ?? ?? 48 "
    "89 DE C6 40 10 00 48 89 C7 40 88 68 11 C6 40 12 01 4C 89 70 18 E8 ?? ?? "
    "?? ?? 48 83 44 24 40 01 EB 44 66 0F 1F 44 00 00 48 85 D2 74 1B 49 8B 36 "
    "49 8B 3F 48 89 14 24 E8 ?? ?? ?? ?? 48 8B 14 24 85 C0 0F 85 65 FF FF FF "
    "80 7D 10 00 0F 85 5B FF FF FF 41 8B 57 58 85 D2 75 0C 41 8B 76 58 85 F6 "
    "74 04 4C 89 75 18 4C 89 E7 E8 ?? ?? ?? ?? 49 89 C4 48 3B 44 24 08 0F 85 "
    "14 FF FF FF 48 89 DF E8 ?? ?? ?? ?? 31 C0 48 39 5C 24 30 0F 85 67 01 00 "
    "00 48 8B 4C 24 48 64 48 33 0C 25 28 00 00 00 0F 85 41 03 00 00 48 83 C4 "
    "58 5B 5D 41 5C 41 5D 41 5E 41 5F C3 0F 1F 40 00 48 8B 3D ?? ?? ?? ?? E8 "
    "?? ?? ?? ?? 49 8B 56 08 48 3B 50 08 0F 85 21 FF FF FF 48 85 D2 0F 84 8E "
    "02 00 00 48 8B 30 49 8B 3E E8 ?? ?? ?? ?? 85 C0 40 0F 94 C5 E9 04 FF FF "
    "FF 0F 1F 80 00 00 00 00 48 85 D2 0F 84 8F 01 00 00 49 8B BF C0 01 00 00 "
    "48 8B 30 E8 ?? ?? ?? ?? 85 C0 40 0F 94 C5 E9 A0 FD FF FF 0F 1F 44 00 00 "
    "0F 85 56 FF FF FF 49 8B 86 90 00 00 00 48 85 C0 0F 84 46 FF FF FF 48 8B "
    "40 20 4C 8B 30 48 89 44 24 08 49 39 C6 0F 84 31 FF FF FF 0F 1F 44 00 00 "
    "48 8B 6C 24 30 49 8D 46 10 48 89 04 24 48 39 DD 74 1B 4D 8B 66 18 4C 8B "
    "7D 18 4D 39 67 08 0F 84 54 01 00 00 48 8B 6D 00 48 39 DD 75 E9 48 8B 2D "
    "?? ?? ?? ?? 80 BD D1 02 00 00 00 0F 84 E2 01 00 00 48 8B 3D ?? ?? ?? ?? "
    "E8 ?? ?? ?? ?? 49 8B 56 18 48 3B 50 08 0F 84 15 02 00 00 31 ED BF 20 00 "
    "00 00 E8 ?? ?? ?? ?? 48 89 DE C6 40 10 00 48 89 C7 40 88 68 11 C6 40 12 "
    "01 48 8B 04 24 48 89 47 18 E8 ?? ?? ?? ?? 48 83 44 24 40 01 0F 1F 40 00 "
    "4D 8B 36 4C 3B 74 24 08 0F 85 62 FF FF FF E9 89 FE FF FF 0F 1F 44 00 00 "
    "31 D2 31 F6 4C 89 EF E8 ?? ?? ?? ?? 48 83 7C 24 40 01 0F 87 08 01 00 00 "
    "48 8B 6C 24 30 48 39 DD 74 67 45 31 E4 0F 1F 00 80 7D 12 00 74 33 41 83 "
    "C4 01 66 0F EF C0 4C 89 EF F2 41 0F 2A C4 E8 ?? ?? ?? ?? 48 8B 7C 24 18 "
    "4C 89 EE 48 8D 55 10 E8 ?? ?? ?? ?? BE FD FF FF FF 4C 89 EF E8 ?? ?? ?? "
    "?? 48 8B 6D 00 48 39 DD 75 BE 48 8B 6C 24 30 48 39 DD 74 15 0F 1F 40 00 "
    "48 89 EF 48 8B 6D 00 E8 ?? ?? ?? ?? 48 39 DD 75 EF B8 01 00 00 00 E9 06 "
    "FE FF FF 0F 1F 44 00 00 BD 01 00 00 00 E9 21 FC FF FF 66 0F 1F 44 00 00 "
    "48 85 D2 0F 84 C0 00 00 00 48 8B B8 C0 01 00 00 49 8B 36 E8 ?? ?? ?? ?? "
    "85 C0 40 0F 94 C5 E9 32 FD FF FF 0F 1F 44 00 00 4D 85 E4 74 17 49 8B 76 "
    "10 49 8B 3F 4C 89 E2 E8 ?? ?? ?? ?? 85 C0 0F 85 90 FE FF FF 80 7D 10 00 "
    "0F 85 86 FE FF FF 41 8B 47 58 85 C0 0F 85 E6 FE FF FF 41 8B 4E 68 85 C9 "
    "0F 84 DA FE FF FF 48 8B 04 24 48 89 45 18 E9 CD FE FF FF 0F 1F 44 00 00 "
    "48 8B 3D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 6C 24 30 80 B8 85 02 00 00 00 "
    "0F 84 DF FE FF FF 80 7D 10 00 0F 84 D5 FE FF FF 48 8B 45 00 80 78 11 00 "
    "0F 84 C7 FE FF FF 48 89 EF 48 83 6C 24 40 01 E8 ?? ?? ?? ?? 48 89 EF E8 "
    "?? ?? ?? ?? E9 A7 FE FF FF BD 01 00 00 00 E9 82 FC FF FF 48 89 EF E8 ?? "
    "?? ?? ?? 48 89 EF 48 89 C6 E8 ?? ?? ?? ?? 48 85 C0 0F 84 1C FE FF FF 48 "
    "8B 90 C8 01 00 00 49 3B 56 18 0F 85 0B FE FF FF 48 85 D2 74 37 49 8B 76 "
    "10 48 8B B8 C0 01 00 00 E8 ?? ?? ?? ?? 85 C0 40 0F 94 C5 E9 ED FD FF FF "
    "48 85 D2 74 17 49 8B 7E 10 48 8B 30 E8 ?? ?? ?? ?? 85 C0 40 0F 94 C5 E9 "
    "D1 FD FF FF BD 01 00 00 00 E9 C7 FD FF FF E8 ?? ?? ?? ??"
};
static_assert(client_list.valid && client_list.bytes.size() == 1579);
inline constexpr Reference client_list_references[] = {
    {0x1A, 3, 7, find_profile::Symbol::count, 0, find_profile::Kind::Writable},
    {0x49, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0x73, 1, 5, find_profile::Symbol::count, 2, find_profile::Kind::Executable},
    {0x97, 3, 7, find_profile::Symbol::count, 0, find_profile::Kind::Writable},
    {0x9E, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0xC4, 1, 5, find_profile::Symbol::count, 4, find_profile::Kind::Executable},
    {0xC9, 3, 7, find_profile::Symbol::count, 0, find_profile::Kind::Writable},
    {0xDE, 3, 7, find_profile::Symbol::count, 5, find_profile::Kind::Writable},
    {0xE5, 1, 5, find_profile::Symbol::count, 6, find_profile::Kind::Executable},
    {0x10C, 1, 5, find_profile::Symbol::game_new, 7, find_profile::Kind::Executable},
    {0x132, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x14B, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x156, 1, 5, find_profile::Symbol::count, 9, find_profile::Kind::Executable},
    {0x187, 1, 5, find_profile::Symbol::count, 10, find_profile::Kind::Executable},
    {0x1A0, 3, 7, find_profile::Symbol::count, 11, find_profile::Kind::Writable},
    {0x1F6, 3, 7, find_profile::Symbol::count, 0, find_profile::Kind::Writable},
    {0x20D, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x218, 1, 5, find_profile::Symbol::count, 9, find_profile::Kind::Executable},
    {0x23A, 1, 5, find_profile::Symbol::game_new, 7, find_profile::Kind::Executable},
    {0x255, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x277, 1, 5, find_profile::Symbol::count, 10, find_profile::Kind::Executable},
    {0x2A9, 1, 5, find_profile::Symbol::count, 2, find_profile::Kind::Executable},
    {0x2BF, 1, 5, find_profile::Symbol::count, 12, find_profile::Kind::Executable},
    {0x2F8, 3, 7, find_profile::Symbol::count, 5, find_profile::Kind::Writable},
    {0x2FF, 1, 5, find_profile::Symbol::count, 6, find_profile::Kind::Executable},
    {0x321, 1, 5, find_profile::Symbol::count, 10, find_profile::Kind::Executable},
    {0x34B, 1, 5, find_profile::Symbol::count, 10, find_profile::Kind::Executable},
    {0x3BD, 3, 7, find_profile::Symbol::count, 0, find_profile::Kind::Writable},
    {0x3D1, 3, 7, find_profile::Symbol::count, 5, find_profile::Kind::Writable},
    {0x3D8, 1, 5, find_profile::Symbol::count, 6, find_profile::Kind::Executable},
    {0x3F2, 1, 5, find_profile::Symbol::game_new, 7, find_profile::Kind::Executable},
    {0x411, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x43F, 1, 5, find_profile::Symbol::count, 13, find_profile::Kind::Executable},
    {0x476, 1, 5, find_profile::Symbol::count, 14, find_profile::Kind::Executable},
    {0x487, 1, 5, find_profile::Symbol::count, 15, find_profile::Kind::Executable},
    {0x494, 1, 5, find_profile::Symbol::count, 16, find_profile::Kind::Executable},
    {0x4B7, 1, 5, find_profile::Symbol::game_delete, 17, find_profile::Kind::Executable},
    {0x4F3, 1, 5, find_profile::Symbol::count, 10, find_profile::Kind::Executable},
    {0x517, 1, 5, find_profile::Symbol::count, 10, find_profile::Kind::Executable},
    {0x558, 3, 7, find_profile::Symbol::count, 0, find_profile::Kind::Writable},
    {0x55F, 1, 5, find_profile::Symbol::count, 18, find_profile::Kind::Executable},
    {0x597, 1, 5, find_profile::Symbol::count, 19, find_profile::Kind::Executable},
    {0x59F, 1, 5, find_profile::Symbol::game_delete, 17, find_profile::Kind::Executable},
    {0x5B6, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x5C1, 1, 5, find_profile::Symbol::count, 9, find_profile::Kind::Executable},
    {0x5F0, 1, 5, find_profile::Symbol::count, 10, find_profile::Kind::Executable},
    {0x60C, 1, 5, find_profile::Symbol::count, 10, find_profile::Kind::Executable},
    {0x626, 1, 5, find_profile::Symbol::ref_3fba0, 20, find_profile::Kind::Executable},
};
inline constexpr dst::signatures::HexPattern client_record{
    "F3 0F 1E FA 41 56 41 55 41 54 55 48 89 F5 31 F6 53 48 89 EF 48 89 D3 31 "
    "D2 E8 ?? ?? ?? ?? 4C 8B 63 08 48 89 EF 49 8B 34 24 4D 8D 6C 24 20 E8 ?? "
    "?? ?? ?? 48 8D 15 ?? ?? ?? ?? BE FE FF FF FF 48 89 EF E8 ?? ?? ?? ?? 80 "
    "3B 00 0F 84 E0 03 00 00 48 8B 3D ?? ?? ?? ?? 4D 8D 6C 24 20 E8 ?? ?? ?? "
    "?? 80 B8 84 02 00 00 00 0F 84 C2 03 00 00 49 8B 44 24 50 48 89 EF 4C 8D "
    "35 ?? ?? ?? ?? 48 8B 70 20 E8 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? BE FE FF "
    "FF FF 48 89 EF E8 ?? ?? ?? ?? 49 8D 7C 24 58 E8 ?? ?? ?? ?? 48 39 05 ?? "
    "?? ?? ?? 48 89 EF 48 89 C6 49 0F 44 F6 E8 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? "
    "?? BE FE FF FF FF 48 89 EF E8 ?? ?? ?? ?? 49 8D 7C 24 68 E8 ?? ?? ?? ?? "
    "48 39 05 ?? ?? ?? ?? 48 89 EF 48 89 C6 49 0F 44 F6 E8 ?? ?? ?? ?? 48 89 "
    "EF BE FE FF FF FF 48 8D 15 ?? ?? ?? ?? E8 ?? ?? ?? ?? 41 8B BC 24 88 00 "
    "00 00 85 FF 0F 85 F6 04 00 00 41 8B B4 24 98 00 00 00 85 F6 0F 85 96 04 "
    "00 00 41 8B 8C 24 A8 00 00 00 85 C9 0F 85 36 04 00 00 41 8B 94 24 B8 00 "
    "00 00 85 D2 0F 85 D6 03 00 00 41 8B 84 24 C8 00 00 00 85 C0 0F 85 76 03 "
    "00 00 48 89 EE 4C 89 E7 E8 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? BE FE FF FF "
    "FF 48 89 EF E8 ?? ?? ?? ?? 48 89 EE 4C 89 E7 E8 ?? ?? ?? ?? 48 8D 15 ?? "
    "?? ?? ?? BE FE FF FF FF 48 89 EF E8 ?? ?? ?? ?? 31 D2 BE 04 00 00 00 48 "
    "89 EF E8 ?? ?? ?? ?? BE 01 00 00 00 48 89 EF E8 ?? ?? ?? ?? 41 0F B6 44 "
    "24 78 48 89 EF 66 0F EF C0 F3 0F 2A C0 F3 0F 5E 05 ?? ?? ?? ?? F3 0F 5A "
    "C0 E8 ?? ?? ?? ?? BE FD FF FF FF 48 89 EF E8 ?? ?? ?? ?? BE 02 00 00 00 "
    "48 89 EF E8 ?? ?? ?? ?? 41 0F B6 44 24 79 48 89 EF 66 0F EF C0 F3 0F 2A "
    "C0 F3 0F 5E 05 ?? ?? ?? ?? F3 0F 5A C0 E8 ?? ?? ?? ?? BE FD FF FF FF 48 "
    "89 EF E8 ?? ?? ?? ?? BE 03 00 00 00 48 89 EF E8 ?? ?? ?? ?? 41 0F B6 44 "
    "24 7A 48 89 EF 66 0F EF C0 F3 0F 2A C0 F3 0F 5E 05 ?? ?? ?? ?? F3 0F 5A "
    "C0 E8 ?? ?? ?? ?? BE FD FF FF FF 48 89 EF E8 ?? ?? ?? ?? BE 04 00 00 00 "
    "48 89 EF E8 ?? ?? ?? ?? 41 0F B6 44 24 7B 48 89 EF 66 0F EF C0 F3 0F 2A "
    "C0 F3 0F 5E 05 ?? ?? ?? ?? F3 0F 5A C0 E8 ?? ?? ?? ?? BE FD FF FF FF 48 "
    "89 EF E8 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? BE FE FF FF FF 48 89 EF E8 ?? "
    "?? ?? ?? 41 0F B6 44 24 7C 66 0F EF C0 48 89 EF F2 0F 2A C0 E8 ?? ?? ?? "
    "?? 48 8D 15 ?? ?? ?? ?? BE FE FF FF FF 48 89 EF E8 ?? ?? ?? ?? 80 7B 01 "
    "00 74 09 80 3B 00 0F 84 7C 01 00 00 41 0F BE 44 24 7D 66 0F EF C0 48 89 "
    "EF F2 0F 2A C0 E8 ?? ?? ?? ?? 80 3B 00 BE FE FF FF FF 48 89 EF 48 8D 15 "
    "?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 48 0F 44 D0 E8 ?? ?? ?? ?? 41 0F B7 44 "
    "24 7E 66 0F EF C0 48 89 EF F2 0F 2A C0 E8 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? "
    "?? BE FE FF FF FF 48 89 EF E8 ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ?? 48 8D 15 "
    "?? ?? ?? ?? 31 F6 48 8B B8 58 02 00 00 48 8B 07 48 8B 40 18 48 39 D0 0F "
    "85 F3 02 00 00 48 89 EF E8 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? 48 89 EF BE "
    "FE FF FF FF E8 ?? ?? ?? ?? 48 89 EF 41 0F B6 B4 24 80 00 00 00 E8 ?? ?? "
    "?? ?? 48 8D 15 ?? ?? ?? ?? 48 89 EF BE FE FF FF FF E8 ?? ?? ?? ?? 48 8B "
    "05 ?? ?? ?? ?? 4C 89 E6 48 8B B8 48 02 00 00 E8 ?? ?? ?? ?? 48 89 EF 0F "
    "B6 F0 E8 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? BE FE FF FF FF 48 89 EF E8 ?? "
    "?? ?? ?? 66 0F EF C0 48 89 EF 41 0F B7 84 24 08 01 00 00 F2 0F 2A C0 E8 "
    "?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? 48 89 EF BE FE FF FF FF E8 ?? ?? ?? ?? "
    "48 89 EE 4C 89 E7 E8 ?? ?? ?? ?? 5B 48 89 EF 48 8D 15 ?? ?? ?? ?? 5D BE "
    "FE FF FF FF 41 5C 41 5D 41 5E E9 ?? ?? ?? ?? 90 48 89 EE 4C 89 EF E8 ?? "
    "?? ?? ?? 48 8D 15 ?? ?? ?? ?? BE FE FF FF FF 48 89 EF E8 ?? ?? ?? ?? E9 "
    "1A FC FF FF 0F 1F 40 00 48 8B 3D ?? ?? ?? ?? E8 ?? ?? ?? ?? 80 B8 85 02 "
    "00 00 00 0F 84 6B FE FF FF 4C 8B 35 ?? ?? ?? ?? 4C 89 F7 E8 ?? ?? ?? ?? "
    "4C 89 F7 48 89 C6 E8 ?? ?? ?? ?? 48 85 C0 0F 84 D4 01 00 00 0F BE 80 3D "
    "02 00 00 66 0F EF C0 F2 0F 2A C0 48 89 EF E8 ?? ?? ?? ?? 48 8D 15 ?? ?? "
    "?? ?? BE FE FF FF FF 48 89 EF E8 ?? ?? ?? ?? E9 50 FE FF FF 0F 1F 40 00 "
    "4D 8D B4 24 C8 00 00 00 4C 89 F7 E8 ?? ?? ?? ?? 48 39 05 ?? ?? ?? ?? 0F "
    "84 6D FC FF FF 4C 89 F7 E8 ?? ?? ?? ?? 48 89 EF 48 89 C6 E8 ?? ?? ?? ?? "
    "48 8D 15 ?? ?? ?? ?? BE FE FF FF FF 48 89 EF E8 ?? ?? ?? ?? E9 41 FC FF "
    "FF 0F 1F 80 00 00 00 00 4D 8D B4 24 B8 00 00 00 4C 89 F7 E8 ?? ?? ?? ?? "
    "48 39 05 ?? ?? ?? ?? 0F 84 0D FC FF FF 4C 89 F7 E8 ?? ?? ?? ?? 48 89 EF "
    "48 89 C6 E8 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? BE FE FF FF FF 48 89 EF E8 "
    "?? ?? ?? ?? E9 E1 FB FF FF 0F 1F 80 00 00 00 00 4D 8D B4 24 A8 00 00 00 "
    "4C 89 F7 E8 ?? ?? ?? ?? 48 39 05 ?? ?? ?? ?? 0F 84 AD FB FF FF 4C 89 F7 "
    "E8 ?? ?? ?? ?? 48 89 EF 48 89 C6 E8 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? BE "
    "FE FF FF FF 48 89 EF E8 ?? ?? ?? ?? E9 81 FB FF FF 0F 1F 80 00 00 00 00 "
    "4D 8D B4 24 98 00 00 00 4C 89 F7 E8 ?? ?? ?? ?? 48 39 05 ?? ?? ?? ?? 0F "
    "84 4D FB FF FF 4C 89 F7 E8 ?? ?? ?? ?? 48 89 EF 48 89 C6 E8 ?? ?? ?? ?? "
    "48 8D 15 ?? ?? ?? ?? BE FE FF FF FF 48 89 EF E8 ?? ?? ?? ?? E9 21 FB FF "
    "FF 0F 1F 80 00 00 00 00 4D 8D B4 24 88 00 00 00 4C 89 F7 E8 ?? ?? ?? ?? "
    "48 39 05 ?? ?? ?? ?? 0F 84 ED FA FF FF 4C 89 F7 E8 ?? ?? ?? ?? 48 89 EF "
    "48 89 C6 E8 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? BE FE FF FF FF 48 89 EF E8 "
    "?? ?? ?? ?? E9 C1 FA FF FF 0F 1F 80 00 00 00 00 4C 89 EE FF D0 0F B6 F0 "
    "E9 00 FD FF FF 0F 1F 00 41 0F BE 44 24 7D 66 0F EF C0 F2 0F 2A C0 E9 28 "
    "FE FF FF"
};
static_assert(client_record.valid && client_record.bytes.size() == 1659);
inline constexpr Reference client_record_references[] = {
    {0x19, 1, 5, find_profile::Symbol::count, 0, find_profile::Kind::Executable},
    {0x2E, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0x33, 3, 7, find_profile::Symbol::count, 2, find_profile::Kind::Readable},
    {0x42, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x50, 3, 7, find_profile::Symbol::count, 4, find_profile::Kind::Writable},
    {0x5C, 1, 5, find_profile::Symbol::count, 5, find_profile::Kind::Executable},
    {0x76, 3, 7, find_profile::Symbol::count, 6, find_profile::Kind::Readable},
    {0x81, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0x86, 3, 7, find_profile::Symbol::count, 7, find_profile::Kind::Readable},
    {0x95, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x9F, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0xA4, 3, 7, find_profile::Symbol::count, 9, find_profile::Kind::Writable},
    {0xB5, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0xBA, 3, 7, find_profile::Symbol::count, 10, find_profile::Kind::Readable},
    {0xC9, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0xD3, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0xD8, 3, 7, find_profile::Symbol::count, 9, find_profile::Kind::Writable},
    {0xE9, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0xF6, 3, 7, find_profile::Symbol::count, 11, find_profile::Kind::Readable},
    {0xFD, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x158, 1, 5, find_profile::Symbol::count, 12, find_profile::Kind::Executable},
    {0x15D, 3, 7, find_profile::Symbol::count, 13, find_profile::Kind::Readable},
    {0x16C, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x177, 1, 5, find_profile::Symbol::count, 14, find_profile::Kind::Executable},
    {0x17C, 3, 7, find_profile::Symbol::count, 15, find_profile::Kind::Readable},
    {0x18B, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x19A, 1, 5, find_profile::Symbol::count, 0, find_profile::Kind::Executable},
    {0x1A7, 1, 5, find_profile::Symbol::count, 16, find_profile::Kind::Executable},
    {0x1BD, 4, 8, find_profile::Symbol::count, 17, find_profile::Kind::Readable},
    {0x1C9, 1, 5, find_profile::Symbol::count, 18, find_profile::Kind::Executable},
    {0x1D6, 1, 5, find_profile::Symbol::count, 19, find_profile::Kind::Executable},
    {0x1E3, 1, 5, find_profile::Symbol::count, 16, find_profile::Kind::Executable},
    {0x1F9, 4, 8, find_profile::Symbol::count, 17, find_profile::Kind::Readable},
    {0x205, 1, 5, find_profile::Symbol::count, 18, find_profile::Kind::Executable},
    {0x212, 1, 5, find_profile::Symbol::count, 19, find_profile::Kind::Executable},
    {0x21F, 1, 5, find_profile::Symbol::count, 16, find_profile::Kind::Executable},
    {0x235, 4, 8, find_profile::Symbol::count, 17, find_profile::Kind::Readable},
    {0x241, 1, 5, find_profile::Symbol::count, 18, find_profile::Kind::Executable},
    {0x24E, 1, 5, find_profile::Symbol::count, 19, find_profile::Kind::Executable},
    {0x25B, 1, 5, find_profile::Symbol::count, 16, find_profile::Kind::Executable},
    {0x271, 4, 8, find_profile::Symbol::count, 17, find_profile::Kind::Readable},
    {0x27D, 1, 5, find_profile::Symbol::count, 18, find_profile::Kind::Executable},
    {0x28A, 1, 5, find_profile::Symbol::count, 19, find_profile::Kind::Executable},
    {0x28F, 3, 7, find_profile::Symbol::count, 20, find_profile::Kind::Readable},
    {0x29E, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x2B4, 1, 5, find_profile::Symbol::count, 18, find_profile::Kind::Executable},
    {0x2B9, 3, 7, find_profile::Symbol::count, 21, find_profile::Kind::Readable},
    {0x2C8, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x2ED, 1, 5, find_profile::Symbol::count, 18, find_profile::Kind::Executable},
    {0x2FD, 3, 7, find_profile::Symbol::count, 22, find_profile::Kind::Readable},
    {0x304, 3, 7, find_profile::Symbol::count, 23, find_profile::Kind::Readable},
    {0x30F, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x325, 1, 5, find_profile::Symbol::count, 18, find_profile::Kind::Executable},
    {0x32A, 3, 7, find_profile::Symbol::count, 24, find_profile::Kind::Readable},
    {0x339, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x33E, 3, 7, find_profile::Symbol::count, 4, find_profile::Kind::Writable},
    {0x345, 3, 7, find_profile::Symbol::count, 25, find_profile::Kind::Executable},
    {0x368, 1, 5, find_profile::Symbol::count, 26, find_profile::Kind::Executable},
    {0x36D, 3, 7, find_profile::Symbol::count, 27, find_profile::Kind::Readable},
    {0x37C, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x38D, 1, 5, find_profile::Symbol::count, 26, find_profile::Kind::Executable},
    {0x392, 3, 7, find_profile::Symbol::count, 28, find_profile::Kind::Readable},
    {0x3A1, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x3A6, 3, 7, find_profile::Symbol::count, 4, find_profile::Kind::Writable},
    {0x3B7, 1, 5, find_profile::Symbol::count, 29, find_profile::Kind::Executable},
    {0x3C2, 1, 5, find_profile::Symbol::count, 26, find_profile::Kind::Executable},
    {0x3C7, 3, 7, find_profile::Symbol::count, 30, find_profile::Kind::Readable},
    {0x3D6, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x3EF, 1, 5, find_profile::Symbol::count, 18, find_profile::Kind::Executable},
    {0x3F4, 3, 7, find_profile::Symbol::count, 31, find_profile::Kind::Readable},
    {0x403, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x40E, 1, 5, find_profile::Symbol::count, 32, find_profile::Kind::Executable},
    {0x417, 3, 7, find_profile::Symbol::count, 33, find_profile::Kind::Readable},
    {0x42A, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x436, 1, 5, find_profile::Symbol::count, 34, find_profile::Kind::Executable},
    {0x43B, 3, 7, find_profile::Symbol::count, 35, find_profile::Kind::Readable},
    {0x44A, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x458, 3, 7, find_profile::Symbol::count, 4, find_profile::Kind::Writable},
    {0x45F, 1, 5, find_profile::Symbol::count, 5, find_profile::Kind::Executable},
    {0x471, 3, 7, find_profile::Symbol::count, 4, find_profile::Kind::Writable},
    {0x47B, 1, 5, find_profile::Symbol::count, 36, find_profile::Kind::Executable},
    {0x486, 1, 5, find_profile::Symbol::count, 37, find_profile::Kind::Executable},
    {0x4A6, 1, 5, find_profile::Symbol::count, 18, find_profile::Kind::Executable},
    {0x4AB, 3, 7, find_profile::Symbol::count, 22, find_profile::Kind::Readable},
    {0x4BA, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x4D3, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x4D8, 3, 7, find_profile::Symbol::count, 9, find_profile::Kind::Writable},
    {0x4E8, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x4F3, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0x4F8, 3, 7, find_profile::Symbol::count, 38, find_profile::Kind::Readable},
    {0x507, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x523, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x528, 3, 7, find_profile::Symbol::count, 9, find_profile::Kind::Writable},
    {0x538, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x543, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0x548, 3, 7, find_profile::Symbol::count, 39, find_profile::Kind::Readable},
    {0x557, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x573, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x578, 3, 7, find_profile::Symbol::count, 9, find_profile::Kind::Writable},
    {0x588, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x593, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0x598, 3, 7, find_profile::Symbol::count, 40, find_profile::Kind::Readable},
    {0x5A7, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x5C3, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x5C8, 3, 7, find_profile::Symbol::count, 9, find_profile::Kind::Writable},
    {0x5D8, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x5E3, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0x5E8, 3, 7, find_profile::Symbol::count, 41, find_profile::Kind::Readable},
    {0x5F7, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x613, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x618, 3, 7, find_profile::Symbol::count, 9, find_profile::Kind::Writable},
    {0x628, 1, 5, find_profile::Symbol::count, 8, find_profile::Kind::Executable},
    {0x633, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0x638, 3, 7, find_profile::Symbol::count, 42, find_profile::Kind::Readable},
    {0x647, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
};
inline constexpr dst::signatures::HexPattern path_wrapper{
    "F3 0F 1E FA 41 57 41 56 41 55 41 54 45 31 E4 55 48 89 F5 BE 01 00 00 00 "
    "53 48 89 FB 48 89 EF 48 83 EC 48 64 48 8B 04 25 28 00 00 00 48 89 44 24 "
    "38 31 C0 E8 ?? ?? ?? ?? 48 8B 7B 08 48 8D 54 24 20 48 C7 44 24 20 00 00 "
    "00 00 48 C7 44 24 28 00 00 00 00 48 89 C6 48 C7 44 24 30 00 00 00 00 E8 "
    "?? ?? ?? ?? 84 C0 75 38 48 8B 7C 24 20 48 85 FF 74 05 E8 ?? ?? ?? ?? 48 "
    "8B 44 24 38 64 48 33 04 25 28 00 00 00 0F 85 6B 01 00 00 48 83 C4 48 44 "
    "89 E0 5B 5D 41 5C 41 5D 41 5E 41 5F C3 0F 1F 00 BA 01 00 00 00 31 F6 48 "
    "89 EF 49 BC AB AA AA AA AA AA AA AA E8 ?? ?? ?? ?? 48 8B 74 24 28 31 D2 "
    "48 89 EF 48 2B 74 24 20 48 C1 FE 02 49 0F AF F4 E8 ?? ?? ?? ?? 48 8B 44 "
    "24 28 48 39 44 24 20 0F 84 F2 00 00 00 4C 89 64 24 08 45 31 FF 45 31 F6 "
    "4C 8D 6C 24 14 0F 1F 00 45 8D 67 01 66 0F EF C0 48 89 EF F2 49 0F 2A C4 "
    "4D 89 E7 E8 ?? ?? ?? ?? BA 03 00 00 00 31 F6 48 89 EF E8 ?? ?? ?? ?? 48 "
    "8B 44 24 20 4B 8D 14 76 4D 89 E6 48 8B 7B 08 48 8D 34 90 4C 89 EA E8 ?? "
    "?? ?? ?? 48 89 EF 66 0F EF C0 F3 0F 5A 44 24 14 E8 ?? ?? ?? ?? BE FE FF "
    "FF FF 48 8D 15 ?? ?? ?? ?? 48 89 EF E8 ?? ?? ?? ?? 48 89 EF 66 0F EF C0 "
    "F3 0F 5A 44 24 18 E8 ?? ?? ?? ?? BE FE FF FF FF 48 8D 15 ?? ?? ?? ?? 48 "
    "89 EF E8 ?? ?? ?? ?? 48 89 EF 66 0F EF C0 F3 0F 5A 44 24 1C E8 ?? ?? ?? "
    "?? BE FE FF FF FF 48 8D 15 ?? ?? ?? ?? 48 89 EF E8 ?? ?? ?? ?? BE FD FF "
    "FF FF 48 89 EF E8 ?? ?? ?? ?? 48 8B 44 24 28 48 2B 44 24 20 48 C1 F8 02 "
    "48 0F AF 44 24 08 49 39 C4 0F 82 21 FF FF FF 48 8D 15 ?? ?? ?? ?? BE FE "
    "FF FF FF 48 89 EF 41 BC 01 00 00 00 E8 ?? ?? ?? ?? E9 72 FE FF FF E8 ?? "
    "?? ?? ??"
};
static_assert(path_wrapper.valid && path_wrapper.bytes.size() == 507);
inline constexpr Reference path_wrapper_references[] = {
    {0x33, 1, 5, find_profile::Symbol::count, 0, find_profile::Kind::Executable},
    {0x5F, 1, 5, find_profile::Symbol::count, 1, find_profile::Kind::Executable},
    {0x72, 1, 5, find_profile::Symbol::game_delete, 2, find_profile::Kind::Executable},
    {0xB4, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0xD0, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x10B, 1, 5, find_profile::Symbol::count, 4, find_profile::Kind::Executable},
    {0x11A, 1, 5, find_profile::Symbol::count, 3, find_profile::Kind::Executable},
    {0x136, 1, 5, find_profile::Symbol::count, 5, find_profile::Kind::Executable},
    {0x148, 1, 5, find_profile::Symbol::count, 4, find_profile::Kind::Executable},
    {0x152, 3, 7, find_profile::Symbol::count, 6, find_profile::Kind::Readable},
    {0x15C, 1, 5, find_profile::Symbol::count, 7, find_profile::Kind::Executable},
    {0x16E, 1, 5, find_profile::Symbol::count, 4, find_profile::Kind::Executable},
    {0x178, 3, 7, find_profile::Symbol::count, 8, find_profile::Kind::Readable},
    {0x182, 1, 5, find_profile::Symbol::count, 7, find_profile::Kind::Executable},
    {0x194, 1, 5, find_profile::Symbol::count, 4, find_profile::Kind::Executable},
    {0x19E, 3, 7, find_profile::Symbol::count, 9, find_profile::Kind::Readable},
    {0x1A8, 1, 5, find_profile::Symbol::count, 7, find_profile::Kind::Executable},
    {0x1B5, 1, 5, find_profile::Symbol::count, 10, find_profile::Kind::Executable},
    {0x1D7, 3, 7, find_profile::Symbol::count, 11, find_profile::Kind::Readable},
    {0x1EC, 1, 5, find_profile::Symbol::count, 7, find_profile::Kind::Executable},
    {0x1F6, 1, 5, find_profile::Symbol::ref_3fba0, 12, find_profile::Kind::Executable},
};
inline constexpr dst::signatures::HexPattern path_fetch{
    "F3 0F 1E FA 48 8B 87 08 01 00 00 48 85 C0 74 60 4C 8D 87 00 01 00 00 4C "
    "89 C1 EB 10 0F 1F 40 00 48 89 C1 48 8B 40 10 48 85 C0 74 0E 39 70 20 73 "
    "EF 48 8B 40 18 48 85 C0 75 F2 31 C0 49 39 C8 74 0C 39 71 20 77 07 8B 71 "
    "28 85 F6 75 03 C3 66 90 48 83 EC 08 48 8D B1 E8 00 00 00 48 89 D7 E8 ?? "
    "?? ?? ?? B8 01 00 00 00 48 83 C4 08 C3 0F 1F 00 31 C0 C3"
};
static_assert(path_fetch.valid && path_fetch.bytes.size() == 115);
inline constexpr Reference path_fetch_references[] = {
    {0x5E, 1, 5, find_profile::Symbol::count, 0, find_profile::Kind::Executable},
};
inline constexpr dst::signatures::HexPattern path_copy{
    "F3 0F 1E FA 41 56 41 55 41 54 49 89 FC 55 53 48 39 FE 74 7C 48 8B 5E 08 "
    "48 8B 2E 49 89 F5 49 B8 AB AA AA AA AA AA AA AA 48 8B 3F 49 8B 44 24 10 "
    "49 89 DE 49 29 EE 48 29 F8 4C 89 F1 48 C1 F8 02 48 C1 F9 02 49 0F AF C0 "
    "49 0F AF C8 48 39 C1 77 4F 49 8B 44 24 08 48 89 C2 48 29 FA 48 89 D6 48 "
    "C1 FE 02 4C 0F AF C6 4C 39 C1 0F 87 A8 00 00 00 4A 8D 04 37 48 39 DD 74 "
    "12 4C 89 F2 48 89 EE E8 ?? ?? ?? ?? 49 8B 04 24 4C 01 F0 49 89 44 24 08 "
    "5B 4C 89 E0 5D 41 5C 41 5D 41 5E C3 0F 1F 40 00 45 31 ED 48 85 C9 74 22 "
    "48 B8 AA AA AA AA AA AA AA 0A 48 39 C1 0F 87 C6 00 00 00 4C 89 F7 E8 ?? "
    "?? ?? ?? 49 8B 3C 24 49 89 C5 48 89 EE 4C 89 EA 48 39 DD 74 1D 0F 1F 00 "
    "48 8B 0E 48 83 C6 0C 48 83 C2 0C 48 89 4A F4 8B 4E FC 89 4A FC 48 39 F3 "
    "75 E6 48 85 FF 74 05 E8 ?? ?? ?? ?? 4B 8D 44 35 00 4D 89 2C 24 49 89 44 "
    "24 10 49 89 44 24 08 E9 7C FF FF FF 0F 1F 40 00 48 85 D2 74 1F 48 89 EE "
    "E8 ?? ?? ?? ?? 49 8B 44 24 08 49 8B 3C 24 49 8B 5D 08 49 8B 6D 00 48 89 "
    "C2 48 29 FA 48 01 EA 48 39 DA 74 34 0F 1F 40 00 48 8B 0A 48 83 C2 0C 48 "
    "83 C0 0C 48 89 48 F4 8B 4A FC 89 48 FC 48 39 DA 75 E6 49 8B 04 24 4C 01 "
    "F0 49 89 44 24 08 E9 1D FF FF FF 0F 1F 44 00 00 4A 8D 04 37 E9 0A FF FF "
    "FF E8 ?? ?? ?? ??"
};
static_assert(path_copy.valid && path_copy.bytes.size() == 390);
inline constexpr Reference path_copy_references[] = {
    {0x7F, 1, 5, find_profile::Symbol::ref_3f940, 0, find_profile::Kind::Executable},
    {0xBE, 1, 5, find_profile::Symbol::game_new, 1, find_profile::Kind::Executable},
    {0xF7, 1, 5, find_profile::Symbol::game_delete, 2, find_profile::Kind::Executable},
    {0x120, 1, 5, find_profile::Symbol::ref_3f940, 0, find_profile::Kind::Executable},
    {0x181, 1, 5, find_profile::Symbol::ref_3f820, 3, find_profile::Kind::Executable},
};
inline constexpr dst::signatures::HexPattern tags_all{
    "F3 0F 1E FA 55 53 48 83 EC 28 64 48 8B 04 25 28 00 00 00 48 89 44 24 18 "
    "31 C0 8B 46 40 85 C0 74 5F 4C 8B 56 30 83 E8 01 49 89 FB 48 89 E3 49 8D "
    "6C 82 04 EB 0C 0F 1F 00 49 83 C2 04 49 39 EA 74 3F 41 8B 02 48 89 DE 4C "
    "89 DF 48 C7 44 24 08 00 00 00 00 89 04 24 E8 ?? ?? ?? ?? 84 C0 75 D9 48 "
    "8B 54 24 18 64 48 33 14 25 28 00 00 00 75 18 48 83 C4 28 5B 5D C3 66 2E "
    "0F 1F 84 00 00 00 00 00 B8 01 00 00 00 EB D8 E8 ?? ?? ?? ??"
};
static_assert(tags_all.valid && tags_all.bytes.size() == 140);
inline constexpr Reference tags_all_references[] = {
    {0x56, 1, 5, find_profile::Symbol::count, 0, find_profile::Kind::Executable},
    {0x87, 1, 5, find_profile::Symbol::ref_3fba0, 1, find_profile::Kind::Executable},
};
inline constexpr dst::signatures::HexPattern tags_any{
    "F3 0F 1E FA 55 53 48 83 EC 28 64 48 8B 04 25 28 00 00 00 48 89 44 24 18 "
    "31 C0 8B 46 40 85 C0 74 5F 4C 8B 56 30 83 E8 01 49 89 FB 48 89 E3 49 8D "
    "6C 82 04 EB 0C 0F 1F 00 49 83 C2 04 49 39 EA 74 3F 41 8B 02 48 89 DE 4C "
    "89 DF 48 C7 44 24 08 00 00 00 00 89 04 24 E8 ?? ?? ?? ?? 84 C0 74 D9 48 "
    "8B 54 24 18 64 48 33 14 25 28 00 00 00 75 15 48 83 C4 28 5B 5D C3 66 2E "
    "0F 1F 84 00 00 00 00 00 31 C0 EB DB E8 ?? ?? ?? ??"
};
static_assert(tags_any.valid && tags_any.bytes.size() == 137);
inline constexpr Reference tags_any_references[] = {
    {0x56, 1, 5, find_profile::Symbol::count, 0, find_profile::Kind::Executable},
    {0x84, 1, 5, find_profile::Symbol::ref_3fba0, 1, find_profile::Kind::Executable},
};
inline constexpr dst::signatures::HexPattern tag_contains{
    "F3 0F 1E FA 8B 47 40 45 31 C0 85 C0 75 0A 44 89 C0 C3 66 0F 1F 44 00 00 "
    "48 8B 4F 30 48 C1 E0 02 44 8B 0E 48 8D 3C 01 48 C1 F8 02 0F 1F 44 00 00 "
    "48 85 C0 7E 1F 48 89 C2 48 D1 FA 48 8D 34 91 44 3B 0E 76 2C 48 29 D0 48 "
    "8D 4E 04 48 83 E8 01 48 85 C0 7F E1 45 31 C0 48 39 CF 74 B2 44 3B 09 41 "
    "0F 93 C0 44 89 C0 C3 66 0F 1F 84 00 00 00 00 00 48 89 D0 EB BB"
};
static_assert(tag_contains.valid && tag_contains.bytes.size() == 117);
inline constexpr Reference tag_contains_references[] = {
    {0, 0, 0, find_profile::Symbol::count, 0, find_profile::Kind::Executable},
};
inline constexpr std::size_t count_call = 0x17C;
inline constexpr std::size_t count_reserve_call = 0x131;
inline constexpr std::size_t count_push_call = 0x192;
// Private count copy of the matched ordinary core: replace append and bypass
// its vector-reading sort tail. Relative offsets, not runtime fixed RVAs.
inline constexpr std::size_t count_increment = 0x875;
inline constexpr std::size_t count_sort_entry = 0x7E3;
inline constexpr std::size_t count_return = 0x82F;
inline constexpr std::size_t client_list_create = 0x43F;
inline constexpr std::size_t client_record_create = 0x19;
inline constexpr std::size_t client_record_call = 0x487;
inline constexpr std::size_t path_fetch_call = 0x5F;
inline constexpr std::size_t path_copy_call = 0x5E;
inline constexpr std::size_t path_release_call = 0x72;
inline constexpr std::size_t ordinary_any[] = {0x67B, 0x6C1};
inline constexpr std::size_t ordinary_all[] = {0x69C};
inline constexpr std::size_t registered_any[] = {0x60C, 0x64C};
inline constexpr std::size_t registered_all[] = {0x62C};
} // namespace fl_server_patch::find_api_profile
