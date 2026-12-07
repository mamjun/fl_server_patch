#include "patch_locator.hpp"
#include "rpc_sender_details.hpp"
#include "rpc_sender_details_profile.hpp"
#include "rpc_sender_details_source.hpp"
#include "rpc_signatures.hpp"
#include "diagnostics.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch::rpc_sender_details {
namespace {
using find_by_detail::Address;
using find_by_detail::State;
using find_by_detail::Symbol;
using dst::signatures::HexPattern;
namespace profile=rpc_sender_details_profile;
constexpr int registry = -10000, globals = -10002;
constexpr char marker[] = "FL_SERVER_PATCH_RPC_SENDER_REPORTER_V1";
constexpr char message[] = "Invalid RPC sender list";
constexpr HexPattern error_block{
    "48 8B 05 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? 48 8D 78 08 E9 ?? ?? ?? ??"
};
constexpr HexPattern client_guard{"4C 8B 7C 24 48 4C 3B 7C 24 40 0F 84 ?? ?? ?? ??"};
constexpr HexPattern shard_guard{"48 8B 44 24 68 48 85 C0 0F 84 ?? ?? ?? ??"};
constexpr HexPattern log_and_cleanup{
    "BA 00 02 00 00 BE 01 00 00 00 31 C0 E8 ?? ?? ?? ?? 48 8B 7B 08 E8 ?? ?? ?? ??"
};
static_assert(profile::client_root.valid && profile::shard_root.valid && error_block.valid
    && client_guard.valid && shard_guard.valid && log_and_cleanup.valid);

struct Failure { Address site = 0, resume = 0; unsigned char before[5]{}; } failures[2];
bool located = false, api_ready = false, installed = false;
bool suppress_log = false;
Address logger_slot = 0;
using Logger = void (*)(void*, int, int, const char*, ...);
Logger logger = nullptr;
thread_local bool reporting = false;
struct Api {
    int (*gettop)(State*);
    void (*settop)(State*, int);
    int (*checkstack)(State*, int);
    int (*type)(State*, int);
    void (*getfield)(State*, int, const char*);
    void (*setfield)(State*, int, const char*);
    void (*pushnil)(State*);
    void (*pushnumber)(State*, double);
    void (*pushstring)(State*, const char*);
    void (*pushvalue)(State*, int);
    void (*pushcclosure)(State*, find_by_detail::CFunction, int);
    const char* (*tolstring)(State*, int, std::size_t*);
    int (*pcall)(State*, int, int, int);
    void (*call)(State*, int, int);
    int (*error)(State*);
} lua{};

Address relative(Address at, std::size_t displacement, std::size_t next)
{
    std::int32_t delta;
    std::memcpy(&delta, reinterpret_cast<const void*>(at + displacement), sizeof(delta));
    return static_cast<Address>(static_cast<std::intptr_t>(at + next) + delta);
}

bool mapped_address(const dst::Image& image, Address at, std::size_t size, ElfW(Word) flags, ElfW(Word) forbidden = PF_W)
{
    return at >= image.base && dst::mapped(image, at - image.base, size, flags, forbidden);
}

template<std::size_t N> bool matches(const dst::Image& image, Address at, const HexPattern<N>& pattern)
{
    return dst::locator::matches(image, at, dst::locator::prepare(pattern.bytes));
}

template<std::size_t N> Address unique(const dst::Image& image, const HexPattern<N>& pattern)
{
    return dst::locator::unique(image, dst::locator::prepare(pattern.bytes));
}

void skip(const char* reason)
{
    std::fprintf(stderr, "[fl_server_patch] rpc-sender-details-v1 skipped: %s\n", reason);
}

int bootstrap(State* state)
{
    lua.getfield(state, registry, marker);
    if (lua.type(state, -1) == 6) return 0;
    lua.getfield(state, globals, "loadstring");
    lua.pushstring(state, rpc_sender_source::bootstrap);
    lua.pushstring(state, "@fl_server_patch/rpc_sender_details.lua");
    lua.call(state, 2, 2);
    if (lua.type(state, -2) != 6) return lua.error(state);
    lua.settop(state, -2);
    lua.call(state, 0, 1);
    lua.setfield(state, registry, marker);
    return 0;
}

void report(State* state, int channel, int modflag)
{
    void* base = nullptr;
    std::memcpy(&base, reinterpret_cast<const void*>(logger_slot), sizeof(base));
    if (!base) return;
    auto* sink = static_cast<unsigned char*>(base) + 8;
    logger(sink, 1, 0x200, "%s", message); // Keep the original error exactly once.
    if (!api_ready || reporting || !lua.checkstack(state, 10)) {
        logger(sink, 1, 0x200, "[fl_server_patch] RPC sender details unavailable (Lua API/stack/reentry)");
        return;
    }
    reporting = true;
    const int top = lua.gettop(state);
    lua.getfield(state, registry, marker);
    if (lua.type(state, -1) == 6) {
        lua.pushnumber(state, channel);
        lua.pushnumber(state, modflag);
        // Only identity and targets; never log the RPC payload arguments.
        for (int i = 1; i <= 3; ++i) {
            if (i <= top && (modflag != 0 || i < 3)) lua.pushvalue(state, i); else lua.pushnil(state);
        }
        const int status = lua.pcall(state, 5, 1, 0);
        if (status == 0 && lua.type(state, -1) == 4) {
            std::size_t size = 0;
            const char* text = lua.tolstring(state, -1, &size);
            logger(sink, 1, 0x200, "[fl_server_patch] RPC sender details: %.*s",
                static_cast<int>(size > 6144 ? 6144 : size), text);
        } else {
            logger(sink, 1, 0x200, "[fl_server_patch] RPC sender details unavailable (reporter status=%d)", status);
        }
    } else {
        logger(sink, 1, 0x200, "[fl_server_patch] RPC sender details unavailable (reporter not registered)");
    }
    lua.settop(state, top);
    reporting = false;
}

bool displacement(Address site, Address target, std::int32_t& delta)
{
    const auto value = static_cast<std::int64_t>(target) - static_cast<std::int64_t>(site + 5);
    if (value < std::numeric_limits<std::int32_t>::min() || value > std::numeric_limits<std::int32_t>::max()) return false;
    delta = static_cast<std::int32_t>(value);
    return true;
}

unsigned char* allocate_relay(std::size_t page_size)
{
    const auto aligned = failures[0].site - failures[0].site % page_size;
    for (Address i = 1; i <= 64; ++i) for (int direction = 0; direction < 2; ++direction) {
        const Address distance = i * 16 * 1024 * 1024;
        if ((!direction && aligned > std::numeric_limits<Address>::max() - distance)
            || (direction && aligned < distance + page_size)) continue;
        const auto hint = direction ? aligned - distance : aligned + distance;
        auto* memory = mmap(reinterpret_cast<void*>(hint), page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (memory == MAP_FAILED) continue;
        std::int32_t delta;
        const auto address = reinterpret_cast<Address>(memory);
        if (displacement(failures[0].site, address, delta) && displacement(failures[1].site, address + 64, delta))
            return static_cast<unsigned char*>(memory);
        munmap(memory, page_size);
    }
    return nullptr;
}

std::size_t emit_relay(unsigned char* out, unsigned int channel, Address resume)
{
    if (suppress_log) {
        // Skip only the logger and retain the original post-logger cleanup.
        // No Lua access, diagnostics, or changes to the invalid-target branch.
        const unsigned char jump[] = {0xf3,0x0f,0x1e,0xfa,0x3e,0xff,0x25,0,0,0,0};
        std::memcpy(out, jump, sizeof(jump));
        std::memcpy(out + sizeof(jump), &resume, sizeof(resume));
        return sizeof(jump) + sizeof(resume);
    }
    // The encoder's stack is already 16-byte aligned at the original log call.
    // Callee-saved registers stay live; the original logger clobbers volatile regs.
    const unsigned char prefix[] = {0xf3,0x0f,0x1e,0xfa,0x48,0x89,0xef,0xbe};
    std::memcpy(out, prefix, sizeof(prefix));
    std::memcpy(out + 8, &channel, 4);
    std::size_t at = 12;
    if (channel == 0) {
        const unsigned char flag[] = {0x44,0x89,0xea}; // edx=r13d
        std::memcpy(out + at, flag, sizeof(flag)); at += sizeof(flag);
    } else {
        const unsigned char flag[] = {0x8b,0x54,0x24,0x0c}; // edx=[rsp+0xc]
        std::memcpy(out + at, flag, sizeof(flag)); at += sizeof(flag);
    }
    out[at++] = 0x48; out[at++] = 0xb8;
    const auto callback = reinterpret_cast<Address>(&report);
    std::memcpy(out + at, &callback, 8); at += 8;
    out[at++] = 0xff; out[at++] = 0xd0;
    // NOTRACK jump to the original post-logger cleanup, without a new frame.
    const unsigned char jump[] = {0x3e,0xff,0x25,0,0,0,0};
    std::memcpy(out + at, jump, sizeof(jump)); at += sizeof(jump);
    std::memcpy(out + at, &resume, 8); return at + 8;
}

void restore_pages(const Address* pages, std::size_t count, std::size_t page_size)
{
    for (std::size_t i = 0; i < count; ++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]), page_size, PROT_READ | PROT_EXEC) != 0) {
            std::fprintf(stderr, "[fl_server_patch] rpc-sender-details-v1 cannot restore RX; aborting startup\n");
            _exit(EXIT_FAILURE);
        }
    }
}
}

