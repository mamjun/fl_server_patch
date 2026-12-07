"""Filter the shared server-Mod getter and cache it for one loading lifecycle.

Only mods.lua is changed. Local component actions keep their original writers.
"""

ORIGINAL = '''function ModWrangler:GetEnabledServerModNames()
	local server_mods = {}
	if IsNotConsole() then
		local mod_names = KnownModIndex:GetServerModNames()
		for _,modname in pairs(mod_names) do
			if KnownModIndex:IsModEnabled(modname) or KnownModIndex:IsModForceEnabled(modname) then
				local modinfo = KnownModIndex:GetModInfo(modname)
				if modinfo ~= nil then
					if not modinfo.client_only_mod then
						table.insert(server_mods, modname)
					end
				else
					table.insert(server_mods, modname)
				end
			end
		end
	end
	return server_mods
end

'''

REPLACEMENT = '''function ModWrangler:GetEnabledServerModNames()
    if self.fl_enabled_server_mod_names ~= nil then
        return self.fl_enabled_server_mod_names
    end
    -- Before LoadMods establishes the list, return a fresh provisional result.
	local server_mods = {}
	if IsNotConsole() then
		local mod_names = KnownModIndex:GetServerModNames()
		for _,modname in pairs(mod_names) do
			if KnownModIndex:IsModEnabled(modname) or KnownModIndex:IsModForceEnabled(modname) then
				local modinfo = KnownModIndex:GetModInfo(modname)
                if modinfo ~= nil and not modinfo.client_only_mod
                    and modinfo.all_clients_require_mod == true then
                    table.insert(server_mods, modname)
                end
			end
		end
	end
	return server_mods
end

'''

def patch_mods(text, replace_once):
    text = replace_once(text, ORIGINAL, REPLACEMENT, "server mod filtered cached getter")
    anchor = "function ModWrangler:LoadMods(worldgen)\n"
    text = replace_once(text, anchor, anchor + """    -- A new loading lifecycle replaces the old list; do not mutate old readers.
    self.fl_enabled_server_mod_names = not MODS_ENABLED and {} or nil
""", "server mod cache reset on load")
    anchor = "\tKnownModIndex:ApplyConfigOptionOverrides(mod_overrides)\n"
    return replace_once(text, anchor, anchor + """    -- After metadata/config calls, before native registration and Mod scripts.
    -- Early getter calls do not cache, so this is the one publication point.
    self.fl_enabled_server_mod_names = self:GetEnabledServerModNames()
""", "server mod cache establish before initialization")
