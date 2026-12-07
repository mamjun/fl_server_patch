#pragma once
#include "patch_config.hpp"
#include "rpc_locator.hpp"

namespace fl_server_patch::workshop_download {
void install(const dst::Image& image, const Config& config);
// Called before game main, before readers can evaluate modinfo or Mod scripts.
void before_main();
bool enabled();
bool verifies_manifest();
void check_manifest(int argc, char** argv);
}
