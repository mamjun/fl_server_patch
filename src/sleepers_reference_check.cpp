#include "sleepers_reference_check.hpp"
#include "sleepers_profile.hpp"

#include <algorithm>
#include <iterator>

namespace fl_server_patch::sleepers::refs {
namespace {
namespace loc = dst::locator;
struct Raw { const std::int16_t* bytes; std::size_t size; };
template<std::size_t N> constexpr Raw raw(const std::int16_t (&values)[N]) { return {values, N}; }
constexpr Raw originals[] = {
    raw(profile::root), raw(profile::children), raw(profile::wake), raw(profile::state), raw(profile::game_delete),
    raw(profile::lua_getfield), raw(profile::lua_pushnumber), raw(profile::strlen_plt), raw(profile::stack_fail_plt),
    raw(profile::check), raw(profile::setup), raw(profile::execute), raw(profile::history), raw(profile::predicate),
    raw(profile::distance), raw(profile::set_bits), raw(profile::set_mask), raw(profile::change_mask), raw(profile::erase),
};

// Resolve the name behind a PLT/GOT slot even before lazy binding and for IFUNCs (strlen).
// PT_DYNAMIC and its tables belong to the running, loader-validated main ELF.
struct Imports {
    const ElfW(Rela)* relocations = nullptr;
    std::size_t count = 0;
    const ElfW(Sym)* symbols = nullptr;
    const char* strings = nullptr;

    explicit Imports(const dst::Image& image) {
        for (unsigned i = 0; i < image.count; ++i) {
            const auto& ph = image.headers[i];
            if (ph.p_type != PT_DYNAMIC) continue;
            const auto* tags = reinterpret_cast<const ElfW(Dyn)*>(image.base + ph.p_vaddr);
            for (std::size_t j = 0; j < ph.p_memsz / sizeof(*tags) && tags[j].d_tag != DT_NULL; ++j) {
                const auto value = tags[j].d_un.d_val;
                // glibc relocates these three dynamic pointer tags on x86-64 Linux.
                switch (tags[j].d_tag) {
                case DT_JMPREL: relocations = reinterpret_cast<const ElfW(Rela)*>(value); break;
                case DT_PLTRELSZ: count = value / sizeof(ElfW(Rela)); break;
                case DT_SYMTAB: symbols = reinterpret_cast<const ElfW(Sym)*>(value); break;
                case DT_STRTAB: strings = reinterpret_cast<const char*>(value); break;
                }
            }
            break;
        }
    }
    bool named(Address rva, const char* name) const {
        if (!relocations || !symbols || !strings) return false;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& r = relocations[i];
            if (r.r_offset == rva && ELF64_R_TYPE(r.r_info) == R_X86_64_JUMP_SLOT)
                return std::strcmp(strings + symbols[ELF64_R_SYM(r.r_info)].st_name, name) == 0;
        }
        return false;
    }
};
} // namespace

const loc::PreparedPattern& shape(Node node)
{
    const auto& base = originals[node];
    std::vector<std::int16_t> bytes(base.bytes, base.bytes + base.size);
    for (const auto& op : operands) {
        if (op.node == node) std::fill_n(bytes.begin() + op.displacement, 4, -1);
    }
    return loc::prepare(std::move(bytes));
}

bool verify(const dst::Image& image, const std::vector<Address>& functions,
            const std::vector<loc::Node>& nodes, const sync_detail::Targets* maps)
{
    const Imports imports(image);
    std::array<Address, std::size(targets)> seen{};
    for (const auto& op : operands) {
        if (op.node >= functions.size()) continue; // Independent awake-index graph.
        const auto& spec = targets[op.target];
        loc::Reference ref{op.displacement, op.next};
        if (spec.kind == Kind::constant) {
            ref.required = PF_R; ref.forbidden = PF_W | PF_X; ref.target_size = spec.size;
        } else if (spec.kind == Kind::import_slot ||
                   (spec.kind == Kind::sync && spec.index == static_cast<unsigned>(sync_profile::Symbol::manager_slot))) {
            ref.required = PF_R | PF_W; ref.forbidden = PF_X; ref.target_size = sizeof(Address);
        }
        Address dest;
        if (!loc::reference(image, functions[op.node], *nodes[op.node].shape, ref, dest)) return false;
        auto& prior = seen[op.target];
        if (prior) {
            if (prior != dest) return false;
            continue;
        }
        prior = dest;
        switch (spec.kind) {
        case Kind::node:
            if (spec.index >= functions.size() || functions[spec.index] != dest) return false;
            break;
        case Kind::sync:
            if (!maps || maps->get(static_cast<sync_profile::Symbol>(spec.index)) != dest) return false;
            break;
        case Kind::constant:
        case Kind::function:
            if (spec.kind == Kind::function && !dst::mapped(image, dest-image.base, spec.size, PF_R|PF_X, PF_W)) return false;
            if (!loc::prepare(spec.bytes, spec.size).matches(reinterpret_cast<const unsigned char*>(dest))) return false;
            break;
        case Kind::import_stub: {
            static constexpr std::int16_t plt[] = {0xf3,0x0f,0x1e,0xfa,0xf2,0xff,0x25,-1,-1,-1,-1,0x0f,0x1f,0x44,0,0};
            const auto& stub = loc::prepare(plt);
            if (!loc::matches(image, dest, stub) ||
                !loc::reference(image, dest, stub, {7,11,4,-1,PF_R|PF_W,PF_X,sizeof(Address)}, dest)) return false;
            [[fallthrough]];
        }
        case Kind::import_slot:
            if (!imports.named(dest - image.base, spec.name)) return false;
            break;
        }
    }
    return true;
}
} // namespace fl_server_patch::sleepers::refs
