#include "patch_locator.hpp"
#include "diagnostics.hpp"
#include "rpc_locator.hpp"
#include "rpc_signatures.hpp"

#include <cstdio>
#include <cstring>

namespace dst {
namespace {

int find_main_image(dl_phdr_info* info, std::size_t, void* result)
{
    if (info->dlpi_name != nullptr && info->dlpi_name[0] != '\0') {
        return 0;
    }
    *static_cast<Image*>(result) = {info->dlpi_addr, info->dlpi_phdr, info->dlpi_phnum};
    return 1;
}

struct Matches {
    const unsigned char* first = nullptr;
    std::size_t count = 0;
};

template <std::size_t N>
Matches scan(const Image& image, const signatures::HexPattern<N>& pattern)
{
    const auto candidates = locator::scan(image, locator::prepare(pattern.bytes));
    return {candidates.addresses.empty() ? nullptr : reinterpret_cast<const unsigned char*>(candidates.addresses.front()),
            candidates.addresses.size()};
}

std::uintptr_t relative_target(const unsigned char* instruction, std::size_t displacement,
                               std::size_t instruction_size)
{
    std::int32_t delta = 0;
    std::memcpy(&delta, instruction + displacement, sizeof(delta));
    const auto next = reinterpret_cast<std::intptr_t>(instruction + instruction_size);
    return static_cast<std::uintptr_t>(next + delta);
}

std::uintptr_t call_target(const unsigned char* function, std::size_t offset)
{
    return relative_target(function + offset, 1, 5);
}

std::uintptr_t data_target(const unsigned char* function, std::size_t offset)
{
    return relative_target(function + offset, 3, 7);
}

bool executable_address(const Image& image, std::uintptr_t address)
{
    return address >= image.base && mapped(image, address - image.base, 1, PF_R | PF_X, PF_W);
}

bool references_agree(const Image& image, const unsigned char* broadcast,
                      const unsigned char* local)
{
    // Offsets within this signature family, never executable RVAs. Both paths
    // must use the same constructors, assignment helper, Signal and stack check.
    constexpr std::size_t call_pairs[][2] = {
        {0x39, 0x111}, {0x41, 0x119}, {0x67, 0x140}, {0x92, 0x16B}, {0xBA, 0x179},
    };
    for (const auto& pair : call_pairs) {
        const auto target = call_target(broadcast, pair[0]);
        if (target != call_target(local, pair[1]) || !executable_address(image, target)) {
            return false;
        }
    }
    constexpr std::size_t local_call_pairs[][2] = {
        {0x96, 0x111}, {0x9E, 0x119}, {0xC1, 0x140}, {0xF1, 0x16B},
    };
    for (const auto& pair : local_call_pairs) {
        if (call_target(local, pair[0]) != call_target(local, pair[1])) {
            return false;
        }
    }
    if (!executable_address(image, call_target(local, 0x3F))
        || !executable_address(image, call_target(local, 0x51))) {
        return false;
    }

    // The wrappers must also agree on the unassigned address/GUID objects.
    constexpr std::size_t data_pairs[][3] = {
        {0x46, 0x11E, 8}, {0x4D, 0x125, 24}, {0x5B, 0x134, 2},
    };
    for (const auto& pair : data_pairs) {
        const auto target = data_target(broadcast, pair[0]);
        if (target != data_target(local, pair[1]) || target < image.base
            || !mapped(image, target - image.base, pair[2], PF_R)) {
            return false;
        }
    }
    return data_target(local, 0x44) == data_target(broadcast, 0x46)
        && data_target(local, 0xA7) == data_target(broadcast, 0x4D);
}

} // namespace

Image main_image()
{
    Image image{};
    dl_iterate_phdr(find_main_image, &image);
    return image;
}

bool mapped(const Image& image, std::uintptr_t rva, std::size_t size,
            ElfW(Word) required_flags, ElfW(Word) forbidden_flags)
{
    for (ElfW(Half) i = 0; i < image.count; ++i) {
        const auto& segment = image.headers[i];
        if (segment.p_type != PT_LOAD
            || (segment.p_flags & required_flags) != required_flags
            || (segment.p_flags & forbidden_flags) != 0 || rva < segment.p_vaddr) {
            continue;
        }
        const auto offset = rva - segment.p_vaddr;
        if (offset <= segment.p_memsz && size <= segment.p_memsz - offset) {
            return true;
        }
    }
    return false;
}

bool locate_rpc_targets(const Image& image, RpcTargets& result)
{
    if (image.headers == nullptr) {
        std::fprintf(stderr, "[fl_server_patch] skipped: main executable not found\n");
        return false;
    }
    const auto broadcast = scan(image, signatures::kBroadcast);
    const auto local = scan(image, signatures::kLocal);
    if (broadcast.count != 1 || local.count != 1) {
        std::fprintf(stderr,
            "[fl_server_patch] skipped: signature rpc4-v1 not unique/missing "
            "(broadcast=%zu, local=%zu)\n",
            broadcast.count, local.count);
        return false;
    }
    if (!references_agree(image, broadcast.first, local.first)) {
        std::fprintf(stderr, "[fl_server_patch] skipped: matching functions have inconsistent call/data targets\n");
        return false;
    }
    const auto manager_slot = data_target(local.first, 0x1B);
    std::int32_t server_offset = 0;
    std::memcpy(&server_offset, local.first + 0x34, sizeof(server_offset));
    if (manager_slot < image.base
        || !mapped(image, manager_slot - image.base, sizeof(void*), PF_R | PF_W)
        || server_offset < 0 || server_offset >= 0x10000) {
        std::fprintf(stderr, "[fl_server_patch] skipped: invalid network manager reference or server flag offset\n");
        return false;
    }
    // The full broadcast pattern includes this sequence. Keep the explicit check
    // so changing a signature cannot accidentally authorize a different prologue.
    if (std::memcmp(broadcast.first + signatures::kPatchOffset,
                    signatures::kRelocatablePrologue, sizeof(signatures::kRelocatablePrologue)) != 0) {
        std::fprintf(stderr, "[fl_server_patch] skipped: prologue cannot use this trampoline\n");
        return false;
    }
    result = {broadcast.first, local.first, reinterpret_cast<const void*>(manager_slot),
              static_cast<std::size_t>(server_offset)};
    FL_PATCH_DEBUG_LOG(stderr,
        "[fl_server_patch] matched rpc4-v1: broadcast=%p local=%p manager_slot=%p server_flag=0x%zx\n",
        static_cast<const void*>(result.broadcast), static_cast<const void*>(result.local_dispatch),
        result.network_manager_slot, result.is_server_offset);
    return true;
}

} // namespace dst
