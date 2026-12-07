#pragma once
#include "rpc_signatures.hpp"

namespace fl_server_patch::klei_proxy_profile {
// Shared HTTP initialization: headers, encoding, redirects, then URL.
// The URL call target supplies the original curl_easy_setopt entry.
inline constexpr dst::signatures::HexPattern request_setup{
    "48 8B 93 D8 00 00 00 48 8B BB D0 00 00 00 BE 27 27 00 00 31 "
    "C0 E8 ?? ?? ?? ?? 48 8B BB D0 00 00 00 48 8D 15 ?? ?? ?? ?? "
    "31 C0 BE 76 27 00 00 E8 ?? ?? ?? ?? 48 8B BB D0 00 00 00 BA "
    "01 00 00 00 31 C0 BE 34 00 00 00 E8 ?? ?? ?? ?? 48 8B 53 08 "
    "31 C0 BE 12 27 00 00 48 8B BB D0 00 00 00 E8 ?? ?? ?? ?? 80 "
    "BB A1 00 00 00 00 0F 84 0D 02 00 00 48 83 7B 30 00 0F 85 CA "
    "01 00 00"
};
static_assert(request_setup.valid && request_setup.bytes.size() == 123);
inline constexpr std::size_t url_call_offset = 94;
}
