#include "heap_probe_link.hpp"

#include <link.h>
#include <algorithm>
#include <vector>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>

namespace {
using Addr = std::uintptr_t;
using Bytes = std::uint64_t;
using Clock = std::chrono::steady_clock;
Addr image_base;
HeapProbePushString push_string;

// The collector is private ABI, including game-specific Proto and thread fields.
constexpr unsigned char build_id[] = {0xbb,0xb6,0x17,0xca,0x49,0x13,0x5e,0xc1,0x73,0xc9,
    0x67,0x86,0x98,0xc5,0x5e,0x9f,0x57,0x07,0x1c,0xfa};
int identify(dl_phdr_info* image, std::size_t, void* found) {
    if (image->dlpi_name && *image->dlpi_name) return 0;
    for (int i = 0; i < image->dlpi_phnum; ++i) {
        const auto& ph = image->dlpi_phdr[i];
        if (ph.p_type != PT_NOTE) continue;
        const auto* p = reinterpret_cast<const unsigned char*>(image->dlpi_addr + ph.p_vaddr);
        auto left = ph.p_filesz;
        while (left >= sizeof(Elf64_Nhdr)) {
            Elf64_Nhdr note;
            std::memcpy(&note, p, sizeof note);
            const auto names = (std::size_t(note.n_namesz) + 3) & ~std::size_t(3);
            const auto desc = (std::size_t(note.n_descsz) + 3) & ~std::size_t(3);
            const auto step = sizeof note + names + desc;
            if (step > left) break;
            if (note.n_type == NT_GNU_BUILD_ID && note.n_namesz == 4 && note.n_descsz == sizeof build_id
                && !std::memcmp(p + sizeof note, "GNU", 4)
                && !std::memcmp(p + sizeof note + names, build_id, sizeof build_id)) {
                image_base = image->dlpi_addr;
                *static_cast<bool*>(found) = true;
                return 1;
            }
            p += step;
            left -= step;
        }
    }
    return 1;
}

template<class T> T read(Addr addr, unsigned offset = 0) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(addr + offset), sizeof value);
    return value;
}
constexpr int string_tag = 4, table_tag = 5;
constexpr unsigned value_size = 16, node_size = 40, table_size = 64;
struct Table {
    explicit Table(Addr p) : array(read<Addr>(p, 0x18)), nodes(read<Addr>(p, 0x20)),
        arraysize(read<unsigned>(p, 0x38)), slots(nodes == image_base + 0x471800 ? 0 :
        (1u << read<unsigned char>(p, 0xb))) {}
    Addr array, nodes;
    unsigned arraysize, slots;
    Bytes bytes() const { return table_size + Bytes(arraysize)*value_size + Bytes(slots)*node_size; }
};
std::string_view string_at(Addr s) {
    return {reinterpret_cast<const char*>(s + 24), read<std::size_t>(s, 16)};
}
// Only follow table values from live, explicitly selected business roots. Reading
// the key of an unused hash node could otherwise dereference a swept object.
template<class F> void child_tables(Addr obj, F visit) {
    if (!obj) return;
    Table t(obj);
    for (unsigned i = 0; i < t.arraysize; ++i) {
        Addr v = t.array + Bytes(i)*value_size;
        if (read<int>(v, 8) == table_tag) visit(std::string_view{}, read<Addr>(v));
    }
    for (unsigned i = 0; i < t.slots; ++i) {
        Addr n = t.nodes + Bytes(i)*node_size;
        if (read<int>(n, 8) != table_tag) continue;
        auto key = read<int>(n, 24) == string_tag ? string_at(read<Addr>(n, 16)) : std::string_view{};
        visit(key, read<Addr>(n));
    }
}
Addr field(Addr t, std::string_view key) {
    Addr result = 0;
    child_tables(t, [&](auto name, Addr value) { if (name == key) result = value; });
    return result;
}

struct Row { Bytes count = 0, bytes = 0; void add(Bytes n) { ++count; bytes += n; } };
using Rows = std::unordered_map<std::string_view, Row>;
struct Snapshot {
    Rows types, owners, components;
    struct Label { std::string_view group, component; };
    std::unordered_map<Addr, Label> labels;
    Bytes arrays = 0, hashes = 0, total = 0, accounted = 0;

