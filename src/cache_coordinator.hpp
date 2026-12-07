#pragma once
#include "patch_config.hpp"

namespace fl_server_patch::cache_coordinator {
enum class Stage : unsigned int {
    scan, cache_hooks, sync_roots, frontend_scripts, world_scripts, backend_assets, world_ready, hooks, count,
};
// Announce identity before scanning/installing hooks. Never promotes a reader.
void prepare(const Config& config);
bool enabled();
bool needs_stage_hooks();
bool needs_scan();
bool is_manager();
bool is_master_shard();
bool skip_reader_workshop_updates();
bool reader_skip_workshop_updates_enabled();
// Standalone invocations have no explicit cluster/shard identity.
bool workshop_participant();
enum class WorkshopPhase : unsigned int { preparing, waiting, finishing, ready, failed };
struct WorkshopStatus {
    WorkshopPhase phase = WorkshopPhase::preparing;
    unsigned int pending = 0;
    double heartbeat = 0, idle_seconds = 0;
    std::uint64_t item = 0, downloaded = 0, total = 0;
};
// Generation-bound atomic status. Only the local manager publishes. These
// barriers never release on an ordinary cache timeout while downloads wait.
int publish_workshop(const WorkshopStatus& status); // 0 on success, otherwise errno
bool wait_for_workshop(unsigned int preparing_seconds, unsigned int stall_seconds);
// Register a writer for this manager generation before waiting for READY.
// continue_as_reader is false only for update-only invocations.
bool begin_workshop_writer(bool continue_as_reader);
// After READY, registered writers serialize on the shared UGC update lock.
bool acquire_workshop_writer();
// After READY, establish the generation's read phase once all writer intents
// drain. Active readers hold a shared lock until process exit.
bool acquire_workshop_reader();
// Called after native success and READY publication. It marks
// this writer complete, releases its write/intent locks, and, unless registered
// as update-only, waits for the remaining intents and acquires reader access.
bool finish_workshop_ugc_update();
// A later native call must not start new downloads after entering the read phase.
bool workshop_update_allowed();
// Borrowed descriptor, valid until exit. -1 means cache I/O must fall back.
int entries_directory();
// Generation-only snapshots; pins manager AND readers from binding until exit.
// A new manager cleans old snapshots before publishing; old pins block takeover.
// Kept separate from reusable entries and pre-lease legacy snapshots.
int snapshot_directory();
// Bound startup generation, also available after its owner exits. Never elects.
bool snapshot_generation(unsigned char (&generation)[16]);
// Successful scan data from a scan-capable manager. Legacy hooks never qualify.
bool scan_available();
// Bind the manager identity used by Workshop and other identity-only readers.
// This never elects a manager or waits for scan/resource stages.
void wait_for_owner();
void arrive(Stage stage); // Manager publishes, reader waits for the same stage.
// The first unbound call consumes one process-wide manager-discovery budget.
// Once bound, every stage uses its own independent budget.
void wait_for(Stage stage);
// Release this VM's entered Lua stage when bytecode is unavailable. A backend
// stage is skipped only when bytecode is its sole remaining consumer.
void before_lua_stage(Stage stage, bool bytecode_ready);
// Permanently remove Lua bytecode from stage requirements. Managers publish
// skips; the backend stage remains when another resource consumer needs it.
void disable_bytecode_stages();
// Complete Stage::scan from the atomically published unified scan snapshot.
// skip_stage(Stage::scan, ...) releases readers without claiming scan data.
void complete(Stage stage);
// Release only stages whose producer cannot run. Other stages keep their budget.
void skip_stage(Stage stage, const char* reason);
void skip_lua_stages(const char* reason);
}
