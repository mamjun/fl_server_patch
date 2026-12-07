#include "patch_locator.hpp"
#include "diagnostics.hpp"
#include "native_path_cache.hpp"
#include "native_path_cache_profile.hpp"
#include "resource_path_index.hpp"
#include "cache_coordinator.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch::native_path_cache {
namespace {
using Address=std::uintptr_t;
using resource_path_index::View;
using OpenExists=void* (*)(const char*,int,const void*);
using OpenLoad=void* (*)(const char*,int);
OpenExists original_exists=nullptr;
OpenLoad original_load=nullptr;
int (*original_status)(void*)=nullptr;
void (*original_close)(void*)=nullptr;
bool prepared=false, installed=false, shared=false, active=false, blocked=false;
thread_local bool owner_thread=false;
pid_t owner_process=0;
char token[48]{};
std::uint64_t exists_hits=0, load_misses_saved=0, queries=0;
thread_local bool inside=false;
struct Sentinel { std::uint32_t unused, status; } found{0,3}, missing{0,6};
static_assert(offsetof(Sentinel,status)==4);
struct Site { Address at=0, target=0; unsigned char original[5]{}; } sites[5];

template<class T> T read(Address at) { T value; std::memcpy(&value,reinterpret_cast<void*>(at),sizeof(value)); return value; }
Address call_target(Address at) { return at+5+static_cast<std::int64_t>(read<std::int32_t>(at+1)); }
bool code(const dst::Image& image,Address at,std::size_t size=4)
{
    return at>=image.base && dst::mapped(image,at-image.base,size,PF_R|PF_X,PF_W);
}
bool on_owner()
{
    // Only the installing thread has this TLS flag. The PID check rejects a
    // fork child even when it inherits the installing thread's TLS state.
    return owner_thread && owner_process==getpid();
}
View current_token() { return {token,std::strlen(token)}; }

// Only fixed installation resources. No saves, generated configs, arbitrary
// absolute paths, or parent traversal beyond the game's explicit ../mods root.
bool stable_path(const char* path)
{
    if (!path) return false;
    const char* relative=path;
    if (!std::strncmp(relative,"../mods/",8)) relative+=8;
    else if (!std::strncmp(relative,"mods/",5)) relative+=5;
    else if (std::strncmp(relative,"scripts/",8) && std::strncmp(relative,"scriptlibs/",11)
        && std::strncmp(relative,"anim/",5) && std::strncmp(relative,"images/",7)
        && std::strncmp(relative,"sound/",6) && std::strncmp(relative,"fonts/",6)) return false;
    if (!*relative || *relative=='/' || std::strchr(relative,'\\') || std::strstr(relative,"../")) return false;
    const auto* ext=std::strrchr(relative,'.');
    if (!ext) return false;
    constexpr const char* extensions[]={".lua",".zip",".xml",".tex",".bin",".fev",".fsb",".ttf",".otf",".po"};
    for (const auto* allowed:extensions) if (!std::strcmp(ext,allowed)) return true;
    return false;
}

void* query(const char* path,int mode,const void* filter,bool existence)
{
    // No lock, mapped pointer, or owning C++ object crosses a native callback.
    // Other threads and reentrant resource callbacks retain the original path.
    if (!on_owner() || !active || inside || mode!=0 || (existence && !filter) || !stable_path(path))
        return existence ? original_exists(path,mode,filter) : original_load(path,mode);
    char key[4096];
    const auto length=std::strlen(path);
    if (length>sizeof(key)-5) return existence ? original_exists(path,mode,filter) : original_load(path,mode);
    key[0]=existence ? 'E':'L';
    // exists_core consumes precisely this 32-bit backend filter; not its address.
    const auto filter_value=existence ? read<std::uint32_t>(reinterpret_cast<Address>(filter)) : 0;
    std::memcpy(key+1,&filter_value,4); std::memcpy(key+5,path,length);
    const View k{key,length+5};
    const auto cached=resource_path_index::lookup(current_token(),k);
    const char status=cached.size==1 ? *cached.data : 0;
    ++queries;
    if (existence && (status=='3' || status=='6')) {
        ++exists_hits; return status=='3' ? &found:&missing;
    }
    if (!existence && status=='6') { ++load_misses_saved; return &missing; }
    char previous[sizeof(token)]; std::memcpy(previous,token,sizeof(token));
    inside=true;
    auto* handle=existence ? original_exists(path,mode,filter) : original_load(path,mode);
    const auto result=original_status(handle);
    inside=false;
    if (result==6 || (existence && result==3)) {
        const char value=static_cast<char>('0'+result);
        // A reset during native execution cannot record into the next session.
        resource_path_index::record({previous,std::strlen(previous)},k,{&value,1});
    }
    return handle;
}
void* open_exists(const char* path,int mode,const void* filter) { return query(path,mode,filter,true); }
void* open_load(const char* path,int mode) { return query(path,mode,nullptr,false); }
void close_resource(void* handle)
{
    if (handle!=&found && handle!=&missing) original_close(handle);
}
void log_skip(const char* reason)
{
    std::fprintf(stderr,"[fl_server_patch] native-path-cache-v1 skipped: %s\n",reason);
}
bool displacement(Address site,Address target,std::int32_t& delta)
{
    const auto value=static_cast<std::int64_t>(target)-static_cast<std::int64_t>(site+5);
    if (value<std::numeric_limits<std::int32_t>::min() || value>std::numeric_limits<std::int32_t>::max()) return false;
    delta=static_cast<std::int32_t>(value); return true;
}
}