    void label(Addr t, std::string_view group, std::string_view component = {}) {
        if (!t) return;
        auto [it, fresh] = labels.emplace(t, Label{group, component});
        if (!fresh && (it->second.group != group || it->second.component != component))
            it->second = {"shared", {}};
    }
    void event_tables(Addr events) {
        label(events, "events");
        child_tables(events, [&](auto, Addr by_entity) {
            label(by_entity, "events");
            child_tables(by_entity, [&](auto, Addr callbacks) { label(callbacks, "events"); });
        });
    }
    void entity(Addr inst) {
        label(inst, "entities");
        child_tables(inst, [&](auto k, Addr t) {
            if (k == "components") {
                label(t, "component_indexes");
                child_tables(t, [&](auto name, Addr cmp) {
                    label(cmp, "component_instances", name);
                    Addr props = field(cmp, "_");
                    label(props, "component_property_storage", name);
                    child_tables(props, [&](auto, Addr cell) { label(cell, "component_property_storage", name); });
                });
            } else if (k == "event_listening" || k == "event_listeners") event_tables(t);
            else if (k == "_fl_event_callbacks") {
                label(t, "events");
                child_tables(t, [&](auto, Addr callbacks) { label(callbacks, "events"); });
            } else if (k == "pendingtasks") label(t, "pending_task_indexes");
            else if (k == "lower_components_shadow") label(t, "component_indexes");
        });
    }
    void business_roots(Addr globals) {
        child_tables(globals, [&](auto k, Addr t) {
            if (k == "Ents") {
                label(t, "entities");
                child_tables(t, [&](auto, Addr inst) { entity(inst); });
            } else if (k == "ClassRegistry") {
                label(t, "class_reload");
                child_tables(t, [&](auto, Addr inherited) { label(inherited, "class_reload"); });
            } else if (k == "package") {
                Addr loaded = field(t, "loaded");
                label(loaded, "loaded_modules");
                child_tables(loaded, [&](auto, Addr mod) { label(mod, "loaded_modules"); });
            } else if (k == "ModManager") {
                Addr mods = field(t, "mods");
                label(mods, "mod_environments");
                child_tables(mods, [&](auto, Addr mod) { label(mod, "mod_environments"); });
            } else if (k == "scheduler" || k == "staticScheduler") {
                label(t, "scheduler_instances");
                child_tables(t, [&](auto name, Addr queue) {
                    if (name == "tasks" || name == "running" || name == "waitingfortick" || name == "waking"
                        || name == "hibernating" || name == "attime") label(queue, "scheduler_queues");
                });
            }
        });
    }
    void add(std::string_view type, Bytes bytes) {
        types[type].add(bytes);
        accounted += bytes;
    }
    void table(Addr p) {
        Table t(p);
        const auto size = t.bytes();
        add("tables", size);
        arrays += Bytes(t.arraysize)*value_size;
        hashes += Bytes(t.slots)*node_size;
        auto it = labels.find(p);
        if (it == labels.end()) owners["unclassified"].add(size);
        else {
            owners[it->second.group].add(size);
            if (!it->second.component.empty()) components[it->second.component].add(size);
        }
    }
    void object(Addr p) {
        switch (read<unsigned char>(p, 8)) {
        case 4: add("strings", 25 + read<Bytes>(p, 16)); break;
        case 5: table(p); break;
        case 6: {
            const auto n = read<unsigned char>(p, 11);
            if (read<unsigned char>(p, 10)) add("c_closures", 40 + n*16);
            else add("lua_closures", 40 + n*8);
            break;
        }
        case 7: add("userdata", 40 + read<Bytes>(p, 0x20)); break;
        case 8:
            add("threads", 0xc8 + Bytes(read<unsigned>(p, 0x58))*16 + Bytes(read<unsigned>(p, 0x5c))*40);
            for (Addr u = read<Addr>(p, 0x98); u; u = read<Addr>(u)) add("upvalues", 40);
            // DST detaches some tables from rootgc until its deferred free pass.
            for (Addr t = read<Addr>(p, 0xb8); t; t = read<Addr>(t)) {
                label(t, "deferred_table_free");
                table(t);
            }
            break;
        case 9: {
            // Array capacities and element sizes used by the target's luaF_freeproto.
            constexpr unsigned widths[] = {8,16,4,4,8,16};
            Bytes size = 0x80;
            for (unsigned i = 0; i < 6; ++i) size += Bytes(read<unsigned>(p, 0x48 + i*4))*widths[i];
            add("prototypes", size);
            break;
        }
        case 10: add("upvalues", 40); break;
        default: throw std::runtime_error("unknown GC object tag");
        }
    }
    void capture(Addr state) {
        Addr g = read<Addr>(state, 0x20);
        total = read<Bytes>(g, 0x78);
        Addr main = read<Addr>(g, 0xb0);
        if (main + 0xc8 != g || read<int>(main, 0x80) != table_tag)
            throw std::runtime_error("unexpected native Lua state layout");
        business_roots(read<Addr>(main, 0x78));
        for (Addr p = read<Addr>(g, 0x28); p; p = read<Addr>(p)) object(p);
        unsigned buckets = read<unsigned>(g, 12);
        Addr hash = read<Addr>(g);
        for (unsigned i = 0; i < buckets; ++i)
            for (Addr p = read<Addr>(hash + Bytes(i)*8); p; p = read<Addr>(p)) object(p);
        // Pending finalizers form a ring removed from rootgc until finalization.
        if (Addr tail = read<Addr>(g, 0x50)) {
            Addr p = tail;
            do { object(p); p = read<Addr>(p); } while (p != tail);
        }
        add("vm_global", 0x278 - 0xc8); // main thread was counted in rootgc
        add("string_buckets", Bytes(buckets)*8);
        add("vm_buffer", read<Bytes>(g, 0x68));
    }
};

