#pragma once
#include "rpc_signatures.hpp"

namespace fl_server_patch::migration_profile {
// Remote player handshake: format peer IP without port, classify LAN, save AL
// for migration and test AL for admission. Only the saved byte will use AH.
inline constexpr dst::signatures::HexPattern handshake{
    "BA 7C 00 00 00 31 F6 49 8D 5E 18 4C 89 F7 E8 ?? ?? ?? ?? 48 89 C7 "
    "E8 ?? ?? ?? ?? 48 89 5C 24 18 88 44 24 38 84 C0 0F 85 ?? ?? ?? ??"
};
static_assert(handshake.valid);
inline constexpr std::size_t lan_call_offset = 0x16;
// ModR/M byte of mov [rsp+0x38], al, relative to the LAN call.
inline constexpr std::size_t saved_flag_modrm = 0x0B;

// Linux 762172 migration sender. External calls/RIP references are resolved,
// never matched as fixed RVAs. Internal branches and object/stack layouts stay guarded.
inline constexpr dst::signatures::HexPattern sender{
    "F3 0F 1E FA 41 57 41 56 41 55 4D 89 C5 41 54 49 89 FC 55 53 48 81 EC 98 "
    "01 00 00 4C 8B 35 ?? ?? ?? ?? 89 54 24 1C 4C 8D 7C 24 70 48 C7 C2 FF FF "
    "FF FF 48 89 4C 24 10 64 48 8B 04 25 28 00 00 00 48 89 84 24 88 01 00 00 "
    "31 C0 4C 89 7C 24 60 48 85 F6 74 16 48 89 F7 48 89 74 24 08 E8 ?? ?? ?? "
    "?? 48 8B 74 24 08 48 8D 14 06 48 8D 6C 24 60 48 89 EF E8 ?? ?? ?? ?? 4C "
    "89 F7 48 89 EE E8 ?? ?? ?? ?? 48 8B 7C 24 60 48 89 C3 4C 39 FF 74 05 E8 "
    "?? ?? ?? ?? 48 85 DB 0F 84 C3 02 00 00 49 8B 84 24 C8 01 00 00 8B 54 24 "
    "1C 48 8D 70 50 48 8B 40 58 48 85 C0 0F 84 A6 01 00 00 48 89 F1 EB 0D 90 "
    "48 89 C1 48 8B 40 10 48 85 C0 74 0E 3B 50 20 76 EF 48 8B 40 18 48 85 C0 "
    "75 F2 48 39 CE 0F 84 7D 01 00 00 3B 51 20 0F 82 74 01 00 00 4C 8B 71 28 "
    "4D 85 F6 0F 84 67 01 00 00 48 89 EF E8 ?? ?? ?? ?? 80 BB 2C 03 00 00 00 "
    "74 0B 41 80 7E 6A 00 0F 85 CB 01 00 00 4C 8D 7C 24 2C B9 01 00 00 00 BA "
    "08 00 00 00 48 89 EF 4C 89 FE C6 44 24 2C 97 E8 ?? ?? ?? ?? 49 8B BC 24 "
    "98 00 00 00 48 89 EE E8 ?? ?? ?? ?? 49 8B BC 24 B8 00 00 00 48 89 EE E8 "
    "?? ?? ?? ?? 0F B6 05 ?? ?? ?? ?? 84 C0 0F 84 45 01 00 00 80 3D ?? ?? ?? "
    "?? 00 0F 85 18 01 00 00 4C 8D A4 24 84 01 00 00 48 8D 7C 24 1C BA 04 00 "
    "00 00 4C 89 E6 E8 ?? ?? ?? ?? B9 01 00 00 00 4C 89 E6 48 89 EF BA 20 00 "
    "00 00 E8 ?? ?? ?? ?? 4C 89 EF 4C 8D 64 24 30 4C 8D 6C 24 40 48 89 EE E8 "
    "?? ?? ?? ?? 48 8B 3D ?? ?? ?? ?? 48 89 EA 48 89 DE E8 ?? ?? ?? ?? C7 44 "
    "24 2C A4 00 00 00 4C 89 E7 48 8B 83 A0 01 00 00 4C 8B 35 ?? ?? ?? ?? 0F "
    "B7 9B A8 01 00 00 48 89 44 24 08 E8 ?? ?? ?? ?? 4C 89 EF E8 ?? ?? ?? ?? "
    "48 8B 44 24 08 4C 89 EF 48 8D 35 ?? ?? ?? ?? 66 89 5C 24 38 48 89 44 24 "
    "30 E8 ?? ?? ?? ?? 31 C9 4C 89 FA 4C 89 E6 4C 89 F7 E8 ?? ?? ?? ?? 48 89 "
    "EF E8 ?? ?? ?? ?? B8 01 00 00 00 48 8B 9C 24 88 01 00 00 64 48 33 1C 25 "
    "28 00 00 00 0F 85 77 01 00 00 48 81 C4 98 01 00 00 5B 5D 41 5C 41 5D 41 "
    "5E 41 5F C3 0F 1F 40 00 48 8B 05 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? 48 8D "
    "78 08 31 C0 BA 01 00 00 00 31 F6 E8 ?? ?? ?? ?? 31 C0 EB AF 0F 1F 40 00 "
    "48 8D 74 24 1C B9 01 00 00 00 BA 20 00 00 00 48 89 EF E8 ?? ?? ?? ?? E9 "
    "FB FE FF FF 0F 1F 40 00 48 8D 3D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 0F 84 "
    "A7 FE FF FF E8 ?? ?? ?? ?? 48 8D 3D ?? ?? ?? ?? 88 05 ?? ?? ?? ?? E8 ?? "
    "?? ?? ?? E9 8B FE FF FF 0F 1F 84 00 00 00 00 00 4C 8D 7C 24 2C B9 01 00 "
    "00 00 BA 08 00 00 00 48 89 EF 4C 89 FE C6 44 24 2C 98 4D 8D 66 68 E8 ?? "
    "?? ?? ?? 48 8B 7C 24 10 48 89 EE E8 ?? ?? ?? ?? 0F B6 05 ?? ?? ?? ?? 84 "
    "C0 74 76 80 3D ?? ?? ?? ?? 00 75 53 4C 8D B4 24 84 01 00 00 4C 89 E7 BA "
    "02 00 00 00 4C 89 F6 E8 ?? ?? ?? ?? B9 01 00 00 00 4C 89 F6 48 89 EF BA "
    "10 00 00 00 E8 ?? ?? ?? ?? E9 49 FE FF FF 66 2E 0F 1F 84 00 00 00 00 00 "
    "48 8B 05 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? 48 8D 78 08 E9 FB FE FF FF B9 "
    "01 00 00 00 BA 10 00 00 00 4C 89 E6 48 89 EF E8 ?? ?? ?? ?? E9 0E FE FF "
    "FF 48 8D 3D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 0F 84 76 FF FF FF E8 ?? ?? "
    "?? ?? 48 8D 3D ?? ?? ?? ?? 88 05 ?? ?? ?? ?? E8 ?? ?? ?? ?? E9 5A FF FF "
    "FF E8 ?? ?? ?? ??"
};
static_assert(sender.valid);
static_assert(sender.bytes.size() == 0x3C6);
inline constexpr std::size_t branch_offset = 0x101;
inline constexpr std::size_t branch_size = 20;
inline constexpr std::size_t direct_offset = 0x2E0;
inline constexpr std::size_t host_call_offset = 0x30B;
inline constexpr std::size_t world_stack_offset = 0x1C;
}
