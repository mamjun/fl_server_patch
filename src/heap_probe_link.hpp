#pragma once

namespace fl_server_patch::find_by_detail { struct State; }
using HeapProbeState = fl_server_patch::find_by_detail::State;
using HeapProbeFunction = int (*)(HeapProbeState*);
using HeapProbePushString = void (*)(HeapProbeState*, const char*);

// Optional startup linkage. The production patch has no DT_NEEDED on the probe.
extern "C" __attribute__((visibility("default"))) HeapProbeFunction
fl_heap_probe_entry_v1(HeapProbePushString push_string)
#ifndef FL_BUILD_HEAP_PROBE
    __attribute__((weak))
#endif
    ;
