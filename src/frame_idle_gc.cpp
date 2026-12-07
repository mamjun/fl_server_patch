#include "frame_idle_gc.hpp"
#include "frame_idle_gc_profile.hpp"
#include "diagnostics.hpp"
#include "native_call_sites.hpp"
#include "patch_locator.hpp"
#include "rpc_signatures.hpp"

namespace fl_server_patch {
namespace {
using native_patch::Address;
using dst::signatures::HexPattern;
namespace loc = dst::locator;
namespace profile = frame_idle_profile;

template<class T> T load(Address address)
{
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
    return value;
}

// Resolve only operands inside already matched instructions.
Address relative_target(Address displacement)
{
    return displacement + 4 + load<std::int32_t>(displacement);
}

template<std::size_t N>
bool matches_at(const dst::Image& image, Address at, const HexPattern<N>& pattern)
{
    return loc::matches(image, at, loc::prepare(pattern.bytes));
}

using Wait = void (*)(Address, int);
using Elapsed = float (*)(Address);
using Step = void (*)(Address, float);
Wait native_wait;
Elapsed elapsed_seconds;
Step incremental_step;
float* vm_step_budget;

void wait_after_gc(Address timer, int wait_flag, Address app)
{
    constexpr float budget = 0.002f;
    constexpr float minimum_remaining = 0.005f;
    const float remaining = load<float>(timer + 0x10) - elapsed_seconds(timer);
    if (remaining >= minimum_remaining) {
        // Re-read the live simulation after Update, including world transitions.
        const Address game = load<Address>(app + 0x18);
        const Address sim = game ? load<Address>(game + 0x40) : 0;
        const Address state = sim ? load<Address>(sim + 0xd8) : 0;
        if (state) {
            const Address global = load<Address>(state + 0x20);
            // The stock LUA_GCSTOP sets the threshold to (size_t)-3.
            if (load<std::size_t>(global + 0x70) != static_cast<std::size_t>(-3)) {
                const float saved_budget = *vm_step_budget;
                incremental_step(state, budget);
                *vm_step_budget = saved_budget;
            }
        }
    }
    // This uses the same timer origin, so GC time comes out of the sleep.
    native_wait(timer, wait_flag);
}

Address locate(const dst::Image& image)
{
    const auto frame = loc::unique(image, loc::prepare(profile::update_site.bytes));
    if (!frame) return 0;
    const auto app = relative_target(frame + 10);
    const auto end = frame + 0x73;
    if (!matches_at(image, end, HexPattern{"4C 89 E7 E8 ?? ?? ?? ?? BE 01 00 00 00 4C 89 EF E8 ?? ?? ?? ?? 4C 89 EF F3 41 0F 10 84 24 C8 01 00 00"})) return 0;
    const auto wait = relative_target(end + 17);
    if (!matches_at(image, wait + 0x31, HexPattern{"48 89 DF E8 ?? ?? ?? ?? F3 0F 10 4B 10 F3 0F 5C C8"})) return 0;
    const auto clock = relative_target(wait + 0x35);
    if (!matches_at(image, clock, HexPattern{"F3 0F 1E FA 53 48 89 FB BF 04 00 00 00"})) return 0;

    // Follow the application's actual Game -> Simulation -> CollectGarbage calls.
    const auto game_site = app + 0x8a;
    if (!matches_at(image, game_site, HexPattern{"48 8B 7B 18 F3 0F 10 44 24 0C E8 ?? ?? ?? ??"})) return 0;
    const auto sim_site = relative_target(game_site + 11) + 0x1bb;
    if (!matches_at(image, sim_site, HexPattern{"48 8B 45 40 F3 0F 10 44 24 0C 31 F6 C6 40 70 00 48 8B 7D 40 E8 ?? ?? ?? ??"})) return 0;
    const auto gc_site = relative_target(sim_site + 21) + 0x92;
    if (!matches_at(image, gc_site, HexPattern{"48 89 DF E8 ?? ?? ?? ?? F3 0F 10 05"})) return 0;
    const auto collect = relative_target(gc_site + 4);
    if (!matches_at(image, collect, HexPattern{"F3 0F 1E FA 53 48 89 FB 48 8B BF D8 00 00 00 31 D2 BE 03 00 00 00 E8 ?? ?? ?? ?? 39 83 B4 02 00 00 7C 1D 48 8B BB D8 00 00 00 F3 0F 10 83 18 01 00 00 5B E9 ?? ?? ?? ??"})) return 0;
    const auto lua_gc = relative_target(collect + 23);
    if (!matches_at(image, lua_gc, HexPattern{"F3 0F 1E FA 55 53 48 83 EC 08 48 8B 5F 20"}) ||
        !matches_at(image, lua_gc + 0x60, HexPattern{"48 C7 43 70 FD FF FF FF"})) return 0;
    const auto step = relative_target(collect + 0x34);
    if (!matches_at(image, step + 0x1e, HexPattern{"4C 8D 64 24 07 E8 ?? ?? ?? ??"}) ||
        !matches_at(image, step + 0x43, HexPattern{"31 D2 BE 05 00 00 00 48 89 EF E8 ?? ?? ?? ??"}) ||
        relative_target(step + 0x4e) != lua_gc) return 0;
    const auto setter = relative_target(step + 0x24);
    if (!matches_at(image, setter, HexPattern{"F3 0F 1E FA F3 0F 11 05 ?? ?? ?? ?? C3"})) return 0;
    const auto budget = relative_target(setter + 8);
    if (budget < image.base || !dst::mapped(image, budget - image.base, sizeof(float), PF_R | PF_W, PF_X)) return 0;
    native_wait = reinterpret_cast<Wait>(wait);
    elapsed_seconds = reinterpret_cast<Elapsed>(clock);
    incremental_step = reinterpret_cast<Step>(step);
    vm_step_budget = reinterpret_cast<float*>(budget);
    return end + 16;
}

bool install(const dst::Image& image)
{
    const auto site = locate(image);
    const long page_size = sysconf(_SC_PAGESIZE);
    if (!site || page_size <= 0) return false;
    const auto size = static_cast<std::size_t>(page_size);
    auto* relay = native_patch::near_page(site, size);
    if (!relay) return false;
    constexpr unsigned char pass_app[] = {0x48, 0x89, 0xea}; // mov rdx, rbp
    native_patch::preserving_relay(relay, reinterpret_cast<Address>(&wait_after_gc), pass_app, sizeof(pass_app));
    native_patch::Patch patch;
    const Address page = site - site % size;
    const auto span = ((site + 4) / size + 1) * size - page;
    if (!native_patch::prepare(patch, site, reinterpret_cast<Address>(native_wait), reinterpret_cast<Address>(relay)) ||
        mprotect(relay, size, PROT_READ | PROT_EXEC) != 0 ||
        mprotect(reinterpret_cast<void*>(page), span, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        munmap(relay, size);
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(site), patch.after, sizeof(patch.after));
    native_patch::restore(&page, 1, span);
    return true;
}
} // namespace

void install_frame_idle_gc(const dst::Image& image)
{
    if (install(image)) log_install("[fl_server_patch] installed frame-idle-gc: budget=2ms minimum_remaining=5ms\n");
    else std::fprintf(stderr, "[fl_server_patch] frame-idle-gc skipped: unmatched frame/GC path or unavailable call relay\n");
}
} // namespace fl_server_patch