void write_rows(std::ostream& out, const Rows& rows, std::size_t limit) {
    using Entry = std::pair<std::string_view, Row>;
    std::vector<Entry> sorted(rows.begin(), rows.end());
    std::sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) {
        if (a.second.bytes != b.second.bytes) return a.second.bytes > b.second.bytes;
        return a.first < b.first;
    });
    out << '{';
    constexpr char hex[] = "0123456789ABCDEF";
    for (std::size_t i = 0; i < std::min(limit, sorted.size()); ++i) {
        if (i) out << ',';
        out << '"';
        // Percent-encode bytes outside the portable identifier set (including %).
        for (unsigned char c : sorted[i].first) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') out << char(c);
            else out << '%' << hex[c >> 4] << hex[c & 15];
        }
        out << "\":{\"count\":" << sorted[i].second.count << ",\"bytes\":" << sorted[i].second.bytes << '}';
    }
    out << '}';
}

int capture(HeapProbeState* state) {
    // Do not dereference a foreign VM state, even inside the supported executable.
    if (reinterpret_cast<Addr>(__builtin_return_address(0)) != image_base + 0x422c92) {
        std::fputs("[fl_lua_heap_probe] snapshot requires the stock Lua C dispatcher\n", stderr);
        return 0;
    }
    // Lua's pushstring may longjmp on OOM. Release C++ scratch allocations first.
    char response[16384];
    try {
        auto begin = Clock::now();
        Snapshot snap;
        snap.capture(reinterpret_cast<Addr>(state));
        std::ostringstream out;
        out << "{\"vm_bytes\":" << snap.total << ",\"accounted_bytes\":" << snap.accounted
            << ",\"residual_bytes\":" << (std::int64_t(snap.total) - std::int64_t(snap.accounted))
            << ",\"table_array_bytes\":" << snap.arrays << ",\"table_hash_bytes\":" << snap.hashes << ",\"types\":";
        write_rows(out, snap.types, snap.types.size());
        out << ",\"table_groups\":";
        write_rows(out, snap.owners, snap.owners.size());
        out << ",\"top_component_tables\":";
        write_rows(out, snap.components, 15);
        out << ",\"scan_us\":" << std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-begin).count() << '}';
        auto json = out.str();
        if (json.size() >= sizeof response) throw std::length_error("report exceeds output capacity");
        std::memcpy(response, json.c_str(), json.size()+1);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[fl_lua_heap_probe] snapshot failed: %s\n", e.what());
        std::strcpy(response, "{\"error\":\"snapshot failed; see server stderr\"}");
    }
    push_string(state, response);
    return 1;
}
} // namespace

extern "C" HeapProbeFunction fl_heap_probe_entry_v1(HeapProbePushString push) {
    bool found = false;
    dl_iterate_phdr(identify, &found);
    if (!found) {
        std::fputs("[fl_lua_heap_probe] unsupported game build; snapshot unavailable\n", stderr);
        return nullptr;
    }
    push_string = push;
    return capture;
}
