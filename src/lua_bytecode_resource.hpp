#pragma once
#include "file_metadata_key.hpp"
#include "find_entity_by_detail.hpp"
#include "lua_bytecode_resource_profile.hpp"
#include "rpc_locator.hpp"
#include "patch_locator.hpp"
#include <cstdio>

namespace fl_server_patch::lua_bytecode_cache::resource {
using Address = std::uintptr_t;
using find_by_detail::read;
using Pattern = animation_source_profile::Pattern;
enum class Kind { unsupported, local, archive };

// Only used for live handles carried by the two matched native Lua callers.
// No Lua API, allocation-owning C++ object, or retained handle lives here.
struct Layout {
    dst::Image image{};
    Address local_load=0, redirected_load=0, archive_load=0, archive_init=0;
    bool ready=false;

    bool match(Address at,const Pattern& pattern) const noexcept {
        const auto& shape = dst::locator::prepare(pattern.bytes, pattern.size);
        if (!dst::locator::matches(image, at, shape)) return false;
        for (std::size_t i=0;i<pattern.ref_count;++i) {
            const auto& ref=pattern.refs[i];
            Address target=0;
            if (!dst::locator::reference(image,at,shape,{ref.displacement,ref.next,4,-1,
                static_cast<ElfW(Word)>(ref.executable ? PF_R|PF_X:PF_R),
                static_cast<ElfW(Word)>(ref.executable ? PF_W:0),1},target)) return false;
        }
        return true;
    }
    Address call(Address at) const noexcept {
        if (at<image.base || !dst::mapped(image,at-image.base,5,PF_R|PF_X,PF_W)
            || read<unsigned char>(at)!=0xe8) return 0;
        return static_cast<Address>(static_cast<std::int64_t>(at+5)+read<std::int32_t>(at,1));
    }
    Address unique(const Pattern& pattern,Address required_load=0) const noexcept {
        return dst::locator::unique(image,dst::locator::prepare(pattern.bytes,pattern.size),[&](Address at) {
            return match(at,pattern) && (!required_load || (call(at+0x2e)==required_load && call(at+0x151)==required_load));
        });
    }
    bool locate(const dst::Image& input,Address do_file,Address secondary) noexcept {
        namespace local=animation_source_profile;
        namespace packed=lua_bytecode_resource_profile;
        ready=false;
        image=input;
        const auto open=call(do_file+0xa6);
        const auto select=call(open+0x40);
        if (!match(open,local::resource_open) || call(secondary+0xe8)!=open
            || !match(select,local::resource_select)
            || !match(call(select+0x10c),local::resource_init)) return false;
        const Address status=call(do_file+0xb1), buffer=call(do_file+0x12b), size=call(do_file+0x166);
        if (!match(status,packed::resource_status) || !match(buffer,packed::resource_buffer)
            || !match(size,packed::resource_size) || call(secondary+0xf3)!=status
            || call(secondary+0x10b)!=buffer || call(secondary+0x100)!=size) return false;
        local_load=unique(local::local_load);
        if (!local_load) return false;
        redirected_load=unique(local::redirected_load,local_load);
        if (!redirected_load || !match(call(redirected_load+0x146),local::resource_rename)) return false;
        archive_load=unique(packed::archive_load);
        archive_init=unique(packed::archive_init);
        const Address zip_open=call(archive_init+0xab);
        // zip_read stores the actual fopen result into ZIP+8. This binds the
        // archive to its live FILE, including any native path redirection.
        if (!archive_load || !archive_init || !match(zip_open,packed::zip_open)
            || !match(static_cast<Address>(static_cast<std::int64_t>(zip_open+0xf1)
                +read<std::int32_t>(zip_open,0xed)),packed::zip_read)) return false;
        ready=true;
        return true;
    }

    Kind begin(void* resource,const char* source,std::size_t size,file_metadata_key::Key& key) const noexcept {
        if (!ready || !resource || !source || !size) return Kind::unsupported;
        const auto handle=reinterpret_cast<Address>(resource);
        // Exact pointer AND length bind this identity to the compiler input.
        // Both matched callers request binary mode (0); callbacks may transform
        // a buffer and are not accepted even when its address stays unchanged.
        if (read<std::uint32_t>(handle,4)!=3 || read<std::uint32_t>(handle,0x120)!=0
            || read<std::uint32_t>(handle,0x128)!=size || read<const char*>(handle,0x130)!=source
            || read<Address>(handle,0x148) || read<Address>(handle,0x150)) return Kind::unsupported;
        const auto backend=read<Address>(handle,0x160);
        if (!backend) return Kind::unsupported;
        const auto table=read<Address>(backend);
        if (table<image.base || !dst::mapped(image,table-image.base,0x30,PF_R)) return Kind::unsupported;
        const auto load=read<Address>(table,0x28);
        const auto* member=reinterpret_cast<const char*>(handle+0xc);
        const auto member_size=strnlen(member,256);
        if (!member_size || member_size==256) return Kind::unsupported;
        if (load==local_load || load==redirected_load) {
            const auto* prefix=read<const char*>(backend,0x120);
            const auto length=read<std::uint64_t>(backend,0x128);
            if (length>=PATH_MAX || length+member_size>=PATH_MAX
                || (length && (!prefix || std::memchr(prefix,0,length)))
                || read<std::uint32_t>(handle,0x12c)!=size) return Kind::unsupported;
            char path[PATH_MAX];
            if (length) std::memcpy(path,prefix,length);
            std::memcpy(path+length,member,member_size+1);
            std::uint64_t disk_size=0;
            if (!file_metadata_key::begin(path,"FLBC-resolved-local-v2",key,&disk_size)
                || disk_size!=size) return Kind::unsupported;
            return Kind::local;
        }
        if (load!=archive_load || read<Address>(table,0x10)!=archive_init) return Kind::unsupported;
        const auto archive=read<Address>(backend,0x120);
        if (!archive) return Kind::unsupported;
        auto* stream=read<FILE*>(archive,8);
        if (!stream) return Kind::unsupported;
        const int fd=fileno(stream);
        char descriptor[64],path[PATH_MAX];
        struct stat held{},named{};
        if (fd<0 || fstat(fd,&held)!=0 || !S_ISREG(held.st_mode) || held.st_size<0) return Kind::unsupported;
        std::snprintf(descriptor,sizeof(descriptor),"/proc/self/fd/%d",fd);
        if (!realpath(descriptor,path) || stat(path,&named)!=0 || held.st_dev!=named.st_dev
            || held.st_ino!=named.st_ino || held.st_size!=named.st_size
            || held.st_mtim.tv_sec!=named.st_mtim.tv_sec || held.st_mtim.tv_nsec!=named.st_mtim.tv_nsec)
            return Kind::unsupported;
        constexpr char domain[]="FLBC-resolved-archive-v2";
        key.field(domain,sizeof(domain)-1);
        key.field(path,std::strlen(path));
        key.number(static_cast<std::uint64_t>(held.st_mtim.tv_sec));
        key.number(static_cast<std::uint64_t>(held.st_mtim.tv_nsec));
        key.number(static_cast<std::uint64_t>(held.st_size));
        key.field(member,member_size);
        key.number(size);
        return Kind::archive;
    }
};
} // namespace fl_server_patch::lua_bytecode_cache::resource
