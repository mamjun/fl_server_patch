#include "patch_locator.hpp"
#include "diagnostics.hpp"
#include "startup_resources.hpp"
#include "startup_resource_profile.hpp"
#include "animation_cache_detail.hpp"
#include "native_call_relay.hpp"
#include <array>
#include <atomic>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <limits>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch::startup_resources {
namespace {
namespace profile=startup_resource_profile;
using Symbol=profile::Symbol;
using Address=std::uintptr_t;
using Values=std::array<Address,static_cast<std::size_t>(Symbol::count)>;
Values fast_targets{},texture_targets{};
bool texture_ready=false,fast_ready=false;
#if FL_SERVER_PATCH_DIAGNOSTICS
std::atomic<unsigned long long> texture_skips{0};
#endif
std::atomic<unsigned long long> fast_hits{0},fast_failures{0};
template<class T> T read(const void* p,std::size_t off=0)
{ T v; std::memcpy(&v,static_cast<const unsigned char*>(p)+off,sizeof(v)); return v; }
Address get(const Values& values,Symbol s) { return values[static_cast<std::size_t>(s)]; }
bool shape(const dst::Image& image,Address at,const profile::Pattern& p)
{
    return dst::locator::matches(image, at, dst::locator::prepare(p.bytes, p.size));
}
bool locate(const dst::Image& image,unsigned group,Values& values)
{
    if (!image.headers) return false;
    for (const auto& p:profile::patterns) {
        if (!(p.group&group) || !p.root) continue;
        const auto found=dst::locator::unique(image,dst::locator::prepare(p.bytes,p.size));
        if (!found) { std::fprintf(stderr,"[fl_server_patch] startup-resources skipped: missing/ambiguous %s\n",p.name); return false; }
        values[static_cast<std::size_t>(p.symbol)]=found;
    }
    constexpr auto count=sizeof(profile::patterns)/sizeof(profile::patterns[0]);
    bool checked[count]{};
    std::size_t remaining=0;
    for (const auto& p:profile::patterns) if (p.group&group) ++remaining;
    while (remaining) {
        bool progress=false;
        for (std::size_t i=0;i<count;++i) {
            const auto& p=profile::patterns[i];
            const auto at=get(values,p.symbol);
            if (!(p.group&group) || checked[i] || !at) continue;
            if (!shape(image,at,p)) return false;
            for (std::size_t j=0;j<p.ref_count;++j) {
                const auto& r=p.refs[j];
                const auto* instruction=reinterpret_cast<const void*>(at+r.at);
                const std::int64_t delta=r.width==1 ? read<std::int8_t>(instruction,r.off) : read<std::int32_t>(instruction,r.off);
                const auto target=static_cast<Address>(static_cast<std::int64_t>(at+r.at+r.size)+delta);
                auto& bound=values[static_cast<std::size_t>(r.target)];
                if (target<image.base || !dst::mapped(image,target-image.base,1,r.code ? PF_R|PF_X : PF_R,r.code ? PF_W : 0)
                    || (bound && bound!=target)) return false;
                bound=target;
            }
            checked[i]=true; --remaining; progress=true;
        }
        if (!progress) return false;
    }
    return true;
}

struct Decompressor;
struct DeflateApi {
    Decompressor* (*allocate)();
    void (*release)(Decompressor*);
    int (*decode)(Decompressor*,const void*,std::size_t,void*,std::size_t,std::size_t*,std::size_t*);
} deflate{};

bool load_deflate()
{
    void* library=dlopen("libdeflate.so.0",RTLD_NOW|RTLD_LOCAL);
    if (!library) {
        std::fprintf(stderr,"[fl_server_patch] resource-fast-decompression skipped: libdeflate.so.0 unavailable\n"); return false;
    }
#define RESOLVE(field,name) deflate.field=reinterpret_cast<decltype(deflate.field)>(dlsym(library,name))
    RESOLVE(allocate,"libdeflate_alloc_decompressor"); RESOLVE(release,"libdeflate_free_decompressor");
    RESOLVE(decode,"libdeflate_deflate_decompress_ex");
#undef RESOLVE
    if (!deflate.allocate || !deflate.release || !deflate.decode) {
        deflate={}; dlclose(library);
        std::fprintf(stderr,"[fl_server_patch] resource-fast-decompression skipped: libdeflate API unavailable\n"); return false;
    }
    // Keep the library reference until OS exit, including late resource loads.
    return true;
}

std::uint32_t skip_texture(void*,const char*,animation_cache::Buffer* output)
{
    output->end=output->begin;
    FL_PATCH_DEBUG_ONLY(texture_skips.fetch_add(1,std::memory_order_relaxed));
    return 1;
}

int finish_font_texture(std::int32_t* handle)
{
    // This is the handle the matched nullrenderer would have stored on success.
    *handle=-1;
    FL_PATCH_DEBUG_ONLY(texture_skips.fetch_add(1,std::memory_order_relaxed));
    // The replaced ZIP locate call uses nonzero to go straight to archive cleanup.
    return 1;
}

bool relative(Address site,Address target,std::int32_t& delta)
{
    const auto d=static_cast<std::int64_t>(target)-static_cast<std::int64_t>(site+5);
    if (d<INT32_MIN || d>INT32_MAX) return false;
    delta=static_cast<std::int32_t>(d); return true;
}
void* relay_page(Address site,std::size_t page_size)
{
    const auto base=site-site%page_size;
    for (Address i=1;i<=64;++i) {
        const auto distance=i*16*1024*1024;
        for (unsigned side=0;side<2;++side) {
            if ((!side && base>std::numeric_limits<Address>::max()-distance) || (side && base<distance+page_size)) continue;
            auto hint=side ? base-distance : base+distance;
            hint-=hint%page_size;
            void* memory=mmap(reinterpret_cast<void*>(hint),page_size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
            if (memory==MAP_FAILED) continue;
            std::int32_t delta;
            if (relative(site,reinterpret_cast<Address>(memory),delta)) return memory;
            munmap(memory,page_size);
        }
    }
    return nullptr;
}
void restore_pages(const Address* pages,std::size_t count,std::size_t size)
{
    for (std::size_t i=0;i<count;++i) if (mprotect(reinterpret_cast<void*>(pages[i]),size,PROT_READ|PROT_EXEC)!=0) {
        std::fprintf(stderr,"[fl_server_patch] texture-skip cannot restore executable protection; aborting startup\n");
        _exit(EXIT_FAILURE);
    }
}
}

void prepare(const dst::Image& image,const Config& config)
{
    if (config.resource_fast_decompression) {
        fast_ready=locate(image,1,fast_targets) && load_deflate();
        FL_PATCH_STATUS_LOG(fast_ready, stderr,"[fl_server_patch] resource-fast-decompression %s: native memory archive graph\n",fast_ready ? "prepared" : "skipped");
    }
    if (!config.skip_unused_texture_decompression) return;
    texture_ready=locate(image,2,texture_targets);
    if (texture_ready) {
        // The function is tiny and duplicated elsewhere; bind it via both callers,
        // never scan for a bare `return -1` signature.
        constexpr unsigned char stub[]={0xf3,0x0f,0x1e,0xfa,0xb8,0xff,0xff,0xff,0xff,0xc3};
        texture_ready=std::memcmp(reinterpret_cast<void*>(get(texture_targets,Symbol::texture_sink)),stub,sizeof(stub))==0;
        bool startup=false;
        for (const auto& p:profile::patterns) if (p.symbol==Symbol::server_mode && p.ref_count) {
            const auto slot=get(texture_targets,p.refs[0].target);
            startup=slot>=image.base && dst::mapped(image,slot-image.base,sizeof(Address),PF_R|PF_W)
                && read<Address>(reinterpret_cast<void*>(slot))==0;
        }
        texture_ready=texture_ready && startup;
    }
    FL_PATCH_STATUS_LOG(texture_ready, stderr,"[fl_server_patch] texture-skip %s: nullrenderer consumer and texture call sites\n",texture_ready ? "prepared" : "skipped");
}

bool fast_enabled() { return fast_ready; }

Decode decode(const void* source,std::size_t source_size,void* archive,const void* info,void* output,std::size_t output_size)
{
    if (!fast_ready || !source || !archive || !info || (output_size && !output) || output_size>INT_MAX) return Decode::unavailable;
    const auto method=read<std::uint64_t>(info,24),flags=read<std::uint64_t>(info,16);
    const auto packed=read<std::uint64_t>(info,48),unpacked=read<std::uint64_t>(info,56);
    if (method!=8 || (flags&~std::uint64_t{0x80e}) || unpacked!=output_size || packed>source_size) return Decode::unavailable;
    if (read<Address>(archive,0)!=get(fast_targets,Symbol::memory_open)
        || read<Address>(archive,0x10)!=get(fast_targets,Symbol::memory_read)
        || read<Address>(archive,0x28)!=get(fast_targets,Symbol::memory_seek)) return Decode::unavailable;
    const void* stream=read<void*>(archive,0x48);
    const void* state=read<void*>(archive,0x128);
    if (!stream || !state || read<const void*>(stream)!=source || read<std::uint64_t>(stream,16)!=source_size
        || read<std::uint64_t>(state,0x110)!=8 || read<std::uint32_t>(state,0x120)!=0
        || read<std::uint32_t>(state,0x10)!=0 || read<std::uint64_t>(state,0x30)!=0
        || read<std::uint64_t>(state,0xb0)!=packed || read<std::uint64_t>(state,0xb8)!=unpacked) return Decode::unavailable;
    const auto prefix=read<std::uint64_t>(archive,0x60),local=read<std::uint64_t>(archive,0x120);
    if (prefix>source_size || local>source_size-prefix || source_size-prefix-local<30) return Decode::unavailable;
    const auto header=prefix+local;
    const auto* bytes=static_cast<const unsigned char*>(source);
    if (read<std::uint32_t>(bytes,header)!=0x04034b50 || read<std::uint16_t>(bytes,header+6)!=flags
        || read<std::uint16_t>(bytes,header+8)!=8) return Decode::unavailable;
    const auto name=read<std::uint16_t>(bytes,header+26),extra=read<std::uint16_t>(bytes,header+28);
    const std::size_t overhead=30+static_cast<std::size_t>(name)+extra;
    if (overhead>source_size-header) return Decode::unavailable;
    const auto offset=header+overhead;
    if (packed>source_size-offset || read<std::uint64_t>(state,0x118)!=prefix
        || read<std::uint64_t>(state,0x78)!=offset-prefix) return Decode::unavailable;
    if (!(flags&8) && (read<std::uint32_t>(bytes,header+18)!=packed
        || read<std::uint32_t>(bytes,header+22)!=unpacked)) return Decode::unavailable;
    const auto out=reinterpret_cast<Address>(output),in=reinterpret_cast<Address>(source);
    if (source_size>std::numeric_limits<Address>::max()-in || output_size>std::numeric_limits<Address>::max()-out
        || (output_size && out<in+source_size && in<out+output_size)) return Decode::unavailable;
    auto* decoder=deflate.allocate();
    if (!decoder) return Decode::unavailable;
    std::size_t consumed=0,produced=0;
    unsigned char empty=0;
    void* destination=output_size ? output : &empty;
    const int result=deflate.decode(decoder,bytes+offset,static_cast<std::size_t>(packed),destination,output_size,&consumed,&produced);
    deflate.release(decoder);
    if (result==0 && consumed==packed && produced==unpacked) {
        fast_hits.fetch_add(1,std::memory_order_relaxed); return Decode::complete;
    }
    fast_failures.fetch_add(1,std::memory_order_relaxed);
    return Decode::failed;
}

void install_texture_skip(const dst::Image& image)
{
    if (!texture_ready) return;
    constexpr std::size_t patch_count=3,relay_stride=448;
    const Address sites[]={get(texture_targets,Symbol::load_file)+0x240b,
                           get(texture_targets,Symbol::load_dynamic)+0x2e7,
                           get(texture_targets,Symbol::load_font)+0x1ce};
    const Address expected[]={get(texture_targets,Symbol::extract),get(texture_targets,Symbol::extract),
                              get(texture_targets,Symbol::locate_member)};
    const auto page_value=sysconf(_SC_PAGESIZE);
    if (page_value<static_cast<long>(relay_stride*2)) return;
    const auto page_size=static_cast<std::size_t>(page_value);
    auto* relay=static_cast<unsigned char*>(relay_page(sites[0],page_size));
    if (!relay) { std::fprintf(stderr,"[fl_server_patch] texture-skip skipped: relay allocation\n"); return; }
    // At the font.tex locate site RBP owns the font; the native success path
    // stores the sink result at [rbp+0x70]. The font.fnt read is already complete.
    constexpr unsigned char font_handle_arg[]={0x48,0x8d,0x7d,0x70}; // lea rdi,[rbp+0x70]
    const auto texture_size=native_patch::preserving_relay(relay,reinterpret_cast<Address>(&skip_texture));
    const auto font_size=native_patch::preserving_relay(relay+relay_stride,reinterpret_cast<Address>(&finish_font_texture),
                                                        font_handle_arg,sizeof(font_handle_arg));
    bool valid=texture_size<=relay_stride && font_size<=relay_stride;
    const std::size_t relay_offsets[]={0,0,relay_stride};
    struct Patch { unsigned char before[5],after[5]; } patches[patch_count]{};
    Address pages[patch_count*2]{}; std::size_t count=0;
    for (std::size_t i=0;i<patch_count && valid;++i) {
        std::memcpy(patches[i].before,reinterpret_cast<void*>(sites[i]),5);
        const auto target=static_cast<Address>(static_cast<std::int64_t>(sites[i]+5)+read<std::int32_t>(patches[i].before,1));
        std::int32_t delta;
        valid=patches[i].before[0]==0xe8 && target==expected[i]
            && relative(sites[i],reinterpret_cast<Address>(relay+relay_offsets[i]),delta);
        if (!valid) break;
        patches[i].after[0]=0xe8; std::memcpy(patches[i].after+1,&delta,4);
        const auto first=sites[i]-sites[i]%page_size,last=(sites[i]+4)-(sites[i]+4)%page_size;
        for (auto page=first;;page+=page_size) {
            if (page<image.base || !dst::mapped(image,page-image.base,page_size,PF_R|PF_X,PF_W)) { valid=false; break; }
            bool seen=false; for (std::size_t j=0;j<count;++j) if (pages[j]==page) seen=true;
            if (!seen) pages[count++]=page;
            if (page==last) break;
        }
    }
    __builtin___clear_cache(reinterpret_cast<char*>(relay),reinterpret_cast<char*>(relay+relay_stride*2));
    if (!valid || mprotect(relay,page_size,PROT_READ|PROT_EXEC)!=0) {
        munmap(relay,page_size); std::fprintf(stderr,"[fl_server_patch] texture-skip skipped: call/relay verification\n"); return;
    }
    for (std::size_t i=0;i<count;++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]),page_size,PROT_READ|PROT_WRITE|PROT_EXEC)!=0) {
            restore_pages(pages,i,page_size); munmap(relay,page_size);
            std::fprintf(stderr,"[fl_server_patch] texture-skip skipped: writable pages unavailable\n"); return;
        }
    }
    for (std::size_t i=0;i<patch_count;++i) if (std::memcmp(reinterpret_cast<void*>(sites[i]),patches[i].before,5)!=0) {
        restore_pages(pages,count,page_size); munmap(relay,page_size);
        std::fprintf(stderr,"[fl_server_patch] texture-skip skipped: concurrent call modification\n"); return;
    }
    for (std::size_t i=0;i<patch_count;++i) {
        std::memcpy(reinterpret_cast<void*>(sites[i]),patches[i].after,5);
        __builtin___clear_cache(reinterpret_cast<char*>(sites[i]),reinterpret_cast<char*>(sites[i]+5));
    }
    restore_pages(pages,count,page_size);
    fl_server_patch::log_install("[fl_server_patch] installed texture-skip: static/dynamic/font pixels; native nullrenderer handles and font metrics retained\n");
}

__attribute__((destructor)) static void report()
{
    if (texture_ready || fast_ready)
        FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] startup-resource totals: texture_skips=%llu fast_decodes=%llu fast_fallbacks=%llu\n",
                     texture_skips.load(),fast_hits.load(),fast_failures.load());
}
}
