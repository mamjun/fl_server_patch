#pragma once
#include <array>
#include <limits.h>

namespace fl_server_patch::startup_identity {
struct Arguments {
    std::array<char,PATH_MAX> root{}, conf{}, cluster{}, shard{};
};
// Coordination requires explicit root/conf_dir/cluster/shard arguments.
bool read(Arguments& result, const char*& error);
}
