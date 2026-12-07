#pragma once

#include "steam_cm.hpp"
#include <string>
#include <vector>

namespace fl_server_patch::cm_directory {
struct Node { std::string host, dc; };
std::vector<Node> cached_nodes(SteamCmRegion region);
void refresh_after_connect();
}
