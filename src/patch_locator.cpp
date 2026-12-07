#include "patch_locator.hpp"
#include "patch_locator_cache.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <utility>

namespace dst::locator {
PreparedPattern::PreparedPattern(std::vector<std::int16_t> values) : values_(std::move(values))
{
    for (auto value : values_) if (value < -1 || value > 255) return;
    bytes_.resize(values_.size());
    for (std::size_t i = 0; i < values_.size();) {
        if (values_[i] < 0) { ++i; continue; }
        const auto start = i;
        while (i < values_.size() && values_[i] >= 0) {
            bytes_[i] = static_cast<unsigned char>(values_[i]);
            ++i;
        }
        runs_.push_back({start, i - start});
    }
    std::stable_sort(runs_.begin(), runs_.end(), [](const Run& a, const Run& b) { return a.size > b.size; });
}

const PreparedPattern& prepare(std::vector<std::int16_t> values)
{
    thread_local std::map<std::vector<std::int16_t>, PreparedPattern> rules;
    const auto found = rules.find(values);
    if (found != rules.end()) return found->second;
    return rules.emplace(values, PreparedPattern(values)).first->second;
}

bool PreparedPattern::matches(const unsigned char* bytes) const
{
    if (!valid()) return false;
    for (const auto& run : runs_)
        if (std::memcmp(bytes + run.offset, bytes_.data() + run.offset, run.size)) return false;
    return true;
}

bool PreparedPattern::wildcard(std::size_t offset, std::size_t width) const
{
    if (offset > size() || width > size() - offset) return false;
    for (std::size_t i = 0; i < width; ++i) if (values_[offset + i] != -1) return false;
    return true;
}

std::vector<Address> PreparedPattern::scan(const Image& image, std::size_t trailing_bytes) const
{
    std::vector<Address> hits;
    if (!valid() || !image.headers) return hits;
    if (cache_detail::restore(image, *this, values_, trailing_bytes, hits)) return hits;
    return scan_segments(image, trailing_bytes);
}

std::vector<Address> PreparedPattern::scan_segments(const Image& image, std::size_t trailing_bytes) const
{
    std::vector<Address> hits;
    const auto& anchor = runs_.front();
    for (ElfW(Half) i = 0; i < image.count; ++i) {
        const auto& segment = image.headers[i];
        if (segment.p_type != PT_LOAD || (segment.p_flags & (PF_R | PF_W | PF_X)) != (PF_R | PF_X)
            || segment.p_filesz < size() || trailing_bytes > segment.p_filesz - size()) continue;
        const auto* data = reinterpret_cast<const unsigned char*>(image.base + segment.p_vaddr);
        // Only anchor positions for which the entire shape fits this segment.
        const auto* cursor = data + anchor.offset;
        const auto* end = data + segment.p_filesz - size() - trailing_bytes + anchor.offset + anchor.size;
        while (cursor < end) {
            const auto* hit = static_cast<const unsigned char*>(
                ::memmem(cursor, static_cast<std::size_t>(end - cursor), bytes_.data() + anchor.offset, anchor.size));
            if (!hit) break;
            const auto* start = hit - anchor.offset;
            bool match = true;
            for (std::size_t j = 1; j < runs_.size(); ++j) {
                const auto& run = runs_[j];
                if (std::memcmp(start + run.offset, bytes_.data() + run.offset, run.size)) { match = false; break; }
            }
            if (match) hits.push_back(reinterpret_cast<Address>(start));
            cursor = hit + 1; // Keep overlaps and every ambiguous candidate.
        }
    }
    return hits;
}

const char* status_name(Status status)
{
    switch (status) {
    case Status::matched: return "matched";
    case Status::missing: return "missing";
    case Status::ambiguous: return "ambiguous";
    case Status::shape_mismatch: return "shape mismatch";
    case Status::reference_mismatch: return "reference mismatch";
    case Status::invalid_rule: return "invalid rule";
    case Status::blocked: return "unresolved dependency";
    }
    return "invalid status";
}

Candidates scan(const Image& image, const PreparedPattern& pattern)
{
    Candidates result;
    if (!pattern.valid()) { result.status = Status::invalid_rule; return result; }
    result.addresses = pattern.scan(image);
    result.status = result.addresses.empty() ? Status::missing
        : result.addresses.size() == 1 ? Status::matched : Status::ambiguous;
    return result;
}

bool matches(const Image& image, Address address, const PreparedPattern& pattern)
{
    return pattern.valid() && address >= image.base
        && mapped(image, address - image.base, pattern.size(), PF_R | PF_X, PF_W)
        && pattern.matches(reinterpret_cast<const unsigned char*>(address));
}

bool reference(const Image& image, Address source, const PreparedPattern& shape,
               const Reference& ref, Address& target)
{
    if ((ref.width != 1 && ref.width != 4) || !shape.wildcard(ref.displacement, ref.width)
        || ref.next > shape.size() || ref.next < ref.width || ref.displacement > ref.next - ref.width
        || source < image.base || !mapped(image, source - image.base, shape.size(), PF_R | PF_X, PF_W)
        || ref.next > std::numeric_limits<Address>::max() - source) return false;
    std::int64_t delta;
    if (ref.width == 1) {
        std::int8_t value;
        std::memcpy(&value, reinterpret_cast<const void*>(source + ref.displacement), 1);
        delta = value;
    } else {
        std::int32_t value;
        std::memcpy(&value, reinterpret_cast<const void*>(source + ref.displacement), 4);
        delta = value;
    }
    const auto next = source + ref.next;
    if ((delta < 0 && next < static_cast<Address>(-delta))
        || (delta >= 0 && static_cast<Address>(delta) > std::numeric_limits<Address>::max() - next)) return false;
    const auto resolved = delta < 0 ? next - static_cast<Address>(-delta) : next + static_cast<Address>(delta);
    if (resolved < image.base || !mapped(image, resolved - image.base, ref.target_size, ref.required, ref.forbidden)) return false;
    target = resolved;
    return true;
}

bool resolve(const Image& image, const std::vector<Node>& nodes,
             std::vector<Address>& output, Failure& failure)
{
    failure = {};
    std::vector<Address> bound(nodes.size());
    std::vector<bool> checked(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        failure.node = i;
        const auto& node = nodes[i];
        if (!node.shape || !node.shape->valid()) { failure.status = Status::invalid_rule; return false; }
        for (const auto& ref : node.refs) {
            if (ref.target < -1 || (ref.target >= 0 && static_cast<std::size_t>(ref.target) >= nodes.size())
                || (ref.width != 1 && ref.width != 4) || !node.shape->wildcard(ref.displacement, ref.width)
                || ref.next > node.shape->size() || ref.next < ref.width || ref.displacement > ref.next - ref.width) {
                failure.status = Status::invalid_rule; failure.displacement = ref.displacement; return false;
            }
        }
        bound[i] = node.seed;
        if (!node.root) continue;
        auto candidates = scan(image, *node.shape);
        if (candidates.status != Status::matched) {
            failure.status = candidates.status; failure.candidates = std::move(candidates.addresses); return false;
        }
        if (bound[i] && bound[i] != candidates.unique()) { failure.status = Status::reference_mismatch; return false; }
        bound[i] = candidates.unique();
    }
    std::size_t remaining = nodes.size();
    while (remaining) {
        bool progress = false;
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            if (checked[i] || !bound[i]) continue;
            failure.node = i;
            failure.displacement = 0;
            const auto& node = nodes[i];
            if (!matches(image, bound[i], *node.shape)) { failure.status = Status::shape_mismatch; return false; }
            for (const auto& ref : node.refs) {
                Address target = 0;
                failure.displacement = ref.displacement;
                if (!reference(image, bound[i], *node.shape, ref, target)) { failure.status = Status::reference_mismatch; return false; }
                if (ref.target < 0) continue;
                auto& slot = bound[ref.target];
                if (slot && slot != target) { failure.status = Status::reference_mismatch; failure.target = target; return false; }
                slot = target;
            }
            checked[i] = true; --remaining; progress = true;
        }
        if (!progress) {
            failure.status = Status::blocked;
            for (std::size_t i = 0; i < nodes.size(); ++i) if (!checked[i]) { failure.node = i; break; }
            return false;
        }
    }
    output = std::move(bound);
    failure = {};
    return true;
}
} // namespace dst::locator
