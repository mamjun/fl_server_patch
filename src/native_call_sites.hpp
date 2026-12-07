#pragma once

#include "native_call_relay.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch::native_patch {
inline bool relative(Address site, Address target, std::int32_t& result)
{
    const auto d=static_cast<std::int64_t>(target)-static_cast<std::int64_t>(site+5);
    if (d<std::numeric_limits<std::int32_t>::min() || d>std::numeric_limits<std::int32_t>::max()) return false;
    result=static_cast<std::int32_t>(d); return true;
}

inline unsigned char* near_page(Address site, std::size_t size)
{
    constexpr Address step=16*1024*1024;
    const auto aligned=site-site%size;
    for (Address i=1;i<=64;++i) for (unsigned int direction=0;direction<2;++direction) {
        const auto distance=i*step;
        if ((!direction && aligned>std::numeric_limits<Address>::max()-distance)
            || (direction && aligned<distance+size)) continue;
        auto hint=direction ? aligned-distance : aligned+distance;
        hint-=hint%size;
        auto* memory=mmap(reinterpret_cast<void*>(hint),size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        if (memory==MAP_FAILED) continue;
        std::int32_t delta;
        if (relative(site,reinterpret_cast<Address>(memory),delta)) return static_cast<unsigned char*>(memory);
        munmap(memory,size);
    }
    return nullptr;
}

struct Patch { Address address; unsigned char before[5], after[5]; };
inline bool prepare(Patch& patch, Address site, Address expected, Address destination)
{
    patch.address=site;
    std::memcpy(patch.before,reinterpret_cast<void*>(site),5);
    std::int32_t previous;
    std::memcpy(&previous,patch.before+1,sizeof(previous));
    const auto target=static_cast<Address>(static_cast<std::int64_t>(site+5)+previous);
    std::int32_t delta;
    if (patch.before[0]!=0xe8 || target!=expected || !relative(site,destination,delta)) return false;
    patch.after[0]=0xe8;
    std::memcpy(patch.after+1,&delta,sizeof(delta));
    return true;
}
inline void restore(const Address* pages, std::size_t count, std::size_t size)
{
    for (std::size_t i=0;i<count;++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]),size,PROT_READ|PROT_EXEC)!=0) {
            std::fprintf(stderr,"[fl_server_patch] cannot restore native call page RX: %s; aborting startup\n",std::strerror(errno));
            _exit(EXIT_FAILURE);
        }
    }
}

} // namespace fl_server_patch::native_patch
