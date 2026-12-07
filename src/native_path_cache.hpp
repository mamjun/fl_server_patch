#pragma once
#include "rpc_locator.hpp"
#include "patch_config.hpp"

namespace fl_server_patch::native_path_cache {
// Locate before the bytecode hook changes kleiloadlua; install disjoint calls after it.
void prepare(const dst::Image&, const Config&);
void install();
bool enabled();
void begin();
void seal();
void suspend();
void reset();
void invalidate();
}
