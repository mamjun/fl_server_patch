#pragma once

#include "patch_config.hpp"
#include "rpc_locator.hpp"

namespace fl_server_patch {

// Independent of the ShardRPC feature. Startup only; failures log and skip.
void install_sync_patch(const dst::Image& image, const Config& config);

} // namespace fl_server_patch
