#pragma once

#include "sync_search.hpp"
#include "patch_locator.hpp"

namespace fl_server_patch::sleepers {
using sync_detail::Address;

struct Native {
    void (*wake)(Address, Address, unsigned char);
    void (*root)(Address, std::uint64_t);
    void (*setup)(Address, Address, Address, float, float, float);
    void (*profile_leave)(unsigned char*);
    void (*execute)(Address);
    Address network_slot;
    std::uint64_t (*change_mask)(Address, Address, std::uint64_t, std::uint64_t);
    void (*insert)(Address, const Address*, const Address*);
    void (*erase)(Address, const Address*);
};

void configure(const Native& native, bool awake_index);
void wake_child(Address manager, Address entity, unsigned char asleep);
void visit_root(Address component, std::uint64_t clients);
void setup(Address manager, Address grid, Address history, float inner, float outer, float padding);
void finish_setup(unsigned char* marker);
void execute(Address predicate);
std::uint64_t change_mask(Address component, unsigned char, std::uint64_t next, std::uint64_t previous);
const dst::locator::PreparedPattern& root_shape(bool check);
void install(const dst::Image& image, const sync_detail::SearchRoots& roots, bool awake_index, const sync_detail::Targets* maps);
} // namespace fl_server_patch::sleepers
