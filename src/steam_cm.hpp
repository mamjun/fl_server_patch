#pragma once

namespace fl_server_patch {
enum class SteamCmRegion { shanghai, hongkong };
void enable_steam_cm_cache_first(bool enabled, SteamCmRegion preferred);
}