void prepare(const dst::Image& image, bool suppress)
{
    suppress_log = suppress;
    const Address roots[] = {unique(image, profile::client_root), unique(image, profile::shard_root)};
    if (!roots[0] || !roots[1]) { skip("encoder roots unavailable or ambiguous"); return; }
    const auto& error_shape = dst::locator::prepare(error_block.bytes);
    // Function-relative offsets belong to these verified instruction profiles.
    constexpr std::size_t guards[] = {0x21d, 0x310}, errors[] = {0x918, 0x860};
    Address common_logger = 0, common_slot = 0;
    for (std::size_t i = 0; i < 2; ++i) {
        const auto guard = roots[i] + guards[i], block = roots[i] + errors[i];
        const bool guarded = i == 0 ? matches(image, guard, client_guard) && relative(guard, 12, 16) == block
            : matches(image, guard, shard_guard) && relative(guard, 10, 14) == block;
        if (!guarded || !dst::locator::matches(image, block, error_shape)
            || !dst::locator::references_string(image, block, error_shape, 10, 14, message)) {
            skip("empty-target branch or Lua frame layout changed"); return;
        }
        const auto setup = relative(block, 19, 23), slot = relative(block, 3, 7);
        if (!matches(image, setup, log_and_cleanup) || !mapped_address(image, slot, sizeof(void*), PF_R, 0)) {
            skip("logger/cleanup shape changed"); return;
        }
        const auto target = relative(setup, 13, 17);
        if (!mapped_address(image, target, 4, PF_R | PF_X)
            || std::memcmp(reinterpret_cast<const void*>(target), "\xf3\x0f\x1e\xfa", 4)
            || (i && (target != common_logger || slot != common_slot))) {
            skip("logger reference graph changed"); return;
        }
        common_logger = target; common_slot = slot;
        failures[i].site = block + 18;
        failures[i].resume = setup + 17;
        std::memcpy(failures[i].before, reinterpret_cast<const void*>(block + 18), 5);
    }
    logger = reinterpret_cast<Logger>(common_logger);
    logger_slot = common_slot;
    located = true;
}

