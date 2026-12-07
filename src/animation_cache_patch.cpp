#include "patch_locator.hpp"
#include "diagnostics.hpp"
#include "animation_cache.hpp"
#include "animation_cache_detail.hpp"
#include "animation_cache_profile.hpp"
#include "animation_snapshot.hpp"
#include "startup_resources.hpp"
#include "native_call_sites.hpp"

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {
using Address=std::uintptr_t;
namespace profile=animation_profile;
using Symbol=profile::Symbol;
struct Targets {
    std::array<Address,static_cast<std::size_t>(Symbol::count)> values{};
    Address get(Symbol symbol) const { return values[static_cast<std::size_t>(symbol)]; }
};
template<class T> T read(Address address)
{
    T result; std::memcpy(&result,reinterpret_cast<const void*>(address),sizeof(result)); return result;
}
bool match(const dst::Image& image, Address address, const profile::Pattern& p)
{
    return dst::locator::matches(image, address, dst::locator::prepare(p.bytes, p.size));
}
bool locate(const dst::Image& image, Targets& targets)
{
    if (!image.headers) return false;
    for (const auto& p:profile::patterns) {
        if (!p.root) continue;
        const auto found=dst::locator::unique(image,dst::locator::prepare(p.bytes,p.size));
        if (!found) {
            std::fprintf(stderr,"[fl_server_patch] animation-cache-v1 skipped: missing/ambiguous %s\n",p.name);
            return false;
        }
        targets.values[static_cast<std::size_t>(p.symbol)]=found;
    }
    constexpr auto count=sizeof(profile::patterns)/sizeof(profile::patterns[0]);
    bool checked[count]{};
    std::size_t remaining=count;
    while (remaining) {
        bool progress=false;
        for (std::size_t i=0;i<count;++i) {
            const auto& p=profile::patterns[i];
            const auto address=targets.get(p.symbol);
            if (checked[i] || !address) continue;
            if (!match(image,address,p)) {
                std::fprintf(stderr,"[fl_server_patch] animation-cache-v1 skipped: %s shape mismatch\n",p.name);
                return false;
            }
            for (std::size_t j=0;j<p.ref_count;++j) {
                const auto& r=p.refs[j];
                const auto at=address+r.at;
                const std::int64_t delta=r.width==1 ? read<std::int8_t>(at+r.displacement)
                                                  : read<std::int32_t>(at+r.displacement);
                const auto target=static_cast<Address>(static_cast<std::int64_t>(at+r.size)+delta);
                const bool code=r.kind==profile::Kind::Executable;
                auto& bound=targets.values[static_cast<std::size_t>(r.target)];
                if (target<image.base || !dst::mapped(image,target-image.base,1,code ? PF_R|PF_X : PF_R,code ? PF_W : 0)
                    || (bound && bound!=target)) {
                    std::fprintf(stderr,"[fl_server_patch] animation-cache-v1 skipped: %s reference +0x%zx changed\n",p.name,r.at);
                    return false;
                }
                bound=target;
            }
            checked[i]=true; --remaining; progress=true;
        }
        if (!progress) {
            std::fprintf(stderr,"[fl_server_patch] animation-cache-v1 skipped: unresolved helper graph\n");
            return false;
        }
    }
    // IBT applies to the actual indirect-call targets in Native. Internal
    // helpers used only to verify layout (e.g. info_layout) may have no ENDBR64.
    constexpr Symbol indirect_calls[]={Symbol::open_archive,Symbol::close_archive,
        Symbol::extract,Symbol::locate_member,Symbol::member_info,Symbol::open_member,
        Symbol::read_member,Symbol::close_member,Symbol::grow};
    for (const auto symbol:indirect_calls)
        if (read<std::uint32_t>(targets.get(symbol))!=0xfa1e0ff3U) return false;
    struct Label { Symbol symbol; const char* value; };
    constexpr Label labels[]={{Symbol::load_label,"AnimationFile::LoadFile"},
                              {Symbol::anim_name,"anim.bin"},{Symbol::build_name,"build.bin"}};
    for (const auto& label:labels) {
        const auto address=targets.get(label.symbol), size=std::strlen(label.value)+1;
        if (address<image.base || !dst::mapped(image,address-image.base,size,PF_R)
            || std::memcmp(reinterpret_cast<const void*>(address),label.value,size)!=0) return false;
    }
    const auto guard=targets.get(Symbol::manager_slot);
    if (guard<image.base || !dst::mapped(image,guard-image.base,sizeof(Address),PF_R|PF_W)
        || read<Address>(guard)!=0) {
        std::fprintf(stderr,"[fl_server_patch] animation-cache-v1 skipped: startup loading required\n");
        return false;
    }
    FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] matched animation-cache-v1: loader=%p extractor=%p\n",
                 reinterpret_cast<void*>(targets.get(Symbol::load_file)),reinterpret_cast<void*>(targets.get(Symbol::extract)));
    return true;
}

using native_patch::near_page;
using native_patch::Patch;
using native_patch::prepare;
using native_patch::restore;

