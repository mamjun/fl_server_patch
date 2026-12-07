#pragma once

#include "rpc_signatures.hpp"

namespace fl_server_patch::frame_idle_profile {

// Main loop: App::Update(app in RBP), followed by the successful-frame limiter.
inline constexpr dst::signatures::HexPattern update_site{
    "F3 0F 10 44 24 08 48 89 EF E8 ?? ?? ?? ?? 84 C0 75 61"
};

} // namespace fl_server_patch::frame_idle_profile