bool prepared() { return located; }

bool configure(const dst::Image& image, const find_by_detail::Targets& targets)
{
    if (!located || suppress_log) return false;
    const Symbol required[] = {Symbol::lua_gettop, Symbol::lua_settop, Symbol::lua_checkstack, Symbol::lua_type,
        Symbol::lua_getfield, Symbol::lua_setfield, Symbol::lua_pushnil, Symbol::lua_pushnumber,
        Symbol::lua_pushstring, Symbol::lua_pushvalue, Symbol::lua_pushcclosure, Symbol::ref_41fec0,
        Symbol::lua_call, Symbol::lua_error, Symbol::lua_pcall};
    for (auto symbol : required) if (!mapped_address(image, targets.get(symbol), 4, PF_R | PF_X)) return false;
#define BIND(field, symbol) lua.field = reinterpret_cast<decltype(lua.field)>(targets.get(Symbol::symbol))
    BIND(gettop, lua_gettop); BIND(settop, lua_settop); BIND(checkstack, lua_checkstack); BIND(type, lua_type);
    BIND(getfield, lua_getfield); BIND(setfield, lua_setfield); BIND(pushnil, lua_pushnil); BIND(pushnumber, lua_pushnumber);
    BIND(pushstring, lua_pushstring); BIND(pushvalue, lua_pushvalue); BIND(pushcclosure, lua_pushcclosure);
    BIND(tolstring, ref_41fec0); BIND(call, lua_call); BIND(error, lua_error); BIND(pcall, lua_pcall);
#undef BIND
    api_ready = true;
    return true;
}