void prepare(const dst::Image& image,const Config& config)
{
    if (!config.path_lookup_cache && !config.shared_resource_path_cache) return;
    shared=config.shared_resource_path_cache;
    if (shared && !cache_coordinator::enabled()) { log_skip("shared coordination unavailable"); return; }
    std::vector<dst::locator::Node> nodes;
    nodes.reserve(profile::function_count);
    for (std::size_t i = 0; i < profile::function_count; ++i) {
        const auto& function = profile::functions[i];
        dst::locator::Node node{&dst::locator::prepare(function.shape.bytes, function.shape.size), {},
            i == profile::exists_index || i == profile::load_index};
        for (std::size_t j = 0; j < function.count; ++j) {
            const auto& ref = function.refs[j];
            node.refs.push_back({ref.displacement, ref.next, 4, ref.target,
                static_cast<ElfW(Word)>(ref.code ? PF_R | PF_X : PF_R),
                static_cast<ElfW(Word)>(ref.code ? PF_W : 0), 1});
        }
        nodes.push_back(std::move(node));
    }
    std::vector<Address> functions;
    dst::locator::Failure failure;
    if (!dst::locator::resolve(image, nodes, functions, failure)) {
        std::fprintf(stderr, "[fl_server_patch] native-path-cache skipped: %s %s at +0x%zx\n",
                     profile::functions[failure.node].shape.name, dst::locator::status_name(failure.status), failure.displacement);
        return;
    }
    const auto e=functions[profile::exists_index], l=functions[profile::load_index];
    const Address positions[]={e+0x92,e+0xa8,l+0xe8,l+0x12e,l+0x168};
    const Address targets[]={functions[profile::open_exists_index],call_target(e+0xa8),functions[profile::open_load_index],call_target(e+0xa8),call_target(e+0xa8)};
    for (std::size_t i=0;i<5;++i) {
        if (read<unsigned char>(positions[i])!=0xe8 || call_target(positions[i])!=targets[i]
            || !code(image,targets[i]) || read<std::uint32_t>(targets[i])!=0xfa1e0ff3U) {
            log_skip("open/close targets changed"); return;
        }
        sites[i].at=positions[i]; sites[i].target=targets[i];
        std::memcpy(sites[i].original,reinterpret_cast<void*>(positions[i]),5);
    }
    original_exists=reinterpret_cast<OpenExists>(targets[0]);
    original_load=reinterpret_cast<OpenLoad>(targets[2]);
    original_close=reinterpret_cast<decltype(original_close)>(targets[1]);
    original_status=reinterpret_cast<decltype(original_status)>(functions[profile::status_index]);
    owner_process=getpid(); owner_thread=true;
    prepared=true;
}

