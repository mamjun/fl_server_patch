#include "workshop_download.hpp"
#include "cache_coordinator.hpp"
#include "diagnostics.hpp"
#include "native_call_sites.hpp"
#include "patch_locator.hpp"
#include "workshop_download_profile.hpp"
#include "workshop_manifest.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <ctime>
#include <dlfcn.h>
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fl_server_patch::workshop_download {
namespace {
namespace coord = cache_coordinator;
namespace profile = workshop_profile;
namespace loc = dst::locator;
using native_patch::Address;
using Item = std::uint64_t;
using Wait = std::uint64_t (*)(unsigned char*);
using Log = std::uint64_t (*)(void*, unsigned, unsigned, const char*, ...);
using DownloadInfo = bool (*)(void*, Item, std::uint64_t*, std::uint64_t*);
Wait original_wait;
Log original_log;
using LegacyUnpack = void (*)(void*, const std::string*, const char*);
LegacyUnpack original_unpack;
std::size_t (*original_archive_read)(void*, std::size_t, std::size_t, std::FILE*);
int (*original_next_entry)(void*);
void (*run_callbacks)();
void** (*context_init)(void*);
void* ugc_context;
DownloadInfo download_info;
const unsigned char* skip_updates;
unsigned stall_limit, preparing_limit;
bool manifest_enabled;
std::vector<Item> repair_items;
void (*insert_item)(void*, Item*, const Item*);

struct Session {
    explicit Session(unsigned char* native_owner) : owner(native_owner) {}
    unsigned char* owner;
    coord::WorkshopStatus status{};
    struct Transfer {
        std::uint64_t bytes = 0;
        bool resubmitted = false;
    };
    std::unordered_map<Item, Transfer> transfers;
    double last_progress = 0;
    double next_poll = 0, next_log = 0;
    bool queries_complete = false;
    // Steam supplies the cache filename and the game supplies workshop-<ID>.
    // Both arguments stay alive throughout the synchronous unpack call.
    Item unpack_item = 0;
    const char* archive = nullptr;
};
thread_local Session* active;

double now()
{
    timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        std::perror("[fl_server_patch] Workshop clock");
        _exit(EXIT_FAILURE);
    }
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

void publish(coord::WorkshopStatus& status, coord::WorkshopPhase phase)
{
    status.phase = phase;
    const double deadline = now() + stall_limit;
    for (;;) {
        status.heartbeat = now();
        const int error = coord::publish_workshop(status);
        if (!error) return;
        if (error == EBUSY && phase == coord::WorkshopPhase::preparing && now() < deadline) continue;
        std::fprintf(stderr, "[fl_server_patch] Workshop: cannot publish manager status: %s\n", std::strerror(error));
        _exit(EXIT_FAILURE);
    }
}

template<class T> T field(const unsigned char* owner, size_t offset)
{
    T value;
    std::memcpy(&value, owner + offset, sizeof(value));
    return value;
}

struct Items {
    Item* begin;
    Item* end;
    size_t size() const { return begin == end ? 0 : static_cast<size_t>(end - begin); }
};
Items items(size_t offset)
{
    return field<Items>(active->owner, offset);
}
void erase_duplicate_items(size_t offset)
{
    auto list = items(offset);
    if (list.size() < 2) return;
    std::unordered_set<Item> unique;
    unique.reserve(list.size());
    Item* output = list.begin;
    for (Item* input = list.begin; input != list.end; ++input)
        if (unique.insert(*input).second) *output++ = *input;
    list.end = output;
    std::memcpy(active->owner + offset, &list, sizeof(list));
}
constexpr size_t collections = 0xc8, requested = 0xf8, pending = 0x128;

// Use the native vector insertion helper so storage stays owned by the game.
void append_repairs(size_t offset)
{
    if (repair_items.empty()) return;
    for (Item id : repair_items) {
        const auto list = items(offset);
        if (list.size() && std::find(list.begin, list.end, id) != list.end) continue;
        auto end = list.end;
        const auto capacity_end = field<Item*>(active->owner, offset + sizeof(Items));
        if (end == capacity_end) {
            insert_item(active->owner + offset, end, &id);
        } else {
            *end++ = id;
            std::memcpy(active->owner + offset + sizeof(Item*), &end, sizeof(end));
        }
    }
}

[[noreturn]] void fail(const char* reason)
{
    auto& status = active->status;
    const auto ids = items(pending);
    status.pending = static_cast<unsigned>(ids.size());
    if (!status.item && ids.size()) status.item = *ids.begin;
    std::fprintf(stderr, "[fl_server_patch] Workshop: %s; pending IDs:", reason);
    for (auto id = ids.begin; id != ids.end; ++id)
        std::fprintf(stderr, " %llu", static_cast<unsigned long long>(*id));
    for (size_t list : {requested, collections}) {
        const auto query = items(list);
        if (query.size()) std::fputs(list == requested ? "; requested IDs:" : "; collection IDs:", stderr);
        for (auto id = query.begin; id != query.end; ++id)
            std::fprintf(stderr, " %llu", static_cast<unsigned long long>(*id));
    }
    std::fputc('\n', stderr);
    publish(status, coord::WorkshopPhase::failed);
    _exit(EXIT_FAILURE);
}

[[noreturn]] void fail_unpack(const char* reason)
{
    auto& session = *active;
    session.status.item = session.unpack_item;
    const auto id = static_cast<unsigned long long>(session.unpack_item);
    char directory[64];
    std::snprintf(directory, sizeof(directory), "../mods/workshop-%llu", id);
    log_install("[fl_server_patch] Workshop Mod %llu download failed: %s\n", id, reason);
    if (unlink(session.archive) != 0 && errno != ENOENT)
        log_install("[fl_server_patch] Mod %llu: cannot remove cached package %s: %s\n", id, session.archive, std::strerror(errno));
    std::error_code error;
    std::filesystem::remove_all(directory, error);
    if (error)
        log_install("[fl_server_patch] Mod %llu: cannot remove extracted directory %s: %s\n", id, directory, error.message().c_str());
    log_install("[fl_server_patch] Mod %llu: stopping startup. Restart to download again; if it keeps failing, disable this Mod.\n", id);
    publish(session.status, coord::WorkshopPhase::failed);
    _exit(EXIT_FAILURE);
}

void unpack_legacy(void* owner, const std::string* folder, const char* archive)
{
    if (!active) return original_unpack(owner, folder, archive);
    // The native caller formats the callback's PublishedFileId as workshop-%lu.
    constexpr std::string_view prefix = "workshop-";
    const std::string_view name(*folder);
    if (name.substr(0, prefix.size()) != prefix) fail("invalid legacy Workshop folder");
    const char* end = name.data() + name.size();
    Item id = 0;
    const auto parsed = std::from_chars(name.data() + prefix.size(), end, id);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !id || !archive || !*archive)
        fail("invalid legacy Workshop item or cache path");
    if (!coord::workshop_update_allowed()) fail("legacy unpack requires shared UGC write access");
    active->unpack_item = id;
    active->archive = archive;
    original_unpack(owner, folder, archive);
    active->archive = nullptr;
    active->unpack_item = 0;
}

std::size_t read_archive(void* buffer, std::size_t size, std::size_t count, std::FILE* file)
{
    const auto read = original_archive_read(buffer, size, count, file);
    if (active && active->archive && read != count) fail_unpack("incomplete read of cached package");
    return read;
}

int next_zip_entry(void* zip)
{
    const int result = original_next_entry(zip);
    // The native caller considers every nonzero result the end of the archive.
    constexpr int end_of_directory = -100;
    if (active && active->archive && result != 0 && result != end_of_directory)
        fail_unpack("cannot read next ZIP directory entry");
    return result;
}

void pump()
{
    run_callbacks();
    auto& session = *active;
    // Both native callback loops run synchronously on the wait's thread.
    // The stock counter measures callback silence, ignoring bytes in flight.
    const std::uint16_t zero = 0;
    std::memcpy(session.owner + 0xc2, &zero, sizeof(zero));
    if (session.owner[0xc0]) {
        if (session.queries_complete && !items(pending).size() && session.status.phase != coord::WorkshopPhase::finishing) {
            session.status = {};
            publish(session.status, coord::WorkshopPhase::finishing);
        }
        return;
    }
    if (now() < session.next_poll) return;
    const auto ids = items(pending);
    auto& status = session.status;
    bool progressed = status.pending != ids.size();
    status.pending = static_cast<unsigned>(ids.size());
    status.item = ids.size() ? *ids.begin : 0;
    status.downloaded = status.total = 0;
    auto** context = ids.size() ? context_init(ugc_context) : nullptr;
    for (auto it = ids.begin; context && *context && it != ids.end; ++it) {
        std::uint64_t bytes = 0, total = 0;
        if (!download_info(*context, *it, &bytes, &total)) continue;
        auto& transfer = session.transfers[*it];
        if (transfer.resubmitted && bytes < transfer.bytes) {
            // The new attempt has its own byte counter. The reset itself is not progress.
            transfer.bytes = bytes;
            transfer.resubmitted = false;
        } else if (bytes > transfer.bytes) {
            transfer.bytes = bytes;
            transfer.resubmitted = false;
            progressed = true;
            status.item = *it;
        }
        if (*it == status.item) { status.downloaded = bytes; status.total = total; }
    }
    const double time = now();
    session.next_poll = time + std::min(1.0, stall_limit / 4.0);
    if (progressed) session.last_progress = time;
    status.idle_seconds = time - session.last_progress;
    if (status.idle_seconds >= stall_limit) {
        char reason[96];
        std::snprintf(reason, sizeof(reason), "no Workshop progress for %.1fs (limit %us)", status.idle_seconds, stall_limit);
        fail(reason);
    }
    publish(status, coord::WorkshopPhase::waiting);
    if (time >= session.next_log) {
        log_install("[fl_server_patch] Workshop waiting: pending=%u item=%llu bytes=%llu/%llu idle=%.0fs\n",
            status.pending, static_cast<unsigned long long>(status.item), static_cast<unsigned long long>(status.downloaded),
            static_cast<unsigned long long>(status.total), status.idle_seconds);
        session.next_log = time + 10;
    }
}

// Several branches share a logger call instruction. Classify the actual
// verified format pointer, so a sibling success branch still follows stock.
const char* formats[std::size(profile::logs)]{};
void inspect_log(const char* format, Item a, Item b, Item c)
{
    if (!active) return;
    for (size_t i = 0; i < std::size(formats); ++i) {
        if (format != formats[i]) continue;
        const auto& site = profile::logs[i];
        if (i == profile::unpack_start_log) return;
        if (active->archive) {
            if (i == profile::folder_retry_log) fail_unpack("cannot create extraction directory");
            if (i == profile::archive_open_log) fail_unpack("cannot open cached package");
            if (i == profile::empty_archive_log) fail_unpack("empty cached package");
            if (i == profile::unzip_failure_log) fail_unpack("legacy Mod extraction failed");
        }
        if (site.fatal) {
            if (site.stack) active->status.item = c;
            else if (std::strstr(format, "ID: %lu") || std::strstr(format, "FAILED: DownloadPublishedFile"))
                active->status.item = b;
            // _exit bypasses ordinary stdio teardown. Keep the native error
            // (including result code, path or item ID) in the redirected console.
            std::fflush(nullptr);
            fail("Steam reported a Workshop error");
        }
        if (i == profile::download_submission_log) {
            // The native request skips DownloadItem when queued or downloading.
            auto it = active->transfers.find(b);
            if (!(a & profile::queued_or_downloading_mask) && it != active->transfers.end()) it->second.resubmitted = true;
            return; // Submitting or retrying alone cannot extend the deadline.
        }
        const bool item_page = std::strstr(format, "ItemQuery got this many results") != nullptr;
        const bool collection_page = std::strstr(format, "CollectionQuery got this many results") != nullptr;
        if (item_page || collection_page) {
            const auto query = items(item_page ? requested : collections);
            const auto page = field<std::uint64_t>(active->owner, item_page ? 0x148 : 0x140);
            if (!query.size() || page > (query.size() - 1) / 50) fail("unexpected Workshop query page");
            const size_t first = page * 50;
            const auto count = std::min<size_t>(50, query.size() - first);
            // The same ID can occur directly and as a collection child.
            if (a < count) {
                const std::unordered_set<Item> unique_ids(query.begin + first, query.begin + first + count);
                if (a < unique_ids.size()) fail("Workshop returned an incomplete query page");
            }
        }
        // The stock collection-only path calls an empty download submitter.
        // No item callback will follow if the final collection has no children.
        if (std::strstr(format, "CollectionQuery finished, downloading mods.") && !items(requested).size()) {
            active->queries_complete = true;
            if (!items(pending).size()) active->owner[0xc0] = 1;
        }
        if (std::strstr(format, "ItemQuery finished all queries")) {
            append_repairs(pending);
            erase_duplicate_items(pending);
            active->queries_complete = true;
        }
        active->last_progress = now();
        break;
    }
}

std::uint64_t log_event(void* sink, unsigned channel, unsigned level, const char* format, Item a, Item b)
{
    const auto result = original_log(sink, channel, level, format, a, b);
    inspect_log(format, a, b, 0);
    return result;
}

std::uint64_t log_event_stack(
    void* sink, unsigned channel, unsigned level, const char* format, Item a, Item b, Item c)
{
    const auto result = original_log(sink, channel, level, format, a, b, c);
    inspect_log(format, a, b, c);
    return result;
}

std::uint64_t wait(unsigned char* owner)
{
    Session session(owner);
    active = &session;
    if (!repair_items.empty()) {
        if (*skip_updates || owner[0xc0] || !coord::workshop_update_allowed())
            fail("manifest repair requires an active Workshop update");
        append_repairs(requested);
    }
    const bool needs_query = !*skip_updates && !owner[0xc0] && (items(requested).size() || items(collections).size());
    if (needs_query && !coord::workshop_update_allowed())
        fail("native update requested after the shard entered the UGC read phase");
    if (needs_query) {
        session.last_progress = now();
        publish(session.status, coord::WorkshopPhase::waiting);
    }
    const auto result = original_wait(owner);
    const bool incomplete_query = needs_query && (!session.queries_complete || !owner[0xc0]);
    if (!*skip_updates && (items(pending).size() || incomplete_query))
        fail("native update returned without completing the requested Workshop query/downloads");
    if (!workshop_manifest::confirm(repair_items)) fail("Workshop manifest repair verification failed");
    repair_items.clear();
    session.status = {};
    publish(session.status, coord::WorkshopPhase::ready);
    if (!coord::finish_workshop_ugc_update()) _exit(EXIT_FAILURE);
    active = nullptr;
    return result;
}

struct Roots {
    std::array<const loc::PreparedPattern*, std::size(profile::shapes)> shapes{};
    std::array<Address, std::size(profile::shapes)> addresses{};
    bool locate(const dst::Image& image) {
        for (size_t i = 0; i < shapes.size(); ++i) {
            const auto& s = profile::shapes[i];
            shapes[i] = &loc::prepare(s.bytes, s.size);
            addresses[i] = loc::unique(image, *shapes[i]);
            if (!addresses[i]) {
                std::fprintf(stderr, "[fl_server_patch] Workshop: no unique match for native profile %zu\n", i);
                return false;
            }
        }
        return true;
    }
    Address resolve(const dst::Image& image, profile::Ref r, ElfW(Word) required, ElfW(Word) forbidden, size_t size = 1) const {
        Address target = 0;
        loc::reference(image, addresses[r.root], *shapes[r.root], {r.displacement, r.next, 4, -1, required, forbidden, size}, target);
        return target;
    }
};

bool install_hooks(const dst::Image& image)
{
    Roots roots;
    if (!roots.locate(image)) return false;
    const auto flag = roots.resolve(image, profile::skip_updates, PF_R | PF_W, PF_X);
    const auto context = roots.resolve(image, profile::ugc_context, PF_R | PF_W, PF_X, sizeof(void*));
    const auto init = roots.resolve(image, profile::context_init, PF_X | PF_R, PF_W);
    const auto insert = roots.resolve(image, profile::insert_item, PF_X | PF_R, PF_W);
    if (!flag || !context || !init || !insert) return false;
    insert_item = reinterpret_cast<decltype(insert_item)>(insert);
    skip_updates = reinterpret_cast<const unsigned char*>(flag);
    ugc_context = reinterpret_cast<void*>(context);
    context_init = reinterpret_cast<decltype(context_init)>(init);
    download_info = reinterpret_cast<DownloadInfo>(dlsym(RTLD_DEFAULT, "SteamAPI_ISteamUGC_GetItemDownloadInfo"));
    if (!download_info) return false;

    const Address root = roots.addresses[profile::wait_index];
    const long page_size = sysconf(_SC_PAGESIZE);
    if (page_size < 4096) return false;
    auto* page = native_patch::near_page(root, page_size);
    if (!page) return false;
    // On preflight failure the caller terminates before game main.
    const Address base = reinterpret_cast<Address>(page);
    // Preserve ENDBR and relocate exactly push rbp; mov rbp,rsp; push r15.
    constexpr unsigned char prologue[] = {0x55,0x48,0x89,0xe5,0x41,0x57};
    const Address entry = root + sizeof(native_patch::endbr);
    if (std::memcmp(reinterpret_cast<void*>(entry), prologue, sizeof(prologue))) return false;
    auto transfer = [](unsigned char* out, Address from, Address to, unsigned char opcode) {
        std::int32_t delta;
        if (!native_patch::relative(from, to, delta)) return false;
        out[0] = opcode;
        std::memcpy(out + 1, &delta, sizeof(delta));
        return true;
    };
    std::memcpy(page, native_patch::endbr, 4);
    std::memcpy(page + 4, prologue, sizeof(prologue));
    constexpr size_t back = 4 + sizeof(prologue);
    if (!transfer(page + back, base + back, entry + sizeof(prologue), 0xe9)) return false;
    size_t used = back + 5;
    auto relay = [&](Address fn) {
        auto address = base + used;
        used += native_patch::preserving_relay(page + used, fn);
        return address;
    };
    const Address wait_relay = relay(reinterpret_cast<Address>(&wait));
    const Address pump_relay = relay(reinterpret_cast<Address>(&pump));
    const Address log_relay = relay(reinterpret_cast<Address>(&log_event));
    const Address unpack_relay = relay(reinterpret_cast<Address>(&unpack_legacy));
    const Address read_relay = relay(reinterpret_cast<Address>(&read_archive));
    const Address next_relay = relay(reinterpret_cast<Address>(&next_zip_entry));
    // This CALL site pushes a third variadic argument to the logger. Its
    // continuation uses callee-saved state, so an ABI call with the original
    // stack frame forwards that argument without preserving_relay's frame.
    const Address stack_log_relay = base + used;
    native_patch::absolute_relay(page + used, reinterpret_cast<Address>(&log_event_stack));
    original_wait = reinterpret_cast<Wait>(page);

    struct Edit { Address address; unsigned char bytes[6]{}; size_t size; };
    std::vector<Edit> edits;
    Edit first{entry, {}, sizeof(prologue)};
    first.bytes[5] = 0x90;
    if (!transfer(first.bytes, entry, wait_relay, 0xe9)) return false;
    edits.push_back(first);
    auto add = [&](size_t idx, size_t offset, unsigned char opcode, Address relay_address, Address& original) {
        const auto target = roots.resolve(image, {idx, offset + 1, offset + 5}, PF_R | PF_X, PF_W);
        Edit change{roots.addresses[idx] + offset, {}, 5};
        if (!target || (original && original != target) || *reinterpret_cast<const unsigned char*>(change.address) != opcode
            || !transfer(change.bytes, change.address, relay_address, opcode)) return false;
        original = target;
        edits.push_back(change);
        return true;
    };
    Address unpack = roots.addresses[profile::legacy_unpack_target], archive_read = 0, next_entry = 0;
    const auto unpack_site = profile::legacy_unpack, read_site = profile::archive_read, next_site = profile::next_zip_entry;
    if (!add(unpack_site.root, unpack_site.offset, 0xe8, unpack_relay, unpack)
        || !add(read_site.root, read_site.offset, 0xe8, read_relay, archive_read)
        || !add(next_site.root, next_site.offset, 0xe8, next_relay, next_entry)) return false;
    original_unpack = reinterpret_cast<LegacyUnpack>(unpack);
    original_archive_read = reinterpret_cast<decltype(original_archive_read)>(archive_read);
    original_next_entry = reinterpret_cast<decltype(original_next_entry)>(next_entry);
    Address callbacks = 0, logger = 0;
    for (auto offset : profile::callback_calls)
        if (!add(profile::wait_index, offset, 0xe8, pump_relay, callbacks)) return false;
    for (size_t i = 0; i < std::size(profile::logs); ++i) {
        const auto& s = profile::logs[i];
        const size_t length = std::strlen(s.text) + 1;
        const auto literal = roots.resolve(image, {s.root, s.lea + s.displacement, s.lea + s.next}, PF_R, PF_W, length);
        if (!literal || std::memcmp(reinterpret_cast<void*>(literal), s.text, length)
            || !add(s.root, s.call, s.tail ? 0xe9 : 0xe8, s.stack ? stack_log_relay : log_relay, logger)) return false;
        formats[i] = reinterpret_cast<const char*>(literal);
    }
    run_callbacks = reinterpret_cast<decltype(run_callbacks)>(callbacks);
    original_log = reinterpret_cast<Log>(logger);
    if (mprotect(page, page_size, PROT_READ | PROT_EXEC) != 0) return false;
    std::vector<Address> pages;
    for (auto& change : edits) {
        const auto last = change.address + change.size - 1;
        for (Address at = change.address - change.address % page_size; at <= last; at += page_size) {
            if (std::find(pages.begin(), pages.end(), at) == pages.end()) pages.push_back(at);
        }
    }
    for (Address at : pages) {
        if (!dst::mapped(image, at - image.base, page_size, PF_R | PF_X, PF_W)
            || mprotect(reinterpret_cast<void*>(at), page_size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return false;
    }
    for (const auto& change : edits) std::memcpy(reinterpret_cast<void*>(change.address), change.bytes, change.size);
    native_patch::restore(pages.data(), pages.size(), page_size);
    return true;
}
} // namespace

void install(const dst::Image& image, const Config& config)
{
    // A subprocess can inherit LD_PRELOAD without being a Steam game server.
    if (!config.workshop_download_guard || !dlsym(RTLD_DEFAULT, "SteamGameServer_RunCallbacks")) return;
    if (!install_hooks(image)) {
        std::fprintf(stderr, "[fl_server_patch] Workshop download guard could not match/install the native update path; stopping startup\n");
        _exit(EXIT_FAILURE);
    }
    manifest_enabled = config.workshop_manifest_verify && config.cache_coordination;
    stall_limit = config.workshop_download_stall_seconds;
    preparing_limit = std::max(config.cache_wait_seconds, stall_limit);
    log_install("[fl_server_patch] Workshop download guard installed; progress stall limit %us\n", stall_limit);
}

bool enabled() { return stall_limit != 0; }

bool verifies_manifest() { return manifest_enabled && coord::is_master_shard(); }

void check_manifest(int argc, char** argv)
{
    coord::WorkshopStatus status;
    publish(status, coord::WorkshopPhase::waiting);
    if (!coord::workshop_update_allowed() || !workshop_manifest::prepare(argc, argv, repair_items)) {
        log_install("[fl_server_patch] Workshop manifest preparation failed; stopping startup\n");
        publish(status, coord::WorkshopPhase::failed);
        _exit(EXIT_FAILURE);
    }
}

void before_main()
{
    if (!enabled()) return;
    if (coord::is_manager()) {
        coord::WorkshopStatus status;
        publish(status, coord::WorkshopPhase::preparing);
    } else if (!coord::wait_for_workshop(preparing_limit, stall_limit)) {
        _exit(EXIT_FAILURE);
    }
}
} // namespace fl_server_patch::workshop_download
