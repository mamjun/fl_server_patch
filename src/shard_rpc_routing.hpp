#pragma once
#include "patch_config.hpp"
#include "rpc_locator.hpp"

namespace fl_server_patch {
// Startup-only. Covers Master-originated A7 and the Master's A6 -> A7 relay.
// Secondary A6 uploads keep their original CALL and never enter our parser.
void install_shard_rpc_target_routing(const dst::Image& image, const Config& config);
}
