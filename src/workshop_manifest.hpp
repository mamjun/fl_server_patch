#pragma once
#include <cstdint>
#include <vector>

namespace fl_server_patch::workshop_manifest {
bool prepare(int argc, char** argv, std::vector<std::uint64_t>& repairs);
bool confirm(const std::vector<std::uint64_t>& repairs);
}
