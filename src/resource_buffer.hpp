#pragma once

#include <cstddef>

namespace fl_server_patch::animation_cache {
struct Buffer;
}

namespace fl_server_patch::resource_buffer {

// Reuses existing native vector capacity without initializing its contents.
// Caller must completely overwrite it, or zero it before native decoding.
bool reuse_capacity(animation_cache::Buffer* buffer, std::size_t size);

// Handles the method-0 stored-member path with a bulk copy. Returns false
// without changing state when the read state does not satisfy every guard.
bool read_stored_member(void* archive, void* output, unsigned int size,
                        int& result);

} // namespace fl_server_patch::resource_buffer
