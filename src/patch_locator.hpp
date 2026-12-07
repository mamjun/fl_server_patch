#pragma once

#include "rpc_locator.hpp"
#include <array>
#include <cstring>
#include <utility>
#include <vector>

// Startup-only byte-profile location. No patch writes, version/address tables,
// disassembly or game-layout assumptions belong in this module.
namespace dst::locator {
using Address = std::uintptr_t;

inline constexpr char scan_snapshot_name[] = "native-scans-v1";

void prescan_patterns(const Image& image);
enum class ScanMode { independent, manager, reader };
class DiskCache;
// The manager collects candidates before any module installs. After publication,
// manager and reader lookups are restricted to the collected candidates.
class CacheSession {
public:
    explicit CacheSession(const Image& image, ScanMode mode = ScanMode::independent);
    bool publish(int directory, Address raknet_slot_rva);
    bool consume(int directory, Address& raknet_slot_rva);
    ~CacheSession();
    CacheSession(const CacheSession&) = delete;
    CacheSession& operator=(const CacheSession&) = delete;
private:
    DiskCache* cache_ = nullptr;
};

class PreparedPattern {
public:
    explicit PreparedPattern(std::vector<std::int16_t> values);
    std::size_t size() const { return values_.size(); }
    bool valid() const { return !runs_.empty(); }
    // Caller must own/read at least size() bytes. Use matches(Image,...) for
    // untrusted reference targets; this overload is for already bounded data.
    bool matches(const unsigned char* bytes) const;
    bool wildcard(std::size_t offset, std::size_t width) const;
    // trailing_bytes reserves caller-inspected bytes after the masked shape
    // within the same file-backed RX segment (e.g. a following cleanup jump).
    std::vector<Address> scan(const Image& image, std::size_t trailing_bytes = 0) const;

private:
    friend class DiskCache;
    std::vector<Address> scan_segments(const Image& image, std::size_t trailing_bytes) const;
    struct Run { std::size_t offset, size; };
    std::vector<std::int16_t> values_;
    std::vector<unsigned char> bytes_;
    std::vector<Run> runs_;
};

// Cache keys are the complete values, not the array's address or profile name.
// Returned rules live until the calling thread exits. Rules contain no image
// addresses. With CacheSession, saved scan RVAs are checked against current
// bytes before reuse; otherwise scans read the full image. Startup callers must
// serialize with patch writes. No cache or synchronization enters game hooks.
const PreparedPattern& prepare(std::vector<std::int16_t> values);
template<class T> const PreparedPattern& prepare(const T* bytes, std::size_t size)
{
    std::vector<std::int16_t> values;
    values.reserve(size);
    for (std::size_t i = 0; i < size; ++i) {
        if (bytes[i] < -1 || bytes[i] > 255) return prepare(std::vector<std::int16_t>{});
        values.push_back(static_cast<std::int16_t>(bytes[i]));
    }
    return prepare(std::move(values));
}
template<class T, std::size_t N> const PreparedPattern& prepare(const T (&bytes)[N])
{ return prepare(bytes, N); }
template<class T, std::size_t N> const PreparedPattern& prepare(const std::array<T, N>& bytes)
{ return prepare(bytes.data(), bytes.size()); }

enum class Status { matched, missing, ambiguous, shape_mismatch, reference_mismatch, invalid_rule, blocked };
const char* status_name(Status status);

struct Candidates {
    Status status = Status::missing;
    std::vector<Address> addresses;
    Address unique() const { return status == Status::matched && addresses.size() == 1 ? addresses.front() : 0; }
};
Candidates scan(const Image& image, const PreparedPattern& pattern);
inline Address unique(const Image& image, const PreparedPattern& pattern)
{ return scan(image, pattern).unique(); }
// Filter ALL shape hits before checking uniqueness (e.g. same-shape wrappers).
template<class Predicate> Address unique(const Image& image, const PreparedPattern& pattern, Predicate accept)
{
    Address found = 0;
    for (const auto address : pattern.scan(image)) {
        if (!accept(address)) continue;
        if (found) return 0;
        found = address;
    }
    return found;
}
bool matches(const Image& image, Address address, const PreparedPattern& pattern);

struct Reference {
    std::size_t displacement, next;
    std::size_t width = 4;
    int target = -1; // -1: mapping check only; otherwise a node index.
    ElfW(Word) required = PF_R | PF_X;
    ElfW(Word) forbidden = PF_W;
    std::size_t target_size = 1;
};
// Requires an already matched source shape. Checks wildcard operand metadata,
// source range, signed displacement and target mapping before returning it.
bool reference(const Image& image, Address source, const PreparedPattern& shape,
               const Reference& ref, Address& target);

// Match the complete literal, including its terminator, at a referenced read-only address.
template<std::size_t N>
bool references_string(const Image& image, Address source, const PreparedPattern& shape,
                       std::size_t displacement, std::size_t next, const char (&text)[N])
{
    const Reference ref{displacement, next, 4, -1, PF_R, PF_W, N};
    Address target;
    return reference(image, source, shape, ref, target)
        && std::memcmp(reinterpret_cast<const void*>(target), text, N) == 0;
}

struct Node {
    const PreparedPattern* shape;
    std::vector<Reference> refs;
    bool root = false;
    Address seed = 0; // A caller-validated identity; still checked against shape.
};
struct Failure {
    Status status = Status::matched;
    std::size_t node = 0, displacement = 0;
    Address target = 0;
    std::vector<Address> candidates;
};
// Roots/seeds -> bound helpers. No fallback scan for a missing/ambiguous leaf.
// Conflicting incoming edges reject the graph. Output is published only when
// all nodes and references pass; previous output is left untouched on failure.
bool resolve(const Image& image, const std::vector<Node>& nodes,
             std::vector<Address>& output, Failure& failure);
} // namespace dst::locator
