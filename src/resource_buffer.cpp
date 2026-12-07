#include "resource_buffer.hpp"

#include "animation_cache_detail.hpp"

#include <cstdint>
#include <cstring>
#include <limits>

namespace fl_server_patch::resource_buffer {
namespace {

template<class T>
T load(const unsigned char* base, std::size_t offset)
{
    T value;
    std::memcpy(&value, base+offset, sizeof(value));
    return value;
}

template<class T>
void store(unsigned char* base, std::size_t offset, T value)
{
    std::memcpy(base+offset, &value, sizeof(value));
}

bool end_of_range(std::uintptr_t start, std::uint64_t size, std::uintptr_t& end)
{
    if (size > static_cast<std::uint64_t>(std::numeric_limits<std::uintptr_t>::max()-start))
        return false;
    end=start+static_cast<std::uintptr_t>(size);
    return true;
}

bool overlaps(std::uintptr_t left, std::uint64_t left_size,
              std::uintptr_t right, std::uint64_t right_size)
{
    std::uintptr_t left_end, right_end;
    if (!end_of_range(left,left_size,left_end) || !end_of_range(right,right_size,right_end))
        return true;
    return left<right_end && right<left_end;
}

} // namespace

bool reuse_capacity(animation_cache::Buffer* buffer, std::size_t size)
{
    if (!buffer || !buffer->begin || !buffer->end || !buffer->capacity || size==0)
        return false;
    const auto begin=reinterpret_cast<std::uintptr_t>(buffer->begin);
    const auto end=reinterpret_cast<std::uintptr_t>(buffer->end);
    const auto capacity=reinterpret_cast<std::uintptr_t>(buffer->capacity);
    if (end<begin || capacity<end || size>capacity-begin) return false;
    buffer->end=reinterpret_cast<unsigned char*>(begin+size);
    return true;
}

bool read_stored_member(void* archive, void* output, unsigned int size,
                        int& result)
{
    if (!archive || !output || size==0) return false;

    // These offsets are tied to the fully matched 762172 read_member shape.
    // No address in the read state is treated as a hard-coded runtime address.
    constexpr std::size_t state_slot=0x128, input_base=0x00, input_pos=0x08;
    constexpr std::size_t input_left=0x10, output_pos=0x20, request_left=0x28;
    constexpr std::size_t output_total=0x30, archive_pos=0x78, source_left=0xb0;
    constexpr std::size_t output_left=0xb8, read_cb=0xd0, seek_cb=0xe8;
    constexpr std::size_t opaque=0x100, stream=0x108, method=0x110;
    constexpr std::size_t archive_base_offset=0x118, raw=0x120;
    constexpr std::uint64_t input_capacity=0x4000;

    auto* archive_bytes=static_cast<unsigned char*>(archive);
    auto* state_ptr=load<void*>(archive_bytes,state_slot);
    if (!state_ptr) return false;
    auto* state=static_cast<unsigned char*>(state_ptr);
    auto* buffer=load<unsigned char*>(state,input_base);
    const auto available=load<std::uint32_t>(state,input_left);
    using ReadCallback=std::uint64_t (*)(void*,void*,void*,std::uint64_t);
    using SeekCallback=std::uint64_t (*)(void*,void*,std::uint64_t,int);
    const auto read=load<ReadCallback>(state,read_cb);
    const auto seek=load<SeekCallback>(state,seek_cb);
    const auto archive_read=load<ReadCallback>(archive_bytes,0x10);
    const auto archive_seek=load<SeekCallback>(archive_bytes,0x28);
    const auto archive_opaque=load<void*>(archive_bytes,0x40);
    const auto archive_stream=load<void*>(archive_bytes,0x48);
    const auto archive_base=load<std::uint64_t>(archive_bytes,0x60);
    // Method zero is the stored-member path; compressed method 8 remains with
    // native inflate and raw mode remains untouched for future version safety.
    if (!buffer || available>input_capacity || load<std::uint64_t>(state,method)!=0
        || load<std::uint32_t>(state,raw)!=0 || !read || !seek) return false;
    // The read state must still be the one copied from this matched archive.
    // This rejects callback/opaque mismatches before any state mutation.
    if (read!=archive_read || seek!=archive_seek
        || load<void*>(state,opaque)!=archive_opaque
        || load<void*>(state,stream)!=archive_stream
        || load<std::uint64_t>(state,archive_base_offset)!=archive_base) return false;

    const auto input_pointer=load<unsigned char*>(state,input_pos);
    const auto input_begin=reinterpret_cast<std::uintptr_t>(buffer);
    const auto input_at=reinterpret_cast<std::uintptr_t>(input_pointer);
    if (available!=0
        && (input_at<input_begin || input_at-input_begin>input_capacity-available))
        return false;

    const auto remaining=load<std::uint64_t>(state,output_left);
    const auto effective=remaining<size ? remaining : size;
    const auto output_at=reinterpret_cast<std::uintptr_t>(output);
    // The original loop uses memcpy semantics only when source and destination
    // do not overlap. Forward overlap has different propagation behavior.
    if (overlaps(output_at,effective,input_begin,input_capacity)) return false;

    store<std::uint32_t>(state,request_left,static_cast<std::uint32_t>(effective));
    store<void*>(state,output_pos,output);

    auto* opaque_value=archive_opaque;
    auto* stream_value=archive_stream;
    std::uint64_t archive_offset=load<std::uint64_t>(state,archive_pos);
    std::uint64_t source_remaining=load<std::uint64_t>(state,source_left);
    std::uint64_t request=effective;
    std::uint32_t produced=0;
    auto* input=input_pointer;
    auto* destination=static_cast<unsigned char*>(output);

    while (request!=0) {
        auto buffered=load<std::uint32_t>(state,input_left);
        if (buffered==0) {
            if (source_remaining==0) {
                result=static_cast<int>(produced);
                return true;
            }
            const auto chunk=source_remaining>input_capacity ? input_capacity : source_remaining;
            const auto absolute=archive_base+archive_offset;
            if (seek(opaque_value,stream_value,absolute,0)!=0) {
                result=-1;
                return true;
            }
            if (read(opaque_value,stream_value,buffer,chunk)!=chunk) {
                result=-1;
                return true;
            }
            archive_offset+=chunk;
            source_remaining-=chunk;
            input=buffer;
            buffered=static_cast<std::uint32_t>(chunk);
            store<std::uint64_t>(state,archive_pos,archive_offset);
            store<std::uint64_t>(state,source_left,source_remaining);
            store<unsigned char*>(state,input_pos,input);
            store<std::uint32_t>(state,input_left,buffered);
        }

        const std::uint64_t copied=buffered<request ? buffered : request;
        std::memcpy(destination,input,static_cast<std::size_t>(copied));
        input+=copied;
        destination+=copied;
        request-=copied;
        store<std::uint64_t>(state,output_left,
                             load<std::uint64_t>(state,output_left)-copied);
        produced+=static_cast<std::uint32_t>(copied);
        buffered-=static_cast<std::uint32_t>(copied);
        store<std::uint32_t>(state,input_left,buffered);
        store<unsigned char*>(state,input_pos,input);
        store<void*>(state,output_pos,destination);
        store<std::uint64_t>(state,output_total,
                             load<std::uint64_t>(state,output_total)+copied);
        store<std::uint32_t>(state,request_left,
                             static_cast<std::uint32_t>(request));
    }
    result=static_cast<int>(produced);
    return true;
}

} // namespace fl_server_patch::resource_buffer
