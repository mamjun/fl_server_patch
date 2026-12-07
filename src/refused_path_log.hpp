#pragma once

#include "rpc_locator.hpp"

namespace fl_server_patch {
// Startup only; silence the exact native "[Mods] refused path %s" message.
void install_refused_path_log_suppression(const dst::Image& image);
// Suppress only the AddAtlas informational log, keeping atlas registration intact.
void install_minimap_atlas_log_suppression(const dst::Image& image);
// Suppress only the missing-prefab log, keeping native preload lookup and return.
void install_undefined_prefab_log_suppression(const dst::Image& image);
}
