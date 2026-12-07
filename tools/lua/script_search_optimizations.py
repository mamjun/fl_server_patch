"""Independent local transforms for the custom script searcher."""

ORIGINAL = r'''local loadfn = function(modulename)
    local errmsg = ""
    local modulepath = string.gsub(modulename, "[%.\\]", "/")
    for path in string.gmatch(package.path, "([^;]+)") do
		local pathdata = manifest_paths[path]
		if not pathdata then
			pathdata = {}
			local manifest, matches = string.gsub(path, MODS_ROOT.."([^\\]+)\\scripts\\%?%.lua", "%1", 1)
			if matches == 1 then
				pathdata.manifest = manifest
			end
			manifest_paths[path] = pathdata
		end
        local filename = string.gsub(string.gsub(path, "%?", modulepath), "\\", "/")
		local result = kleiloadlua(filename, pathdata.manifest, "scripts/"..modulepath..".lua")
		if result then
			local filetime = TheSim:GetFileModificationTime(filename)
			RequiredFilesForReload[filename] = filetime
			return result
		end
        errmsg = errmsg.."\n\tno file '"..filename.."' (checked with custom loader)"
    end
  	return errmsg
end
table.insert(package.loaders, 2, loadfn)'''

GROUPS = {
    "script_search_path_cache": [
        (
            "cache normalized path template",
            '''		if not pathdata then
			pathdata = {}
''',
            '''		if not pathdata then
			pathdata = { template = string.gsub(path, "\\\\", "/") }
''',
        ),
        (
            "reuse normalized path template",
            '        local filename = string.gsub(string.gsub(path, "%?", modulepath), "\\\\", "/")\n',
            '        local filename = string.gsub(pathdata.template, "%?", modulepath)\n',
        ),
    ],
    "script_search_script_path": [
        (
            "reuse per-search script path",
            '    local modulepath = string.gsub(modulename, "[%.\\\\]", "/")\n',
            '    local modulepath = string.gsub(modulename, "[%.\\\\]", "/")\n'
            '    local scriptpath = "scripts/"..modulepath..".lua"\n',
        ),
        (
            "pass reused script path",
            'kleiloadlua(filename, pathdata.manifest, "scripts/"..modulepath..".lua")',
            "kleiloadlua(filename, pathdata.manifest, scriptpath)",
        ),
    ],
    "script_search_deferred_errors": [
        (
            "defer missing path storage",
            '    local errmsg = ""\n',
            "    local missing_paths\n    local missing_count = 0\n",
        ),
        (
            "defer missing path formatting",
            r'''        errmsg = errmsg.."\n\tno file '"..filename.."' (checked with custom loader)"''',
            """        if missing_paths == nil then missing_paths = {} end
        missing_count = missing_count + 1
        missing_paths[missing_count] = filename""",
        ),
        (
            "build missing path message once",
            "\treturn errmsg",
            r'''	if missing_paths == nil then return "" end
	for i = 1, missing_count do
		missing_paths[i] = "\n\tno file '"..missing_paths[i].."' (checked with custom loader)"
	end
	return table.concat(missing_paths)''',
        ),
    ],
}


def patch_group(group: str, text: str, replace_once) -> str:
    for label, old, new in GROUPS[group]:
        text = replace_once(text, old, new, label)
    return text
