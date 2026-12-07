-- First dedicated instance only. The stock prefix has installed the script
-- loader, language, Mod manager, entity runtime and schedulers at this point.
require("netvars")
require("networking")
require("networkclientrpc")
require("shardnetworking")
require("fileutil")
require("prefablist")
require("update")
require("fonts")
require("physics")
require("modindex")
require("mathutil")
require("math2d")
require("saveindex")
require("shardsaveindex")
require("shardindex")
require("custompresets")
require("gamemodes")
require("skinsutils")
require("componentutil")
require("knownerrors")
require("chathistory")

TheSystemService:SetStalling(true)
VERBOSITY_LEVEL = VERBOSITY.WARNING
Prefabs, Ents, AwakeEnts = {}, {}, {}
UpdatingEnts, NewUpdatingEnts, StopUpdatingEnts = {}, {}, {}
StaticUpdatingEnts, NewStaticUpdatingEnts, StopUpdatingComponents = {}, {}, {}
WallUpdatingEnts, NewWallUpdatingEnts = {}, {}
NumEnts, num_updating_ents = 0, 0
AllPlayers = {}
inGamePlay = false
global("TheFrontEnd", "ThePlayer", "TheWorld", "TheGlobalInstance", "TheFocalPoint", "TheCamera")
global("SaveGameIndex", "ShardSaveGameIndex", "ShardGameIndex", "CustomPresetManager")
require("globalvariableoverrides")
require("map/levels")
require("map/tasks")
require("map/rooms")
require("map/tasksets")
require("map/startlocations")
require("stacktrace")
require("debughelpers")
require("consolecommands")
require("builtinusercommands")
require("emotes")

-- A full profile read still applies persisted volume levels during Start.
TheMixer = require("mixer").Mixer()
SetInstanceParameters(json_settings)
Settings.current_asset_set = "FL_SERVER_PATCH_SKIPPED_FRONTEND"

-- The ordinary Update calls CheckDemoTimeout. The play clock begins in the
-- world instance, so its value throughout this bootstrap is zero.
function GetTimePlaying()
    return 0
end

function WallUpdate()
    HandleRPCQueue()
    HandleUserCmdQueue()
    TheSim:SetActiveAreaCenterpoint(0, 0, 0)
end

local disconnected = false
function StartNextInstance(params)
    if SimTearingDown or SimShuttingDown or disconnected then return end
    params = params or {}
    params.match_results = {}
    if FL_SERVER_PATCH_STARTUP_LUA.first_main_no_po and params.reset_action == RESET_ACTION.LOAD_SLOT then
        params.fl_refresh_server_tags = true
    end
    if TheNet:GetIsServer() then
        NotifyLoadingState(LoadingStates.Loading, params.match_results)
    end
    SimReset(params)
end

function RequestShutdown()
    if exiting_game then return end
    exiting_game = true
    if TheNet:GetIsHosting() then
        TheSystemService:StopDedicatedServers(not IsDynamicCloudShutdown)
    end
    Shutdown()
end

-- The engine captures this callback before Start even on a headless server.
function OnSaveLoadError(operation, filename, status)
    print("Dedicated startup storage error", operation, filename, status)
    RequestShutdown()
end

function OnNetworkDisconnect(message, should_reset, force_immediate_reset)
    if disconnected or SimTearingDown or SimShuttingDown then return end
    disconnected = true
    print("Dedicated startup disconnected", message)
    if force_immediate_reset or should_reset then
        TheNet:Disconnect(true)
        EnableAllMenuDLC()
        if TheNet:GetIsHosting() then
            TheSystemService:StopDedicatedServers(not IsDynamicCloudShutdown)
        end
        SimReset({ match_results = {} })
    else
        TheNet:Disconnect(false)
        RequestShutdown()
    end
end

-- Native authentication and the disk callbacks can arrive in either order.
local start_server = StartDedicatedServer
local indices_ready, server_requested, starting_server = false, false, false
function StartDedicatedServer()
    server_requested = true
    if not indices_ready or starting_server or disconnected or SimShuttingDown or SimTearingDown then return end
    starting_server = true
    start_server() -- loads overrides, saves the shard index, then calls StartNextInstance
    if not TheNet:GetIsServer() then starting_server = false end
end

local mods_ready, start_requested = false, false
local function load_indices()
    SaveGameIndex = SaveIndex()
    ShardSaveGameIndex = ShardSaveIndex()
    ShardGameIndex = ShardIndex()
    CustomPresetManager = CustomPresets()
    CustomPresetManager:Load()
    if MODS_ENABLED then
        -- No mod main ran here, hence no GamePostInit handlers to dispatch.
        ModManager:DisplayBadMods()
        KnownModIndex:EndStartupSequence(nil)
    end
    require("stats").InitStats()
    Profile:Load(function()
        SaveGameIndex:Load(function()
            ShardSaveGameIndex:Load(function()
                ShardGameIndex:Load(function()
                    indices_ready = true
                    if server_requested or (TheNet:IsDedicatedOfflineCluster() and not TheNet:GetIsServer()) then
                        StartDedicatedServer()
                    end
                end)
            end)
        end)
    end)
end

function Start()
    if start_requested then return end
    known_assert(TheSim:CanWriteConfigurationDirectory(), "CONFIG_DIR_WRITE_PERMISSION")
    known_assert(TheSim:CanReadConfigurationDirectory(), "CONFIG_DIR_READ_PERMISSION")
    known_assert(TheSim:HasValidLogFile(), "CONFIG_DIR_CLIENT_LOG_PERMISSION")
    known_assert(TheSim:HasEnoughFreeDiskSpace(), "CONFIG_DIR_DISK_SPACE")
    start_requested = true
    if mods_ready then load_indices() end
end

local function initialize()
    TheSim:ClearFileSystemAliases()
    ModManager:LoadMods()
    if not FL_SERVER_PATCH_STARTUP_LUA.first_main_no_po then TranslateStringTable(STRINGS) end
    LoadPrefabFile("prefabs/global", true)
    LoadPrefabFile("prefabs/event_deps", true)
    GlobalInit()
    if TheSim:GetNumLaunches() == 1 then require("stats").RecordGameStartStats() end
    mods_ready = true
    if start_requested then load_indices() end
end

print("[fl_server_patch] minimal dedicated main")
if MODS_ENABLED then
    KnownModIndex:Load(function() KnownModIndex:BeginStartupSequence(initialize) end)
else
    initialize()
end
TheSystemService:SetStalling(false)
