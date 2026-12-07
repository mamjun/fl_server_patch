#include "migration_arrival_save.hpp"
#include "migration_arrival_save_profile.hpp"
#include "diagnostics.hpp"
#include "native_call_sites.hpp"
#include "patch_locator.hpp"

#include <limits.h>

namespace fl_server_patch {
namespace {
using native_patch::Address;
namespace loc = dst::locator;
namespace profile = migration_arrival_profile;

// Root is a native std::string reference; only its first (data) pointer is read.
// Keep the native stack arguments (slot and success) and return value intact.
using Save = std::uint64_t (*)(void*, const void*, const char*, const void*,
                              unsigned int, const void*, unsigned int, unsigned char*);
using WriteBytes = unsigned int (*)(const char*, const void*, unsigned int,
                                    const void*, unsigned int, unsigned char*);
Save native_save = nullptr;
WriteBytes write_bytes = nullptr;

bool previous_path(const void* root, const char* filename, char (&output)[PATH_MAX])
{
    const auto length = strnlen(filename, sizeof(output));
    if (length < 11 || length == sizeof(output) || filename[length - 11] != '/') return false;
    std::uint64_t number = 0;
    for (std::size_t i = length - 10; i < length; ++i) {
        const auto digit = static_cast<unsigned char>(filename[i]) - static_cast<unsigned int>('0');
        if (digit > 9) return false;
        number = number * 10 + digit;
    }
    // Match the reference lower boundary: supplement snapshot IDs >= 3 only.
    if (number < 3 || number > std::numeric_limits<unsigned int>::max()) return false;
    const char* root_path;
    std::memcpy(&root_path, root, sizeof(root_path));
    const auto root_length = strnlen(root_path, sizeof(output));
    if (root_length == 0 || root_length >= sizeof(output) - length) return false;
    std::memcpy(output, root_path, root_length);
    std::memcpy(output + root_length, filename, length - 10);
    std::snprintf(output + root_length + length - 10, 11, "%010u",
                  static_cast<unsigned int>(number - 1));
    // Match the original storage wrapper's single /save/../ normalization
    // before passing the complete filename to its lower-level byte writer.
    if (auto* part = std::strstr(output, "/save/../"))
        std::memmove(part + 1, part + 9, std::strlen(part + 9) + 1);
    return true;
}

std::uint64_t save_arrival(void* storage, const void* root, const char* filename,
                           const void* data, unsigned int length, const void* callback,
                           unsigned int slot, unsigned char* success)
{
    const auto result = native_save(storage, root, filename, data, length, callback, slot, success);
    if (*success == 0) return result;

    // The receiver keeps root, callback and the complete received buffer alive
    // until this call returns. No player reserialization or second callback
    // side effect: the verified callback only updates the supplied success byte.
    char backup[PATH_MAX];
    if (!previous_path(root, filename, backup)) {
        FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] migration-arrival-save: skipped previous copy; "
                           "unusable snapshot path (original save retained)\n");
        return result;
    }
    unsigned char copied = 0;
    // The original wrapper can raise a critical save error. The extra copy uses
    // its underlying byte writer so its failure cannot enter that handler.
    write_bytes(backup, data, length, callback, slot, &copied);
    if (!copied) {
        std::fprintf(stderr, "[fl_server_patch] migration-arrival-save: previous copy failed "
                     "(original save retained): %s\n", filename);
    } else {
        FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] migration-arrival-save: retained previous copy "
                           "for %s (%u bytes)\n", filename, length);
    }
    return result;
}

template<std::size_t N>
bool matches(const dst::Image& image, Address at, const dst::signatures::HexPattern<N>& pattern)
{
    return loc::matches(image, at, loc::prepare(pattern.bytes));
}

bool reference(const dst::Image& image, Address source, const loc::PreparedPattern& shape,
               std::size_t displacement, std::size_t next, Address& target)
{
    return loc::reference(image, source, shape, loc::Reference{displacement, next}, target);
}

