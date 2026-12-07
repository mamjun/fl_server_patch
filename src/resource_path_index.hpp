#pragma once
#include <cstddef>

namespace fl_server_patch::resource_path_index {
struct View { const char* data=nullptr; std::size_t size=0; };
// Tokens prevent in-flight calls from recording into a later VM/window.
// Local mode never publishes or touches the shared cache directory.
const char* begin(View context, bool& writer, bool local=false);
View lookup(View token, View key);
void record(View token, View key, View value);
// Publish the builder once, then retain a read-only snapshot until reset/rebind.
bool seal(View token);
void finish(View token, bool publish);
void reset();
}
