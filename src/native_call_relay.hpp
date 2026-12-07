#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace fl_server_patch::native_patch {
using Address = std::uintptr_t;
inline constexpr unsigned char endbr[] = {0xf3,0x0f,0x1e,0xfa};
inline std::size_t absolute_relay(unsigned char* output, Address target)
{
    // The call site pushes the return address. Forward it intact to the callback.
    // The indirect jump reaches the full-width callback address stored inline.
    unsigned char* cursor = output;
    std::memcpy(cursor, endbr, sizeof(endbr)); cursor += sizeof(endbr);
    constexpr unsigned char jump[] = {0xff,0x25,0,0,0,0}; // jmp [rip+0]
    std::memcpy(cursor, jump, sizeof(jump)); cursor += sizeof(jump);
    std::memcpy(cursor, &target, sizeof(target)); cursor += sizeof(target);
    return static_cast<std::size_t>(cursor-output);
}

inline std::size_t preserving_relay(unsigned char* output, Address target,
                                    const unsigned char* arguments=nullptr, std::size_t argument_size=0)
{
    // GCC may exploit known callees' register usage beyond the public ABI.
    // Preserve caller-saved GPRs, flags and ALL XMM registers at both the entry
    // wrapper and patched calls. RAX is the native result. The matched query
    // uses scalar/SSE state and has no AVX or stack-passed arguments.
    unsigned char* cursor = output;
    auto byte = [&](unsigned char value) { *cursor++ = value; };
    auto sequence = [&](const unsigned char* bytes, std::size_t size) {
        std::memcpy(cursor, bytes, size); cursor += size;
    };
    sequence(endbr, sizeof(endbr));
    constexpr unsigned char save[] = {
        0x9c, // pushfq
        0x57,0x56,0x52,0x51, // rdi,rsi,rdx,rcx
        0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53, // r8,r9,r10,r11
        0x48,0x81,0xec,0x00,0x01,0x00,0x00, // sub rsp,256
    };
    sequence(save, sizeof(save));
    auto xmm = [&](unsigned int reg, bool restore) {
        byte(0xf3);
        if (reg >= 8) byte(0x44); // REX.R
        byte(0x0f); byte(restore ? 0x6f : 0x7f); // movdqu load/store
        byte(static_cast<unsigned char>(0x84 | ((reg & 7) << 3)));
        byte(0x24); // SIB: base RSP, no index; disp32 follows
        const std::uint32_t displacement = reg*16;
        std::memcpy(cursor, &displacement, sizeof(displacement)); cursor += sizeof(displacement);
    };
    for (unsigned int reg = 0; reg < 16; ++reg) xmm(reg, false);
    if (argument_size) sequence(arguments,argument_size);
    // rsp is 16-byte aligned here (9 pushes from an ABI entry, then 256).
    // call [rip+2]; jmp +8; target literal. Balanced CALL/RET also for CET SHSTK.
    constexpr unsigned char call[] = {0xff,0x15,0x02,0,0,0,0xeb,0x08};
    sequence(call, sizeof(call));
    std::memcpy(cursor, &target, sizeof(target)); cursor += sizeof(target);
    for (unsigned int reg = 0; reg < 16; ++reg) xmm(reg, true);
    constexpr unsigned char restore[] = {
        0x48,0x81,0xc4,0x00,0x01,0x00,0x00, // add rsp,256
        0x41,0x5b,0x41,0x5a,0x41,0x59,0x41,0x58,
        0x59,0x5a,0x5e,0x5f,0x9d,0xc3, // rcx,rdx,rsi,rdi,popfq,ret
    };
    sequence(restore, sizeof(restore));
    return static_cast<std::size_t>(cursor-output);
}

} // namespace fl_server_patch::native_patch
