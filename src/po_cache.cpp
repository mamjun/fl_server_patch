#include "patch_locator.hpp"
#include "diagnostics.hpp"
#include "po_cache.hpp"
#include "cache_coordinator.hpp"
#include "po_cache_source.hpp"
#include "po_cache_storage.hpp"
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace fl_server_patch::po_cache {
namespace {
using namespace find_by_detail;
constexpr int globals=-10002, upvalue=-10003;
bool enabled=false;
struct Api {
    void (*settop)(State*,int);
    int (*checkstack)(State*,int);
    int (*type)(State*,int);
    void (*pushnil)(State*);
    void (*pushstring)(State*,const char*);
    void (*pushlstring)(State*,const char*,std::size_t);
    const char* (*tolstring)(State*,int,std::size_t*);
    void (*pushvalue)(State*,int);
    void (*pushcclosure)(State*,CFunction,int);
    void* (*newuserdata)(State*,std::size_t);
    void* (*touserdata)(State*,int);
    void (*getfield)(State*,int,const char*);
    void (*call)(State*,int,int);
    int (*pcall)(State*,int,int,int);
    int (*error)(State*);
    void (*createtable)(State*,int,int);
    void (*rawset)(State*,int);
    int (*next)(State*,int);
} lua{};

template<std::size_t N,std::size_t R>
bool shape(const dst::Image& image, Address at,const std::int16_t (&bytes)[N],const po_source::Reference (&refs)[R])
{
    const auto& pattern=dst::locator::prepare(bytes);
    if (!dst::locator::matches(image,at,pattern)) return false;
    for (const auto& ref:refs) {
        Address target=0;
        if (!dst::locator::reference(image,at,pattern,{ref.at+ref.displacement,ref.at+ref.size},target)) return false;
    }
    return true;
}

struct Result { storage::View view; bool active; };
int push_result(State* state)
{
    auto* result=static_cast<Result*>(lua.touserdata(state,upvalue));
    if (!result || !result->active) { lua.pushnil(state); return 1; }
    result->active=false; // One-shot, including escaped/debug-obtained closure.
    lua.createtable(state,0,static_cast<int>(result->view.count));
    const auto* cursor=result->view.data;
    for (std::uint32_t i=0;i<result->view.count;++i) {
        std::uint64_t key_size,value_size;
        std::memcpy(&key_size,cursor,8); std::memcpy(&value_size,cursor+8,8); cursor+=16;
        lua.pushlstring(state,reinterpret_cast<const char*>(cursor),key_size); cursor+=key_size;
        lua.pushlstring(state,reinterpret_cast<const char*>(cursor),value_size); cursor+=value_size;
        lua.rawset(state,-3);
    }
    return 1;
}

int get(State* state)
{
    if (lua.type(state,1)!=4 || !lua.checkstack(state,5)) {
        lua.pushnil(state); return 1;
    }
    std::size_t path_size=0;
    const char* path=lua.tolstring(state,1,&path_size);
    if (std::strlen(path)!=path_size) {
        lua.pushnil(state); return 1;
    }
    // Build the protected callback before acquiring a pinned mapping.
    auto* result=::new(lua.newuserdata(state,sizeof(Result))) Result{};
    lua.pushvalue(state,-1);
    lua.pushcclosure(state,&push_result,1);
    storage::Ticket ticket{};
    const bool available=storage::lookup(path,ticket,result->view);
    if (!result->view.owner) {
        lua.pushnil(state);
        if (!available || !cache_coordinator::is_manager()) return 1;
        lua.pushlstring(state,reinterpret_cast<const char*>(&ticket),sizeof(ticket));
        return 2;
    }
    result->active=true;
    const int status=lua.pcall(state,0,1,0);
    result->active=false;
    storage::release(result->view);
    if (status) return lua.error(state);
    return 1;
}
struct Serialization { unsigned char* bytes; std::size_t size; std::uint32_t count; bool complete, active; };
int serialize(State* state)
{
    auto* result=static_cast<Serialization*>(lua.touserdata(state,upvalue));
    if (!result || !result->active || lua.type(state,1)!=5) return 0;
    result->active=false;
    if (!lua.checkstack(state,3)) return 0;
    lua.pushnil(state);
    while (lua.next(state,1)) {
        if (lua.type(state,-2)!=4 || lua.type(state,-1)!=4 || result->count==INT_MAX) return 0;
        std::size_t key_size,value_size;
        (void)lua.tolstring(state,-2,&key_size); (void)lua.tolstring(state,-1,&value_size);
        if (key_size>SIZE_MAX-16 || value_size>SIZE_MAX-16-key_size
            || result->size>SIZE_MAX-16-key_size-value_size) return 0;
        result->size+=16+key_size+value_size; ++result->count;
        lua.settop(state,-2);
    }
    result->bytes=static_cast<unsigned char*>(std::malloc(result->size ? result->size : 1));
    if (!result->bytes) return 0;
    // Raw traversal of this string-only table cannot invoke user code. No
    // result strings or tables are allocated while copying the second pass.
    auto* cursor=result->bytes;
    lua.pushnil(state);
    while (lua.next(state,1)) {
        std::size_t key_size,value_size;
        const char* key=lua.tolstring(state,-2,&key_size);
        const char* value=lua.tolstring(state,-1,&value_size);
        const std::uint64_t k=key_size,v=value_size;
        std::memcpy(cursor,&k,8); std::memcpy(cursor+8,&v,8); cursor+=16;
        std::memcpy(cursor,key,key_size); cursor+=key_size;
        std::memcpy(cursor,value,value_size); cursor+=value_size;
        lua.settop(state,-2);
    }
    result->complete=true;
    return 0;
}
int put(State* state)
{
    if (!cache_coordinator::is_manager() || lua.type(state,1)!=4
        || lua.type(state,2)!=5 || !lua.checkstack(state,4)) return 0;
    std::size_t size;
    const char* bytes=lua.tolstring(state,1,&size);
    if (size!=sizeof(storage::Ticket)) return 0;
    storage::Ticket ticket; std::memcpy(&ticket,bytes,sizeof(ticket));
    auto* result=::new(lua.newuserdata(state,sizeof(Serialization))) Serialization{};
    lua.pushvalue(state,-1);
    lua.pushcclosure(state,&serialize,1);
    lua.pushvalue(state,2);
    result->active=true;
    const int status=lua.pcall(state,1,0,0);
    result->active=false;
    if (status==0 && result->complete)
        (void)storage::publish(ticket,result->bytes,result->size,result->count);
    std::free(result->bytes); result->bytes=nullptr;
    return 0;
}

int bootstrap(State* state)
{
    lua.getfield(state,globals,"loadstring");
    lua.pushstring(state,po_source::bootstrap);
    lua.pushstring(state,"@fl_server_patch/po_cache.lua");
    lua.call(state,2,2);
    if (lua.type(state,-2)!=6) return lua.error(state);
    lua.settop(state,-2);
    lua.pushcclosure(state,&get,0);
    lua.pushcclosure(state,&put,0);
    lua.call(state,2,1);
    return 1;
}
}

bool configure(const dst::Image& image,const find_by_detail::Targets& targets)
{
    if (!shape(image,targets.get(Symbol::ref_41fec0),po_source::tolstring_bytes,po_source::tolstring_refs)
        || !shape(image,targets.get(Symbol::ref_420120),po_source::pushlstring_bytes,po_source::pushlstring_refs)) {
        std::fprintf(stderr,"[fl_server_patch] po-cache-v1 skipped: Lua string API shape mismatch\n"); return false;
    }
    const auto call_target=[](Address at) {
        return static_cast<Address>(static_cast<std::int64_t>(at+5)+read<std::int32_t>(at,1));
    };
    const auto string_read=targets.get(Symbol::ref_41fec0), string_push=targets.get(Symbol::ref_420120);
    if (call_target(string_read+0x11)!=targets.get(Symbol::ref_41f6c0)
        || call_target(string_read+0x69)!=targets.get(Symbol::ref_41f6c0)
        || call_target(string_read+0x7b)!=targets.get(Symbol::ref_4255c0)
        || call_target(string_push+0x2b)!=targets.get(Symbol::ref_4296c0)
        || call_target(string_push+0x59)!=targets.get(Symbol::ref_4255c0)) {
        std::fprintf(stderr,"[fl_server_patch] po-cache-v1 skipped: Lua string API references changed\n"); return false;
    }
    // These API entries are already resolved by the Sim reference graph.
    constexpr Symbol table_api[]={Symbol::ref_420590,Symbol::ref_420790,Symbol::ref_420d50};
    for (const auto symbol : table_api) {
        const auto at=targets.get(symbol);
        if (at<image.base || !dst::mapped(image,at-image.base,4,PF_R|PF_X,PF_W)
            || read<std::uint32_t>(at)!=0xfa1e0ff3U) return false;
    }
#define BIND(field,symbol) lua.field=reinterpret_cast<decltype(lua.field)>(targets.get(Symbol::symbol))
    BIND(settop,lua_settop);
    BIND(checkstack,lua_checkstack); BIND(type,lua_type);
    BIND(pushnil,lua_pushnil); BIND(pushstring,lua_pushstring);
    BIND(pushlstring,ref_420120); BIND(tolstring,ref_41fec0); BIND(pushvalue,lua_pushvalue);
    BIND(pushcclosure,lua_pushcclosure); BIND(newuserdata,ref_420e30); BIND(touserdata,lua_touserdata);
    BIND(getfield,lua_getfield); BIND(call,lua_call); BIND(pcall,lua_pcall); BIND(error,lua_error);
    BIND(createtable,ref_420590); BIND(rawset,ref_420790); BIND(next,ref_420d50);
#undef BIND
    enabled=true;
    return true;
}

find_by_detail::CFunction patch_builder()
{
    return enabled ? &bootstrap : nullptr;
}
}