bool install(const dst::Image& image, const Targets& targets,
             bool cache_enabled, bool buffer_fill_enabled)
{
    constexpr std::size_t stride=448, relay_count=3, patch_count=7;
    const auto system_page=sysconf(_SC_PAGESIZE);
    if (system_page<static_cast<long>(stride*relay_count)) return false;
    const auto page_size=static_cast<std::size_t>(system_page), entry=targets.get(Symbol::load_file);
    auto* relays=near_page(entry,page_size);
    if (!relays) return false;
    const Address callbacks[]={reinterpret_cast<Address>(&animation_cache::open_archive),
                               reinterpret_cast<Address>(&animation_cache::extract),
                               reinterpret_cast<Address>(&animation_cache::close_archive)};
    for (std::size_t i=0;i<relay_count;++i) {
        // Full load_file profile proves r14 retains the filename from rcx
        // through open_site. Set our third argument only after saving rdx.
        constexpr unsigned char filename_argument[]={0x4c,0x89,0xf2}; // mov rdx,r14
        if (native_patch::preserving_relay(relays+i*stride,callbacks[i],
                i==0 ? filename_argument:nullptr,i==0 ? sizeof(filename_argument):0)>stride) {
            munmap(relays,page_size); return false;
        }
    }
    const auto base=reinterpret_cast<Address>(relays);
    Patch patches[patch_count]{};
    bool ready=prepare(patches[0],entry+profile::open_site,targets.get(Symbol::open_archive),base);
    std::size_t next=1;
    for (const auto site:profile::extract_sites)
        ready=prepare(patches[next++],entry+site,targets.get(Symbol::extract),base+stride) && ready;
    for (const auto site:profile::close_sites)
        ready=prepare(patches[next++],entry+site,targets.get(Symbol::close_archive),base+2*stride) && ready;
    if (!ready || next!=patch_count) { munmap(relays,page_size); return false; }
    Address pages[patch_count*2]{};
    std::size_t count=0;
    for (const auto& patch:patches) {
        const auto first=patch.address-patch.address%page_size;
        const auto last=(patch.address+4)-(patch.address+4)%page_size;
        for (auto page=first;;page+=page_size) {
            if (page<image.base || !dst::mapped(image,page-image.base,page_size,PF_R|PF_X,PF_W)) {
                munmap(relays,page_size); return false;
            }
            bool seen=false;
            for (std::size_t j=0;j<count;++j) if (pages[j]==page) seen=true;
            if (!seen) pages[count++]=page;
            if (page==last) break;
        }
    }
    __builtin___clear_cache(reinterpret_cast<char*>(relays),reinterpret_cast<char*>(relays+stride*relay_count));
    if (mprotect(relays,page_size,PROT_READ|PROT_EXEC)!=0) { munmap(relays,page_size); return false; }
    animation_cache::Native api{};
    api.open_archive=reinterpret_cast<decltype(api.open_archive)>(targets.get(Symbol::open_archive));
    api.close_archive=reinterpret_cast<decltype(api.close_archive)>(targets.get(Symbol::close_archive));
    api.extract=reinterpret_cast<decltype(api.extract)>(targets.get(Symbol::extract));
    api.locate=reinterpret_cast<decltype(api.locate)>(targets.get(Symbol::locate_member));
    api.info=reinterpret_cast<decltype(api.info)>(targets.get(Symbol::member_info));
    api.open_member=reinterpret_cast<decltype(api.open_member)>(targets.get(Symbol::open_member));
    api.read_member=reinterpret_cast<decltype(api.read_member)>(targets.get(Symbol::read_member));
    api.close_member=reinterpret_cast<decltype(api.close_member)>(targets.get(Symbol::close_member));
    api.grow=reinterpret_cast<decltype(api.grow)>(targets.get(Symbol::grow));
    if (!animation_cache::configure(api,cache_enabled,buffer_fill_enabled)) {
        munmap(relays,page_size); return false;
    }
    for (std::size_t i=0;i<count;++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]),page_size,PROT_READ|PROT_WRITE|PROT_EXEC)!=0) {
            restore(pages,i,page_size); animation_cache::cancel_configuration(); munmap(relays,page_size); return false;
        }
    }
    for (const auto& patch:patches) {
        if (std::memcmp(reinterpret_cast<void*>(patch.address),patch.before,5)!=0) {
            restore(pages,count,page_size); animation_cache::cancel_configuration(); munmap(relays,page_size); return false;
        }
    }
    for (const auto& patch:patches) {
        std::memcpy(reinterpret_cast<void*>(patch.address),patch.after,5);
        __builtin___clear_cache(reinterpret_cast<char*>(patch.address),reinterpret_cast<char*>(patch.address+5));
    }
    restore(pages,count,page_size);
    return true;
}
} // namespace

void install_animation_cache(const dst::Image& image, const Config& config)
{
    const bool animation_storage=config.animation_decompression_cache
        || config.resource_buffer_fill || startup_resources::fast_enabled();
    if (!animation_storage && !config.animation_parsed_snapshot) {
        FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] animation/resource-buffer disabled by feature switches\n");
        return;
    }
    Targets targets{};
    if (!locate(image,targets)) {
        std::fprintf(stderr,"[fl_server_patch] animation-cache-v1 skipped: required signatures/layout/startup state unavailable\n"); return;
    }
    if (!animation_storage) {
        (void)animation_snapshot::install(image,config,targets.get(Symbol::load_file),targets.get(Symbol::grow));
        FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] animation data cache disabled; "
                     "shared animation memory/snapshot features remain independent\n");
        return;
    }
    if (install(image,targets,config.animation_decompression_cache,
                config.resource_buffer_fill))
        fl_server_patch::log_install("[fl_server_patch] installed animation/resource-buffer: cache=%s fill=%s fast_decompression=%s; "
                     "native parsing retained\n",
                     config.animation_decompression_cache ? "true" : "false",
                     config.resource_buffer_fill ? "true" : "false",
                     startup_resources::fast_enabled() ? "true" : "false");
    else
        std::fprintf(stderr,"[fl_server_patch] animation/resource-buffer skipped: "
                     "installation failed before changing code\n");
    // Snapshot chains the current anim extraction target, including the cache
    // relay above. Installing it first would make cache patch validation fail.
    if (config.animation_parsed_snapshot)
        (void)animation_snapshot::install(image,config,targets.get(Symbol::load_file),targets.get(Symbol::grow));
}
} // namespace fl_server_patch
