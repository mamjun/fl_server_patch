#pragma once
#include "rpc_locator.hpp"
#include "patch_config.hpp"
#include <cstddef>
namespace fl_server_patch::startup_resources {
// Locate before the animation installer changes any of the shared call sites.
void prepare(const dst::Image& image, const Config& config);
// Patches only unused pixel allocation/reading calls, after animation setup.
void install_texture_skip(const dst::Image& image);
bool fast_enabled();
enum class Decode { unavailable, complete, failed };
// No native archive state changes. A failed decode may have changed output.
Decode decode(const void* source, std::size_t source_size, void* archive,
              const void* member_info, void* output, std::size_t output_size);
}
