#pragma once

#include "rpc_signatures.hpp"

namespace fl_server_patch::rpc_sender_details_profile {

// These roots prove the stack layout, rbp=lua_State*, and mod-flag location.
inline constexpr dst::signatures::HexPattern client_root{
    "F3 0F 1E FA 41 57 41 56 41 55 41 54 55 53 48 81 EC B8 00 00 00 "
    "64 48 8B 04 25 28 00 00 00 48 89 84 24 A8 00 00 00 31 C0 "
    "48 8B 05 ?? ?? ?? ?? 80 B8 D1 02 00 00 00 0F 84 20 01 00 00 "
    "48 8B 80 D8 02 00 00 41 89 D5 48 89 FB 48 89 F5"
};

inline constexpr dst::signatures::HexPattern shard_root{
    "F3 0F 1E FA 41 57 41 56 41 55 41 54 55 53 48 81 EC B8 00 00 00 "
    "89 54 24 0C 64 48 8B 04 25 28 00 00 00 48 89 84 24 A8 00 00 00 31 C0 "
    "48 8B 05 ?? ?? ?? ?? 80 B8 D1 02 00 00 00 75 2C "
    "48 8B 84 24 A8 00 00 00 64 48 33 04 25 28 00 00 00 "
    "0F 85 BE 0D 00 00 48 81 C4 B8 00 00 00 5B 5D 41 5C 41 5D 41 5E 41 5F C3 "
    "0F 1F 00 48 8B 05 ?? ?? ?? ?? 4C 8B 6F 08 48 89 FB 48 89 F5"
};

} // namespace fl_server_patch::rpc_sender_details_profile
