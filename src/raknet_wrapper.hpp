#pragma once
#include "patch_config.hpp"
#include "rpc_locator.hpp"

namespace fl_server_patch {
std::uintptr_t prescan_raknet(const dst::Image& image);
void set_raknet_scan_result(std::uintptr_t slot);
// Startup-only patch of the buffered UDP receive allocation/initialization block.
void install_raknet_wrapper_reuse(const dst::Image& image, const Config& config);
}