void install()
{
    if (!prepared || installed) return;
    const auto page_query=sysconf(_SC_PAGESIZE);
    if (page_query<=0) { log_skip("page size unavailable"); return; }
    const auto page=static_cast<std::size_t>(page_query);
    unsigned char* relay=nullptr;
    for (Address i=1;i<=64 && !relay;++i) for (unsigned int direction=0;direction<2 && !relay;++direction) {
        const auto aligned=sites[0].at-sites[0].at%page, distance=i*16*1024*1024;
        if ((!direction && aligned>std::numeric_limits<Address>::max()-distance)
            || (direction && aligned<distance+page)) continue;
        const auto hint=direction ? aligned-distance:aligned+distance;
        auto* memory=mmap(reinterpret_cast<void*>(hint),page,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        if (memory==MAP_FAILED) continue;
        bool ok=true; std::int32_t delta;
        for (std::size_t j=0;j<5;++j) ok=ok && displacement(sites[j].at,reinterpret_cast<Address>(memory)+j*32,delta);
        if (ok) relay=static_cast<unsigned char*>(memory); else munmap(memory,page);
    }
    if (!relay) { log_skip("near relay allocation failed"); return; }
    const Address wrappers[]={reinterpret_cast<Address>(&open_exists),reinterpret_cast<Address>(&close_resource),
        reinterpret_cast<Address>(&open_load),reinterpret_cast<Address>(&close_resource),reinterpret_cast<Address>(&close_resource)};
    Address pages[10]{}; std::size_t count=0;
    for (std::size_t i=0;i<5;++i) {
        if (std::memcmp(reinterpret_cast<void*>(sites[i].at),sites[i].original,5)) {
            munmap(relay,page); log_skip("callsite modified by another patch"); return;
        }
        const unsigned char bytes[]={0xf3,0x0f,0x1e,0xfa,0x49,0xbb,0,0,0,0,0,0,0,0,0x41,0xff,0xe3};
        std::memcpy(relay+i*32,bytes,sizeof(bytes)); std::memcpy(relay+i*32+6,&wrappers[i],8);
        for (Address at=sites[i].at-sites[i].at%page;at<=sites[i].at+4;at+=page) {
            bool seen=false; for (std::size_t j=0;j<count;++j) seen=seen || pages[j]==at;
            if (!seen) pages[count++]=at;
        }
    }
    if (mprotect(relay,page,PROT_READ|PROT_EXEC)!=0) { munmap(relay,page); log_skip("relay protection failed"); return; }
    std::size_t changed=0;
    for (;changed<count;++changed) if (mprotect(reinterpret_cast<void*>(pages[changed]),page,PROT_READ|PROT_WRITE|PROT_EXEC)!=0) break;
    if (changed!=count) {
        for (std::size_t i=0;i<changed;++i) if (mprotect(reinterpret_cast<void*>(pages[i]),page,PROT_READ|PROT_EXEC)!=0) std::abort();
        munmap(relay,page); log_skip("callsite protection failed"); return;
    }
    for (std::size_t i=0;i<5;++i) {
        std::int32_t delta=0;
        (void)displacement(sites[i].at,reinterpret_cast<Address>(relay)+i*32,delta);
        std::memcpy(reinterpret_cast<void*>(sites[i].at+1),&delta,4);
    }
    for (std::size_t i=0;i<count;++i) if (mprotect(reinterpret_cast<void*>(pages[i]),page,PROT_READ|PROT_EXEC)!=0) {
        log_skip("cannot restore code protection; aborting startup"); std::abort();
    }
    installed=true;
    fl_server_patch::log_install("[fl_server_patch] native-path-cache-v1 installed: native exists and Lua missing-file queries; shared=%s\n",shared ? "true":"false");
}
bool enabled() { return prepared; }
void suspend()
{
    if (!on_owner()) return;
    active=false;
    if (token[0]) resource_path_index::finish(current_token(),false);
    token[0]=0;
}
void begin()
{
    if (!installed || !on_owner() || blocked) return;
    suspend();
    // Exact native path + backend filter keys do not depend on package.path order.
    // Shared generation assumes the user's fixed installation/mod/mount set.
    constexpr char context[]="native-resource-status-v1";
    bool writer=false;
    const auto* value=resource_path_index::begin({context,sizeof(context)-1},writer,!shared);
    if (!value) return;
    std::snprintf(token,sizeof(token),"%s",value); active=true;
    exists_hits=load_misses_saved=queries=0;
}
void seal()
{
    if (!on_owner() || !active) return;
    if (!resource_path_index::seal(current_token())) suspend();
    FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] native-path-cache-v1 queries=%llu exists_hits=%llu lua_missing_hits=%llu active=%s\n",
        static_cast<unsigned long long>(queries),static_cast<unsigned long long>(exists_hits),
        static_cast<unsigned long long>(load_misses_saved),active ? "true":"false");
}
void reset()
{
    if (!on_owner()) return;
    suspend(); blocked=false;
}
void invalidate()
{
    if (!on_owner()) return;
    suspend(); blocked=true;
    log_skip("native lifecycle notifications unavailable for this VM");
}
}
