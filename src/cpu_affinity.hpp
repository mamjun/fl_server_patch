#pragma once

namespace fl_server_patch {
struct Config;
// Startup only. Errors disable this feature, not the other game patches.
void initialize_cpu_affinity(const Config& config);
}
