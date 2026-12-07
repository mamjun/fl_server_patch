#pragma once
#include "rpc_signatures.hpp"

namespace fl_server_patch::queryserver_profile {
// QueryServer Lua wrapper through default POST method parsing. Exact argument,
// stack and branch shape; the validator CALL supplies the shared target.
inline constexpr dst::signatures::HexPattern entry{
    "F3 0F 1E FA 41 57 31 D2 41 56 41 55 41 54 55 48 89 F5 BE 01 00 00 00 53 "
    "48 89 FB 48 89 EF 48 81 EC C8 00 00 00 64 48 8B 04 25 28 00 00 00 48 89 "
    "84 24 B8 00 00 00 31 C0 4C 8D 6C 24 40 E8 ?? ?? ?? ?? 4C 89 6C 24 30 48 "
    "C7 C2 FF FF FF FF 49 89 C6 48 85 C0 74 0C 48 89 C7 E8 ?? ?? ?? ?? 49 8D "
    "14 06 4C 8D 64 24 30 4C 89 F6 4C 89 E7 E8 ?? ?? ?? ?? 4C 89 E6 48 89 DF "
    "E8 ?? ?? ?? ?? 84 C0 0F 84 B3 01 00 00 48 8D 15 ?? ?? ?? ?? 31 C9 BE 03 "
    "00 00 00 48 89 EF E8 ?? ?? ?? ??"
};
static_assert(entry.valid && entry.bytes.size() == 155);
inline constexpr std::size_t validator_call = 0x78;
inline constexpr std::size_t validator_patch_offset = 4;
}
