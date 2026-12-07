#pragma once

#include "patch_config.hpp"
#include "rpc_locator.hpp"

#include <cstddef>
#include <cstdint>

namespace fl_server_patch::animation_snapshot {

// Direct element/build allocation and snapshot restore. Build hits skip bulk
// geometry parsing; a small descriptor retains native local material setup.
// grow_buffer is the fully matched game's buffer growth function.
bool install(const dst::Image& image, const Config& config,
             std::uintptr_t load_file, std::uintptr_t grow_buffer) noexcept;
// An eligible native LoadFile scope uses metadata instead of a content digest.
bool active_load() noexcept;
// Generation, source metadata, flags and loader layout; no payload scan.
// Failure disables only cache lookup/publication, not fast decompression.
bool decompression_key(unsigned char (&key)[32]) noexcept;

} // namespace fl_server_patch::animation_snapshot
