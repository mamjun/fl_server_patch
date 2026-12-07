-- Only the edits live here. The game supplies the complete source at load time.
local find_entity, fan_angles, brain_snapshot, empty_armor, locomotor_update_opt,
      query_throttle, query_tags, platform_lookup = ...

local function locate(source, needle, from)
    local first, last = source:find(needle, from or 1, true)
    if first == nil or source:find(needle, last + 1, true) then
        error("Lua patch needs one source anchor: "..needle)
    end
    return first, last
end

local function replace(source, old, new)
    local first, last = locate(source, old)
    return source:sub(1, first - 1)..new..source:sub(last + 1)
end

local function syntax_ok(source, filename)
    local loader = rawget(_G, "loadstring")
    if type(loader) ~= "function" then return false, "loadstring unavailable" end
    local ok, compiled, reason = pcall(loader, source, "@fl_server_patch/retry/"..filename)
    if not ok then return false, compiled end
    if type(compiled) ~= "function" then return false, reason or "syntax error" end
    return true
end

local function apply_feature(source, filename, feature, transform, check_syntax)
    local ok, result = pcall(transform, source)
    if ok and check_syntax then
        local valid, reason = syntax_ok(result, filename)
        if not valid then
            print("[fl_server_patch] "..filename.." skipped "..feature
                ..": generated invalid syntax: "..tostring(reason))
            return source
        end
    end
    if ok then return result end
    print("[fl_server_patch] "..filename.." skipped "..feature..": "..tostring(result))
    return source
end

