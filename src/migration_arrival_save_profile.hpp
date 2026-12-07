#pragma once

#include "rpc_signatures.hpp"

namespace fl_server_patch::migration_arrival_profile {
// Linux 765779 persistent-player branch of the migration receiver. Guard the
// snapshot suffix, success callback, all eight save arguments, and buffer/root
// lifetimes after the call. External references are resolved, never fixed RVAs.
inline constexpr dst::signatures::HexPattern receiver{
    "48 8B 05 ?? ?? ?? ?? 48 8B B8 60 05 00 00 E8 ?? ?? ?? ?? 4C 89 FE 89 C2 "
    "48 8B 05 ?? ?? ?? ?? 48 8B B8 60 05 00 00 E8 ?? ?? ?? ?? 48 8B 05 ?? ?? "
    "?? ?? 31 F6 4C 8B 8C 24 A0 00 00 00 45 8B 44 24 40 48 8D 0D ?? ?? ?? ?? "
    "BA 01 00 00 00 48 8D 78 08 31 C0 E8 ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ?? 44 "
    "8B 44 24 54 4C 89 F7 48 8B 94 24 A0 00 00 00 C6 44 24 4F 00 48 8B 80 D8 "
    "02 00 00 44 89 44 24 3C 48 89 54 24 30 4C 8B B8 80 01 00 00 48 8D 05 ?? "
    "?? ?? ?? 48 C7 44 24 70 00 00 00 00 48 89 44 24 68 48 8B 04 24 48 89 44 "
    "24 60 E8 ?? ?? ?? ?? 48 8D 44 24 4F 4C 89 FF 4C 89 F6 50 6A FF 44 8B 44 "
    "24 4C 48 8B 4C 24 30 48 8B 54 24 40 4C 8D 4C 24 70 E8 ?? ?? ?? ?? 48 8B "
    "BC 24 F0 00 00 00 58 5A 48 3B 7C 24 28 74 05 E8 ?? ?? ?? ?? 48 8B 7C 24 "
    "20 E8 ?? ?? ?? ?? 80 7C 24 4F 00 0F 84 5B 02 00 00"
};
static_assert(receiver.valid && receiver.bytes.size() == 0x101);
inline constexpr std::size_t save_call = 0xD1;
inline constexpr std::size_t snapshot_call = 0x0E;
inline constexpr std::size_t format_call = 0x26;
inline constexpr std::size_t callback_lea = 0x8C;
inline constexpr std::size_t log_lea = 0x41;

inline constexpr dst::signatures::HexPattern snapshot{
    "F3 0F 1E FA 8B 07 C3"
};
inline constexpr dst::signatures::HexPattern format_snapshot{
    "F3 0F 1E FA 41 54 41 89 D1 B9 0C 00 00 00 BA 01 00 00 00 55 "
    "4C 8D 05 ?? ?? ?? ?? 48 89 F5 BE 0C 00 00 00 48 83 EC 28 "
    "64 48 8B 04 25 28 00 00 00 48 89 44 24 18 31 C0 "
    "4C 8D 64 24 0C 4C 89 E7 E8 ?? ?? ?? ??"
};
// The callback only writes SIL to its seventh argument. The extra write can
// reuse it with its own success byte, without repeating migration bookkeeping.
inline constexpr dst::signatures::HexPattern success_callback{
    "F3 0F 1E FA 48 8B 44 24 08 40 88 30 C3"
};
inline constexpr dst::signatures::HexPattern save_thunk{
    "F3 0F 1E FA 48 8B 36 E9 ?? ?? ?? ??"
};
inline constexpr dst::signatures::HexPattern save_body{
    "F3 0F 1E FA 41 57 41 56 41 55 4D 89 CD 41 54 49 89 D4 55 53 "
    "48 83 EC 48 48 89 0C 24 48 8B 9C 24 88 00 00 00 "
    "64 48 8B 04 25 28 00 00 00 48 89 44 24 38 31 C0 80 7F 08 00 "
    "0F 84 A2 01 00 00"
};
// Full filename, data, length, callback, slot and success pointer passed to
// the raw writer. Bypassing the outer failure handler is for the extra copy only.
inline constexpr std::size_t byte_write_setup = 0x112;
inline constexpr dst::signatures::HexPattern byte_write_call{
    "48 8B 34 24 48 8B 7C 24 10 49 89 D9 4C 89 E9 "
    "44 8B 84 24 80 00 00 00 44 89 F2 E8 ?? ?? ?? ?? "
    "84 C0 0F 84 07 01 00 00"
};
inline constexpr dst::signatures::HexPattern byte_writer{
    "F3 0F 1E FA 41 57 41 56 45 89 C6 41 55 41 54 49 89 FC 55 53 "
    "48 89 CB 48 81 EC A8 00 00 00 89 54 24 14 48 8D AC 24 80 00 00 00 "
    "48 C7 C2 FF FF FF FF 48 89 74 24 08 4C 89 0C 24"
};
static_assert(snapshot.valid && format_snapshot.valid && success_callback.valid);
static_assert(save_thunk.valid && save_body.valid && byte_write_call.valid && byte_writer.valid);
}
