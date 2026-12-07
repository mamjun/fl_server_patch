#pragma once

#include <cstddef>
#include <cstdint>
#include <link.h>

namespace dst {

struct Image {
    std::uintptr_t base = 0;
    const ElfW(Phdr)* headers = nullptr;
    ElfW(Half) count = 0;
};

struct RpcTargets {
    const unsigned char* broadcast = nullptr;
    const unsigned char* local_dispatch = nullptr;
    const void* network_manager_slot = nullptr;
    std::size_t is_server_offset = 0;
};

Image main_image();
bool mapped(const Image& image, std::uintptr_t rva, std::size_t size,
            ElfW(Word) required_flags, ElfW(Word) forbidden_flags = 0);

// Resolve a unique pair of matching functions, then validate their references.
// All failures are logged; this function never modifies the executable.
bool locate_rpc_targets(const Image& image, RpcTargets& result);

} // namespace dst