void install(const dst::Image& image)
{
    if (!located || (!suppress_log && !api_ready) || installed) return;
    const auto query = sysconf(_SC_PAGESIZE);
    if (query < 128) { skip("invalid page size"); return; }
    const auto page_size = static_cast<std::size_t>(query);
    auto* relay = allocate_relay(page_size);
    if (!relay) { skip("near relay unavailable"); return; }
    for (unsigned int i = 0; i < 2; ++i) (void)emit_relay(relay + i * 64, i, failures[i].resume);
    __builtin___clear_cache(reinterpret_cast<char*>(relay), reinterpret_cast<char*>(relay + 128));
    if (mprotect(relay, page_size, PROT_READ | PROT_EXEC) != 0) { munmap(relay, page_size); skip("cannot seal relay"); return; }
    Address pages[4]{}; std::size_t count = 0;
    unsigned char after[2][5]{};
    for (std::size_t i = 0; i < 2; ++i) {
        const auto site = failures[i].site;
        std::int32_t delta;
        if (!displacement(site, reinterpret_cast<Address>(relay + i * 64), delta)) { munmap(relay, page_size); return; }
        after[i][0] = 0xe9; std::memcpy(after[i] + 1, &delta, 4);
        const auto first = site - site % page_size, last = (site + 4) - (site + 4) % page_size;
        for (auto page = first;; page += page_size) {
            if (!mapped_address(image, page, page_size, PF_R | PF_X)) { munmap(relay, page_size); skip("jump page outside RX"); return; }
            bool seen = false;
            for (std::size_t j = 0; j < count; ++j) seen = seen || pages[j] == page;
            if (!seen) pages[count++] = page;
            if (page == last) break;
        }
    }
    std::size_t writable = 0;
    for (; writable < count; ++writable)
        if (mprotect(reinterpret_cast<void*>(pages[writable]), page_size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) break;
    if (writable != count) {
        restore_pages(pages, writable, page_size); munmap(relay, page_size); skip("jump pages not writable"); return;
    }
    for (const auto& failure : failures) if (std::memcmp(reinterpret_cast<const void*>(failure.site), failure.before, 5)) {
        restore_pages(pages, count, page_size); munmap(relay, page_size); skip("jump modified by another patch"); return;
    }
    for (std::size_t i = 0; i < 2; ++i) {
        std::memcpy(reinterpret_cast<void*>(failures[i].site), after[i], 5);
        __builtin___clear_cache(reinterpret_cast<char*>(failures[i].site), reinterpret_cast<char*>(failures[i].site + 5));
    }
    restore_pages(pages, count, page_size);
    installed = true;
    fl_server_patch::log_install("[fl_server_patch] rpc-sender-details-v1 installed: client/shard empty-target errors (%s)\n",
                       suppress_log ? "silent" : "diagnostics");
}

void register_reporter(State* state)
{
    if (!installed || suppress_log) return;
    const int top = lua.gettop(state);
    if (!lua.checkstack(state, 8)) return;
    lua.pushcclosure(state, &bootstrap, 0);
    const int status = lua.pcall(state, 0, 0, 0);
    if (status != 0) {
        const char* reason = lua.type(state, -1) == 4
            ? lua.tolstring(state, -1, nullptr) : "non-string Lua error";
        std::fprintf(stderr, "[fl_server_patch] rpc-sender-details-v1 initialization failed: %s\n", reason);
    }
    lua.getfield(state, registry, marker);
    const bool ready = status == 0 && lua.type(state, -1) == 6;
    lua.settop(state, top);
    if (status == 0) {
        fl_server_patch::log_install("[fl_server_patch] rpc-sender-details-v1 %s Lua reporter\n", ready ? "prepared" : "skipped");
    }
}
}
