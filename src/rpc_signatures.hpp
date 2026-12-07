#pragma once

#include <array>
#include <cstddef>

namespace dst::signatures {

constexpr int hex_digit(char value)
{
    return value >= '0' && value <= '9' ? value - '0'
        : value >= 'A' && value <= 'F' ? value - 'A' + 10 : -1;
}

template <std::size_t N>
struct HexPattern {
    static_assert(N % 3 == 0, "Use two-character tokens separated by one space.");
    std::array<int, N / 3> bytes{};
    bool valid = true;

    constexpr explicit HexPattern(const char (&text)[N])
    {
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            const auto offset = i * 3;
            if (text[offset] == '?' && text[offset + 1] == '?') {
                bytes[i] = -1;
            } else {
                const int high = hex_digit(text[offset]);
                const int low = hex_digit(text[offset + 1]);
                if (high < 0 || low < 0) {
                    valid = false;
                }
                bytes[i] = high * 16 + low;
            }
            if (text[offset + 2] != (i + 1 == bytes.size() ? '\0' : ' ')) {
                valid = false;
            }
        }
    }
};

inline constexpr unsigned char kEndbr64[] = {0xf3, 0x0f, 0x1e, 0xfa};
inline constexpr std::size_t kPatchOffset = sizeof(kEndbr64);

// Complete instructions: push r15/r14/r13/r12; mov r12,rdx; push rbp;
// mov rbp,rdi; push rbx. No branch, call or RIP-relative operand to relocate.
inline constexpr unsigned char kRelocatablePrologue[] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x49, 0x89, 0xd4, 0x55, 0x48, 0x89, 0xfd, 0x53,
};

// rpc4-v1: obtained from 762172, but matched by code shape rather than build ID/RVA.
// Wildcards cover external CALL/RIP displacements and the IsServer field offset.
// Stack layout, instructions, internal branches, broadcast and invokeLocal stay exact.
// Do not loosen these without also updating the structural checks in rpc_locator.cpp.
inline constexpr HexPattern kBroadcast{
    "F3 0F 1E FA 41 57 41 56 41 55 41 54 49 89 D4 55 48 89 FD 53 48 63 DE 48 83 EC 38 4C 8B 3F "
    "64 48 8B 04 25 28 00 00 00 48 89 44 24 28 31 C0 49 89 E5 4C 8D 74 24 10 4C 89 EF "
    "E8 ?? ?? ?? ?? 4C 89 F7 E8 ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ?? 48 8D 35 ?? ?? ?? ?? "
    "4C 89 F7 48 89 04 24 0F B7 05 ?? ?? ?? ?? 66 89 44 24 08 E8 ?? ?? ?? ?? "
    "48 8B 45 10 48 83 EC 08 45 31 C9 41 B8 03 00 00 00 B9 01 00 00 00 4C 89 E2 4C 89 FF "
    "48 8B 34 D8 6A 01 6A 01 41 55 E8 ?? ?? ?? ?? 48 83 C4 20 48 8B 44 24 28 "
    "64 48 33 04 25 28 00 00 00 75 0F 48 83 C4 38 5B 5D 41 5C 41 5D 41 5E 41 5F C3 E8 ?? ?? ?? ??"
};

inline constexpr HexPattern kLocal{
    "F3 0F 1E FA 41 57 41 56 41 55 49 89 D5 41 54 55 48 89 FD 53 48 63 DE 48 83 EC 48 "
    "48 8B 3D ?? ?? ?? ?? 64 48 8B 04 25 28 00 00 00 48 89 44 24 38 31 C0 "
    "80 BF ?? ?? ?? ?? 00 0F 85 C1 00 00 00 E8 ?? ?? ?? ?? 48 8D 35 ?? ?? ?? ?? "
    "48 89 C7 49 89 C4 E8 ?? ?? ?? ?? 84 C0 75 26 48 8B 44 24 38 64 48 33 04 25 28 00 00 00 "
    "0F 85 0B 01 00 00 48 83 C4 48 5B 5D 41 5C 41 5D 41 5E 41 5F C3 0F 1F 00 "
    "4C 8B 55 00 4C 8D 74 24 10 4C 8D 7C 24 20 4C 89 F7 4C 89 54 24 08 "
    "E8 ?? ?? ?? ?? 4C 89 FF E8 ?? ?? ?? ?? 49 8B 04 24 48 8D 35 ?? ?? ?? ?? "
    "4C 89 FF 48 89 44 24 10 41 0F B7 44 24 08 66 89 44 24 18 E8 ?? ?? ?? ?? "
    "48 8B 45 10 48 83 EC 08 45 31 C9 41 B8 03 00 00 00 B9 01 00 00 00 4C 89 EA "
    "48 8B 34 D8 6A 00 6A 00 41 56 4C 8B 54 24 28 4C 89 D7 E8 ?? ?? ?? ?? 48 83 C4 20 "
    "E9 5B FF FF FF 90 4C 8D 64 24 10 4C 8D 74 24 20 4C 8B 7D 00 4C 89 E7 "
    "E8 ?? ?? ?? ?? 4C 89 F7 E8 ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ?? 48 8D 35 ?? ?? ?? ?? "
    "4C 89 F7 48 89 44 24 10 0F B7 05 ?? ?? ?? ?? 66 89 44 24 18 E8 ?? ?? ?? ?? "
    "48 8B 45 10 48 83 EC 08 45 31 C9 41 B8 03 00 00 00 B9 01 00 00 00 4C 89 EA 4C 89 FF "
    "48 8B 34 D8 6A 01 6A 00 41 54 E8 ?? ?? ?? ?? 48 83 C4 20 E9 E1 FE FF FF E8 ?? ?? ?? ??"
};

static_assert(kBroadcast.valid && kBroadcast.bytes.size() == 191);
static_assert(kLocal.valid && kLocal.bytes.size() == 382);

} // namespace dst::signatures
