#pragma once
#include "patch_locator.hpp"

// Internal scan-cache seam. Only PreparedPattern::scan calls these helpers.
namespace dst::locator::cache_detail {
bool restore(const Image& image, const PreparedPattern& pattern,
             const std::vector<std::int16_t>& values, std::size_t trailing,
             std::vector<Address>& hits);
} // namespace dst::locator::cache_detail