bool locate(const dst::Image& image, Address& site, Address& save, Address& writer)
{
    const auto& receiver_shape = loc::prepare(profile::receiver.bytes);
    const auto receiver = loc::unique(image, receiver_shape);
    if (!receiver || !loc::references_string(image, receiver, receiver_shape,
            profile::log_lea + 3, profile::log_lea + 7, "[Shard] #%u -> %s")) return false;

    Address snapshot, format, callback, body;
    if (!reference(image, receiver, receiver_shape, profile::snapshot_call + 1,
                   profile::snapshot_call + 5, snapshot)
        || !matches(image, snapshot, profile::snapshot)
        || !reference(image, receiver, receiver_shape, profile::format_call + 1,
                      profile::format_call + 5, format)
        || !matches(image, format, profile::format_snapshot)
        || !loc::references_string(image, format, loc::prepare(profile::format_snapshot.bytes),
                                   0x17, 0x1B, "/%.10u")
        || !reference(image, receiver, receiver_shape, profile::callback_lea + 3,
                      profile::callback_lea + 7, callback)
        || !matches(image, callback, profile::success_callback)
        || !reference(image, receiver, receiver_shape, profile::save_call + 1,
                      profile::save_call + 5, save)
        || !matches(image, save, profile::save_thunk)
        || !reference(image, save, loc::prepare(profile::save_thunk.bytes), 8, 12, body)
        || !matches(image, body, profile::save_body)) return false;

    const auto write_site = body + profile::byte_write_setup;
    const auto& write_shape = loc::prepare(profile::byte_write_call.bytes);
    if (!loc::matches(image, write_site, write_shape)
        || !reference(image, write_site, write_shape, 0x1B, 0x1F, writer)
        || !matches(image, writer, profile::byte_writer)) return false;
    site = receiver + profile::save_call;
    return true;
}

bool install(const dst::Image& image)
{
    Address site, save, writer;
    if (!locate(image, site, save, writer)) return false;
    const auto query = sysconf(_SC_PAGESIZE);
    if (query <= 0) return false;
    const auto size = static_cast<std::size_t>(query);
    auto* relay = native_patch::near_page(site, size);
    if (!relay) return false;
    // Tail-forward all eight arguments, including both original stack slots.
    // The guarded receiver does not retain caller-saved registers after this call.
    const auto relay_size = native_patch::absolute_relay(relay, reinterpret_cast<Address>(&save_arrival));
    const Address page = site - site % size;
    const auto span = ((site + 4) / size + 1) * size - page;
    native_patch::Patch patch;
    if (!native_patch::prepare(patch, site, save, reinterpret_cast<Address>(relay))
        || mprotect(relay, size, PROT_READ | PROT_EXEC) != 0
        || mprotect(reinterpret_cast<void*>(page), span, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        munmap(relay, size);
        return false;
    }
    native_save = reinterpret_cast<Save>(save);
    write_bytes = reinterpret_cast<WriteBytes>(writer);
    std::memcpy(reinterpret_cast<void*>(site), patch.after, sizeof(patch.after));
    __builtin___clear_cache(reinterpret_cast<char*>(relay), reinterpret_cast<char*>(relay + relay_size));
    __builtin___clear_cache(reinterpret_cast<char*>(site), reinterpret_cast<char*>(site + sizeof(patch.after)));
    native_patch::restore(&page, 1, span);
    return true;
}
}

void install_migration_arrival_save(const dst::Image& image, const Config& config)
{
    if (!config.migration_arrival_save_protection) return;
    if (install(image)) {
        log_install("[fl_server_patch] migration-arrival-save-v1 installed: "
                    "received bytes copied to previous snapshot after native save success\n");
    } else {
        std::fprintf(stderr, "[fl_server_patch] migration-arrival-save-v1 skipped: "
                     "unmatched receiver/storage path or unavailable call relay\n");
    }
}
}
