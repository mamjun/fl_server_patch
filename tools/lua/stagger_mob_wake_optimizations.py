"""Delay excess brain wakes without changing the first wake batch."""

WAKE_SIGNATURE = "function OnEntityWake(guid)"

SCHEDULER = r'''local fl_wake_tick, fl_wake_count = -1, 0
local function fl_stagger_brain(inst)
    local brain = inst.brain
    if POPULATING or BrainManager.updaters[brain] == nil then return end
    local combat = inst.components.combat
    if combat and combat.target then return end
    local tick = GetTick()
    if tick ~= fl_wake_tick then
        fl_wake_tick, fl_wake_count = tick, 0
    end
    fl_wake_count = fl_wake_count + 1
    if fl_wake_count > 6 then
        local delay_ticks = (fl_wake_count - 7) % 15 + 1
        BrainManager:Sleep(brain, delay_ticks * GetTickTime())
    end
end

''' + WAKE_SIGNATURE

ENABLE_OLD = "inst:_EnableBrain_Internal()"
ENABLE_NEW = ENABLE_OLD + r'''

            if inst.brain then
                fl_stagger_brain(inst)
            end'''


def patch(text: str, replace_once) -> str:
    text = replace_once(text, WAKE_SIGNATURE, SCHEDULER,
                        "mob wake scheduler")
    return replace_once(text, ENABLE_OLD, ENABLE_NEW,
                        "stagger active mob brains")
