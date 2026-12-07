#pragma once

#include "patch_config.hpp"
#include "rpc_locator.hpp"

namespace fl_server_patch {

void install_find_entities_patch(const dst::Image& image, const Config& config);

} // namespace fl_server_patch
