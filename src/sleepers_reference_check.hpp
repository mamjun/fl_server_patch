#pragma once
#include "sleepers.hpp"
#include "sleepers_references.hpp"

namespace fl_server_patch::sleepers::refs {
const dst::locator::PreparedPattern& shape(Node node);
bool verify(const dst::Image& image, const std::vector<Address>& functions,
            const std::vector<dst::locator::Node>& nodes, const sync_detail::Targets* maps);
}
