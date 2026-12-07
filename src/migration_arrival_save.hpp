#pragma once

#include "patch_config.hpp"
#include "rpc_locator.hpp"

namespace fl_server_patch {
void install_migration_arrival_save(const dst::Image& image, const Config& config);
}
