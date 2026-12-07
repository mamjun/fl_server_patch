#pragma once

#include "find_entity_by_detail.hpp"
#include "rpc_locator.hpp"

namespace fl_server_patch::rpc_sender_details {
void prepare(const dst::Image& image, bool suppress_log = false);
bool prepared();
bool configure(const dst::Image& image, const find_by_detail::Targets& targets);
void install(const dst::Image& image);
void register_reporter(find_by_detail::State* state);
}