local find_original = [[function FindEntity(inst, radius, fn, musttags, canttags, mustoneoftags)
    if inst ~= nil and inst:IsValid() then
        local x, y, z = inst.Transform:GetWorldPosition()
        --print("FIND", inst, radius, musttags and #musttags or 0, canttags and #canttags or 0, mustoneoftags and #mustoneoftags or 0)
        local ents = TheSim:FindEntities(x, y, z, radius, musttags, canttags, mustoneoftags) -- or we could include a flag to the search?
        for i, v in ipairs(ents) do
            if v ~= inst and v.entity:IsVisible() and (fn == nil or fn(v, inst)) then
                return v
            end
        end
    end
end]]
local find_replacement = [[local function fl_find_entity_match(v, inst, fn)
    return v ~= inst and v.entity:IsVisible() and (fn == nil or fn(v, inst))
end

function FindEntity(inst, radius, fn, musttags, canttags, mustoneoftags)
    if inst ~= nil and inst:IsValid() then
        local x, y, z = inst.Transform:GetWorldPosition()
        return TheSim:FindEntityBy(x, y, z, radius, musttags, canttags, mustoneoftags,
            fl_find_entity_match, inst, fn)
    end
end]]

local function patch_fan(source)
    local signature = "function FindValidPositionByFan(start_angle, radius, attempts, test_fn)\n"
    local first = locate(source, signature)
    local begin = locate(source, "    local attempt_angle = TWOPI / attempts\n", first)
    local finish = locate(source, "    for i, v in ipairs(angles) do\n", begin)
    local computation = source:sub(begin, finish - 1)
    computation = replace(computation, "    local angles = {}\n", "    angles = {}\n")
    local cached = [[    local cacheable = type(attempts) == "number" and attempts > 0 and attempts % 1 == 0
    local angles = cacheable and fl_fan_angle_cache[attempts] or nil
    if angles == nil then
]]..computation..[[        if cacheable then fl_fan_angle_cache[attempts] = angles end
    end

]]
    source = source:sub(1, begin - 1)..cached..source:sub(finish)
    return replace(source, signature, "local fl_fan_angle_cache = {}\n"..signature)
end

-- Deduplicate only the adjacent ground-tile coordinate read. Do not extend this
-- snapshot across movement callbacks or other EntityScript/LocoMotor methods.
local function patch_locomotor(source)
    local update_signature = "function LocoMotor:UpdateGroundSpeedMultiplier()\n"
    local position_line = "    local x, y, z = self.inst.Transform:GetWorldPosition()\n"
    local next_signature = "function LocoMotor:PushTempGroundSpeedMultiplier(mult, tile)\n"
    local update_start = locate(source, update_signature)
    local next_start = locate(source, next_signature, update_start)
    local position_start = update_start + #update_signature
    if source:sub(position_start, position_start + #position_line - 1) ~= position_line then
        error("Lua patch needs UpdateGroundSpeedMultiplier to read its position first")
    end
    local body = source:sub(position_start + #position_line, next_start - 1)
        :match("^(.*)\nend\n\n$")
    if body == nil then error("Lua patch cannot extract UpdateGroundSpeedMultiplier body") end
    local helper = [[local function fl_update_ground_speed_multiplier(self, x, y, z)
]]..body.."\nend\n\n"
    source = source:sub(1, update_start - 1)..helper..source:sub(update_start)

    local prelude = [[local fl_original_update_ground_speed_multiplier =
    LocoMotor.UpdateGroundSpeedMultiplier
]]
    source = replace(source, next_signature, prelude..next_signature)

    source = replace(source, [[        if tx ~= self.lastpos.x or ty ~= self.lastpos.y then
            self:UpdateGroundSpeedMultiplier()
            self.lastpos.x = tx
            self.lastpos.y = ty
        end]], [[        if tx ~= self.lastpos.x or ty ~= self.lastpos.y then
            if self.UpdateGroundSpeedMultiplier == fl_original_update_ground_speed_multiplier then
                fl_update_ground_speed_multiplier(self, x, y, z)
            else
                self:UpdateGroundSpeedMultiplier()
            end
            self.lastpos.x = tx
            self.lastpos.y = ty
        end]])
    return source
end

local patches = {}
local function transform_simutil(source, check_syntax)
    source = source:gsub("\r\n", "\n")
    if find_entity then
        source = apply_feature(source, "simutil.lua", "find_entity_by", function(text)
            return replace(text, find_original, find_replacement)
        end, check_syntax)
    end
    if fan_angles then
        source = apply_feature(source, "simutil.lua", "fan_angle_cache", patch_fan,
            check_syntax)
    end
    return source
end
if find_entity or fan_angles then
    patches[#patches + 1] = {
        filename = "scripts/simutil.lua",
        transform = function(source)
            return transform_simutil(source, false)
        end,
        on_failure = function(reason, filename, original_source)
            if type(original_source) ~= "string" then return nil end
            local candidate = transform_simutil(original_source, true)
            return syntax_ok(candidate, "simutil.lua") and candidate or nil
        end,
    }
end
local function transform_locomotor(source, check_syntax)
    source = source:gsub("\r\n", "\n")
    return apply_feature(source, "locomotor.lua", "locomotor_update_opt",
        patch_locomotor, check_syntax)
end
if locomotor_update_opt then
    patches[#patches + 1] = {
        filename = "scripts/components/locomotor.lua",
        transform = function(source)
            return transform_locomotor(source, false)
        end,
        on_failure = function(reason, filename, original_source)
            if type(original_source) ~= "string" then return nil end
            local candidate = transform_locomotor(original_source, true)
            return syntax_ok(candidate, "locomotor.lua") and candidate or nil
        end,
    }
end
local function transform_behaviourtree(source, check_syntax)
    source = source:gsub("\r\n", "\n")
    return apply_feature(source, "behaviourtree.lua", "skip_brain_debug_snapshot",
        function(text) return replace(text, [[function BehaviourNode:SaveStatus()
    self.lastresult = self.status
    if self.children then
        for k,v in pairs(self.children) do
            v:SaveStatus()
        end
    end
end]], "function BehaviourNode:SaveStatus()\nend") end, check_syntax)
end
if brain_snapshot then
    patches[#patches + 1] = {
        filename = "scripts/behaviourtree.lua",
        transform = function(source)
            return transform_behaviourtree(source, false)
        end,
        on_failure = function(reason, filename, original_source)
            if type(original_source) ~= "string" then return nil end
            local candidate = transform_behaviourtree(original_source, true)
            return syntax_ok(candidate, "behaviourtree.lua") and candidate or nil
        end,
    }
end
local function transform_inventory(source, check_syntax)
    source = source:gsub("\r\n", "\n")
    local signature = "function Inventory:ApplyDamage(damage, attacker, weapon, spdamage)\n"
    return apply_feature(source, "inventory.lua", "inventory_empty_armor_opt",
        function(text) return replace(text, signature, signature..[[    if spdamage == nil and next(self.equipslots) == nil then
        return damage, nil
    end
]]) end, check_syntax)
end
if empty_armor then
    patches[#patches + 1] = {
        filename = "scripts/components/inventory.lua",
        transform = function(source)
            return transform_inventory(source, false)
        end,
        on_failure = function(reason, filename, original_source)
            if type(original_source) ~= "string" then return nil end
            local candidate = transform_inventory(original_source, true)
            return syntax_ok(candidate, "inventory.lua") and candidate or nil
        end,
    }
end
if query_throttle or query_tags then
    if query_throttle then
        local period = 0.5
        local rate_cache = {}
        local temperature_events = {
            "entitywake", "onputininventory", "ondropped", "equip", "unequip", "sheltered",
            "ms_becameghost", "ms_respawnedfromghost",
        }
        local sanity_events = {
            "entitywake", "mounted", "dismounted", "equip", "unequip", "sanitymodechanged",
            "ms_becameghost", "ms_respawnedfromghost",
        }
        local function invalidate_temperature(inst)
            local component = inst.components.temperature
            local cache = component and component._flpatch_temperature_rate
            if cache then
                cache.valid = false
                cache.revision = cache.revision + 1
            end
        end
        local function invalidate_sanity(inst)
            local component = inst.components.sanity
            local cache = component and component._flpatch_sanity_rate
            if cache then
                cache.valid = false
                cache.revision = cache.revision + 1
            end
        end
        local function init(self, key, events, invalidate)
            self[key] = { valid = false, revision = 0, nextrefresh = GetTime() + math.random() * period }
            for i = 1, #events do
                self.inst:ListenForEvent(events[i], invalidate)
            end
        end
        local function remove(self, key, events, invalidate)
            for i = 1, #events do
                self.inst:RemoveEventCallback(events[i], invalidate)
            end
            self[key] = nil
        end
        function rate_cache.init_temperature(self)
            init(self, "_flpatch_temperature_rate", temperature_events, invalidate_temperature)
        end
        function rate_cache.init_sanity(self)
            init(self, "_flpatch_sanity_rate", sanity_events, invalidate_sanity)
        end
        function rate_cache.remove_temperature(self)
            remove(self, "_flpatch_temperature_rate", temperature_events, invalidate_temperature)
        end
        function rate_cache.remove_sanity(self)
            remove(self, "_flpatch_sanity_rate", sanity_events, invalidate_sanity)
        end
        rate_cache.invalidate_temperature = invalidate_temperature
        local function advance(cache, now)
            if now >= cache.nextrefresh then
                -- Skip missed deadlines; early invalidation retains the random phase.
                cache.nextrefresh = cache.nextrefresh + (math.floor((now - cache.nextrefresh) / period) + 1) * period
            end
        end

        -- These entry points belong to this bootstrap chunk, not the original
        -- component path. Fl-Server's source guards therefore skip a second
        -- takeover even though native source transforms preserve context.name.
        function rate_cache.temperature(recalc)
            return function(self, dt, applyhealthdelta)
                local cache = self._flpatch_temperature_rate
                if self.settemp ~= nil or self.inst.is_teleporting or
                    (self.inst.components.health ~= nil and self.inst.components.health:IsInvincible()) then
                    cache.valid = false
                    self.externalheaterpower, self.delta, self.rate = 0, 0, 0
                    return
                end

                local now = GetTime()
                local item = self.inst.components.inventoryitem
                local owner = item and item.owner or nil
                if not cache.valid or now >= cache.nextrefresh or dt <= 0 or dt >= period
                    or self.current ~= cache.current or self.rate ~= cache.rate
                    or owner ~= cache.owner or self.mintemp ~= cache.minlimit or self.maxtemp ~= cache.maxlimit
                    or self.overheattemp ~= cache.overheattemp or self.totalmodifiers ~= cache.totalmodifiers
                    or self.bellytemperaturedelta ~= cache.bellytemperaturedelta
                    or self.sheltered ~= cache.sheltered or self.sheltered_level ~= cache.sheltered_level then
                    cache.valid = false
                    local revision = cache.revision
                    cache.owner = owner
                    cache.minlimit, cache.maxlimit = self.mintemp, self.maxtemp
                    cache.overheattemp, cache.totalmodifiers = self.overheattemp, self.totalmodifiers
                    cache.bellytemperaturedelta = self.bellytemperaturedelta
                    cache.sheltered, cache.sheltered_level = self.sheltered, self.sheltered_level
                    cache.mintemp, cache.maxtemp = recalc(self)
                    cache.rate = self.rate
                    cache.valid = revision == cache.revision
                    advance(cache, now)
                end

                local previous = self.current
                self:SetTemperature(math.clamp(previous + self.rate * dt, cache.mintemp, cache.maxtemp))
                if (previous <= 0) ~= (self.current <= 0)
                    or (previous >= self.overheattemp) ~= (self.current >= self.overheattemp) then
                    cache.valid = false
                end
                cache.current = self.current

                -- Read health after temperature events, preserving per-frame damage.
                if applyhealthdelta ~= false and self.inst.components.health ~= nil then
                    if self.current < 0 then
                        self.inst.components.health:DoDelta(-self.hurtrate * dt, true, "cold")
                    elseif self.current > self.overheattemp then
                        self.inst.components.health:DoDelta(-(self.overheathurtrate or self.hurtrate) * dt, true, "hot")
                    end
                end
            end
        end
        function rate_cache.sanity(recalc)
            return function(self, dt)
                local cache = self._flpatch_sanity_rate
                local now = GetTime()
                if not cache.valid or now >= cache.nextrefresh or dt <= 0 or dt >= period
                    or self.mode ~= cache.mode or self.sane ~= cache.sane
                    or self.current ~= cache.current or self.rate ~= cache.rate then
                    cache.valid = false
                    local revision = cache.revision
                    cache.mode, cache.sane = self.mode, self.sane
                    cache.baserate = recalc(self)
                    cache.valid = revision == cache.revision
                    advance(cache, now)
                end

                self.rate = cache.baserate
                if self.custom_rate_fn ~= nil then
                    self.rate = self.rate + self.custom_rate_fn(self.inst, dt)
                end
                self.rate = self.rate * self.rate_modifier
                self.ratescale =
                    (self.rate > .2 and RATE_SCALE.INCREASE_HIGH) or
                    (self.rate > .1 and RATE_SCALE.INCREASE_MED) or
                    (self.rate > .01 and RATE_SCALE.INCREASE_LOW) or
                    (self.rate < -.3 and RATE_SCALE.DECREASE_HIGH) or
                    (self.rate < -.1 and RATE_SCALE.DECREASE_MED) or
                    (self.rate < -.02 and RATE_SCALE.DECREASE_LOW) or
                    RATE_SCALE.NEUTRAL
                self:DoDelta(self.rate * dt, true)
                cache.current, cache.rate = self.current, self.rate
            end
        end
        rawset(_G, "FL_SERVER_PATCH_RATE_CACHE", rate_cache)
    end

    local function patch_builder_throttle(source)
        return replace(source, [[function Builder:OnUpdate()
    self:EvaluateTechTrees()
end]], [[local fl_builder_query_cache = setmetatable({}, { __mode = "k" })
function Builder:OnUpdate()
    local x, _, z = self.inst.Transform:GetWorldPosition()
    local tick = TheSim:GetTick()
    local cached = fl_builder_query_cache[self]
    if cached ~= nil and tick >= cached.tick and tick - cached.tick < 10
        and (x - cached.x) * (x - cached.x) + (z - cached.z) * (z - cached.z) < 0.0001
        and self.override_current_prototyper == cached.override
        and (self.current_prototyper == nil or self.current_prototyper:IsValid()) then
        return
    end
    self:EvaluateTechTrees()
    if cached == nil then
        cached = {}
        fl_builder_query_cache[self] = cached
    end
    cached.tick, cached.x, cached.z = tick, x, z
    cached.override = self.override_current_prototyper
end]])
    end

    local function patch_sanity(source)
        local signature = "function Sanity:Recalc(dt)\n"
        local first = locate(source, signature)
        local finish = locate(source, "function Sanity:TransferComponent(newinst)\n", first)
        local body = source:sub(first + #signature, finish - 1)
        -- Pin the per-frame tail mirrored by the bootstrap entry point. Only
        -- the environment formula is extracted from the running game module.
        body = replace(body, [[    self.rate = dapper_delta + moisture_delta + light_delta + aura_delta + ghost_delta + self.externalmodifiers:Get()

    if self.custom_rate_fn ~= nil then
        --NOTE: dt param was added for wormwood's custom rate function
        --      dt shouldn't have been applied to the return value yet
        self.rate = self.rate + self.custom_rate_fn(self.inst, dt)
    end

    self.rate = self.rate * self.rate_modifier
    self.ratescale =
        (self.rate > .2 and RATE_SCALE.INCREASE_HIGH) or
        (self.rate > .1 and RATE_SCALE.INCREASE_MED) or
        (self.rate > .01 and RATE_SCALE.INCREASE_LOW) or
        (self.rate < -.3 and RATE_SCALE.DECREASE_HIGH) or
        (self.rate < -.1 and RATE_SCALE.DECREASE_MED) or
        (self.rate < -.02 and RATE_SCALE.DECREASE_LOW) or
        RATE_SCALE.NEUTRAL

    --print (string.format("dapper: %2.2f light: %2.2f TOTAL: %2.2f", dapper_delta, light_delta, self.rate*dt))
    self:DoDelta(self.rate * dt, true)
end

]], [[    return dapper_delta + moisture_delta + light_delta + aura_delta + ghost_delta + self.externalmodifiers:Get()
end

Sanity.Recalc = fl_rate_cache.sanity(fl_sanity_recalc_base_rate)

]])
        source = source:sub(1, first - 1).."local function fl_sanity_recalc_base_rate(self)\n"..body..source:sub(finish)
        source = replace(source, "local Sanity = Class(function(self, inst)\n",
            'local fl_rate_cache = rawget(_G, "FL_SERVER_PATCH_RATE_CACHE")\nlocal Sanity = Class(function(self, inst)\n')
        source = replace(source, "    self.inst = inst\n", "    self.inst = inst\n    fl_rate_cache.init_sanity(self)\n")
        source = replace(source, [[    else
        --Always want to update badge]], [[    else
        self._flpatch_sanity_rate.valid = false
        --Always want to update badge]])
        return replace(source, "return Sanity", [[function Sanity:OnRemoveFromEntity()
    fl_rate_cache.remove_sanity(self)
end

return Sanity]])
    end

    local function patch_temperature(source)
        local signature = "function Temperature:OnUpdate(dt, applyhealthdelta)\n"
        local first = locate(source, signature)
        local finish = locate(source, "function Temperature:TransferComponent(newinst)\n", first)
        local body = source:sub(first + #signature, finish - 1)
        body = replace(body, [[    if self.settemp ~= nil or
        self.inst.is_teleporting or
        (self.inst.components.health ~= nil and self.inst.components.health:IsInvincible()) then
        return
    end

]], "")
        body = replace(body, [[    self:SetTemperature(math.clamp(self.current + self.rate * dt, mintemp, maxtemp))

    --applyhealthdelta nil defaults to true
    if applyhealthdelta ~= false and self.inst.components.health ~= nil then
        if self.current < 0 then
            self.inst.components.health:DoDelta(-self.hurtrate * dt, true, "cold")
        elseif self.current > self.overheattemp then
            self.inst.components.health:DoDelta(-(self.overheathurtrate or self.hurtrate) * dt, true, "hot")
        end
    end
end

]], [[    return mintemp, maxtemp
end

Temperature.OnUpdate = fl_rate_cache.temperature(fl_temperature_recalc_rate)

]])
        source = source:sub(1, first - 1).."local function fl_temperature_recalc_rate(self)\n"..body..source:sub(finish)
        source = replace(source, "local Temperature = Class(function(self, inst)\n",
            'local fl_rate_cache = rawget(_G, "FL_SERVER_PATCH_RATE_CACHE")\nlocal Temperature = Class(function(self, inst)\n')
        source = replace(source, "    self.inst = inst\n", "    self.inst = inst\n    fl_rate_cache.init_temperature(self)\n")
        source = replace(source, "function Temperature:IgnoreTags(...)\n",
            "function Temperature:IgnoreTags(...)\n    fl_rate_cache.invalidate_temperature(self.inst)\n")
        return replace(source, "function Temperature:OnRemoveFromEntity()\n",
            "function Temperature:OnRemoveFromEntity()\n    fl_rate_cache.remove_temperature(self)\n")
    end

    -- Per-module tag snapshots share one VM registration budget. No result
    -- caching here: the rate cache independently controls when queries run.
    local query_tags_source = [[local fl_registered_query_budget = rawget(_G, "FL_SERVER_PATCH_QUERY_TAG_BUDGET")
if fl_registered_query_budget == nil then
    fl_registered_query_budget = { used = 0, seen = {} }
    rawset(_G, "FL_SERVER_PATCH_QUERY_TAG_BUDGET", fl_registered_query_budget)
end
local fl_registered_query_nil = {}
local fl_registered_query_cache = setmetatable({}, { __mode = "k" })
local function fl_query_tag_snapshot(tags)
    if tags == nil then return fl_registered_query_nil end
    if type(tags) ~= "table" or getmetatable(tags) ~= nil then return nil end
    local size, count = #tags, 0
    for key, value in next, tags do
        if type(key) ~= "number" or key < 1 or key > size or key % 1 ~= 0
            or type(value) ~= "string" then return nil end
        count = count + 1
    end
    if count ~= size then return nil end
    local snapshot = {}
    for i = 1, size do snapshot[i] = tags[i] end
    return snapshot
end
local function fl_query_tags_same(tags, snapshot)
    if tags == nil then return snapshot == fl_registered_query_nil end
    if type(tags) ~= "table" or getmetatable(tags) ~= nil
        or snapshot == fl_registered_query_nil or #tags ~= #snapshot then return false end
    local count = 0
    for key, value in next, tags do
        if type(key) ~= "number" or key < 1 or key > #snapshot or key % 1 ~= 0
            or value ~= snapshot[key] then return false end
        count = count + 1
    end
    return count == #snapshot
end
local function fl_registered_find(x, y, z, radius, must, cant, oneof)
    local k1, k2, k3 = must or fl_registered_query_nil, cant or fl_registered_query_nil, oneof or fl_registered_query_nil
    local first = fl_registered_query_cache[k1]
    local second = first and first[k2]
    local entry = second and second[k3]
    if entry == nil or not fl_query_tags_same(must, entry.must)
        or not fl_query_tags_same(cant, entry.cant) or not fl_query_tags_same(oneof, entry.oneof) then
        local sm, sc, so = fl_query_tag_snapshot(must), fl_query_tag_snapshot(cant), fl_query_tag_snapshot(oneof)
        -- Unsupported tables use the native parser, including its errors and
        -- metamethods. Do not memoize rejection: a Mod can repair the table.
        if sm == nil or sc == nil or so == nil then
            return TheSim:FindEntities(x, y, z, radius, must, cant, oneof)
        end
        local handle = false
        if fl_registered_query_budget.used < 128 then
            local ok, result = pcall(TheSim.RegisterFindTags, TheSim, must, cant, oneof)
            if ok and type(result) == "number" and result >= 0 and result < 1024 and result % 1 == 0 then
                handle = result
                if not fl_registered_query_budget.seen[result] then
                    fl_registered_query_budget.seen[result] = true
                    fl_registered_query_budget.used = fl_registered_query_budget.used + 1
                end
            end
        end
        entry = { handle = handle, must = sm, cant = sc, oneof = so }
        if first == nil then first = setmetatable({}, { __mode = "k" }); fl_registered_query_cache[k1] = first end
        if second == nil then second = setmetatable({}, { __mode = "k" }); first[k2] = second end
        second[k3] = entry
    end
    if entry.handle ~= false then
        return TheSim:FindEntities_Registered(x, y, z, radius, entry.handle)
    end
    return TheSim:FindEntities(x, y, z, radius, must, cant, oneof)
end

]]

    local function patch_query_tags(source, component)
        local signature, edits
        if component == "builder" then
            signature = "function Builder:EvaluateTechTrees()\n"
            edits = {
                "TheSim:FindEntities(pos.x, pos.y, pos.z, TUNING.RESEARCH_MACHINE_DIST, PROTOTYPER_TAGS, self.exclude_tags)",
            }
        elseif component == "sanity" then
            signature = source:find("local function fl_sanity_recalc_base_rate(self)\n", 1, true)
                and "local function fl_sanity_recalc_base_rate(self)\n" or "function Sanity:Recalc(dt)\n"
            edits = {
                "TheSim:FindEntities(x, y, z, TUNING.SANITY_AURA_SEACH_RANGE, SANITYRECALC_MUST_TAGS, SANITYRECALC_CANT_TAGS)",
            }
        else
            signature = source:find("local function fl_temperature_recalc_rate(self)\n", 1, true)
                and "local function fl_temperature_recalc_rate(self)\n" or "function Temperature:OnUpdate(dt, applyhealthdelta)\n"
            edits = {
                "TheSim:FindEntities(x, y, z, ZERO_DISTANCE, nil, self.ignoreheatertags, UPDATE_SPAWNLIGHT_ONEOF_TAGS)",
                "TheSim:FindEntities(x, y, z, ZERO_DISTANCE, UPDATE_NOSPAWNLIGHT_MUST_TAGS, self.ignoreheatertags)",
            }
        end
        for i = 1, #edits do
            source = replace(source, edits[i], (edits[i]:gsub("TheSim:FindEntities", "fl_registered_find")))
        end
        return replace(source, signature, query_tags_source..signature)
    end

    local function add_component_queries(filename, component, throttle_edit)
        local function transform(source, check_syntax)
            source = source:gsub("\r\n", "\n")
            if query_throttle then
                source = apply_feature(source, filename, "lua_query_throttle", throttle_edit, check_syntax)
            end
            if query_tags then
                source = apply_feature(source, filename, "lua_query_tags",
                    function(text) return patch_query_tags(text, component) end, check_syntax)
            end
            return source
        end
        patches[#patches + 1] = {
            filename = "scripts/"..filename,
            transform = function(source) return transform(source, false) end,
            on_failure = function(reason, filename, original_source)
                if type(original_source) ~= "string" then return nil end
                local candidate = transform(original_source, true)
                return syntax_ok(candidate, filename) and candidate or nil
            end,
        }
    end
    add_component_queries("components/builder.lua", "builder", patch_builder_throttle)
    add_component_queries("components/sanity.lua", "sanity", patch_sanity)
    add_component_queries("components/temperature.lua", "temperature", patch_temperature)
end

if platform_lookup then
    -- Shared by these two modules, private to this VM. Keep a same-VM registry
    -- on loader re-registration; do not reset counts while entities exist.
    local registry = rawget(_G, "FL_SERVER_PATCH_PLATFORMS")
    if registry == nil then
        registry = { live = 0, available = true, listed = setmetatable({}, { __mode = "k" }) }
        rawset(_G, "FL_SERVER_PATCH_PLATFORMS", registry)
    end
    local function patch_platform(source)
        source = replace(source, "local WalkablePlatform = Class(function(self, inst)\n",
            [[local fl_platform_registry = rawget(_G, "FL_SERVER_PATCH_PLATFORMS")
local function fl_platform_removed(inst)
    if fl_platform_registry.listed[inst] then
        fl_platform_registry.listed[inst] = nil
        fl_platform_registry.live = fl_platform_registry.live - 1
    end
end
local WalkablePlatform = Class(function(self, inst)
    if not fl_platform_registry.listed[inst] then
        fl_platform_registry.listed[inst] = true
        fl_platform_registry.live = fl_platform_registry.live + 1
        inst:ListenForEvent("onremove", fl_platform_removed)
    end
]])
        return replace(source, "return WalkablePlatform",
            "fl_platform_registry.ctor = rawget(WalkablePlatform, \"_ctor\")\nreturn WalkablePlatform")
    end
    patches[#patches + 1] = {
        filename = "scripts/components/walkableplatform.lua",
        transform = function(source)
            local ok, candidate = pcall(patch_platform, (source:gsub("\r\n", "\n")))
            local valid = ok and syntax_ok(candidate, "components/walkableplatform.lua")
            registry.available = not not valid
            if valid then return candidate end
            print("[fl_server_patch] lua_platform_lookup skipped: platform registry source unavailable")
            return source
        end,
        on_failure = function() registry.available = false end,
    }
    patches[#patches + 1] = {
        filename = "scripts/components/map.lua",
        transform = function(source)
            return apply_feature(source:gsub("\r\n", "\n"), "components/map.lua", "lua_platform_lookup",
                function(text)
                    return replace(text, "function Map:GetPlatformAtPoint(pos_x, pos_y, pos_z, extra_radius)\n",
                        [[local fl_platform_registry = rawget(_G, "FL_SERVER_PATCH_PLATFORMS")
function Map:GetPlatformAtPoint(pos_x, pos_y, pos_z, extra_radius)
    if fl_platform_registry.available and fl_platform_registry.live == 0 then
        local platform_class = package.loaded["components/walkableplatform"] or package.loaded["components.walkableplatform"]
        if platform_class == nil or (type(platform_class) == "table"
            and fl_platform_registry.ctor ~= nil and rawget(platform_class, "_ctor") == fl_platform_registry.ctor) then
            return nil
        end
    end
]])
                end, true)
        end,
    }
end
return patches
