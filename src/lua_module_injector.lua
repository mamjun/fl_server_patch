-- Internal batch interface: install(native_bind, {{filename=..., transform=...}, ...}).
-- Optional reload=true retains a target for subsequent loads; on_failure is
-- called for transform/compile failures before the original source is compiled.
-- A returned source string asks native code to retry that source once.
-- Non-syntax failures pass original_source=nil and must degrade immediately.
-- Register once per VM before target loads. Native code filters file names and
-- invokes dispatch only for a target, before compilation and bytecode lookup.
local bind, patches = ...
local entries, failures, arguments = {}, {}, {}
local function path(name)
    return (name:gsub("\\", "/"):gsub("^@", ""):gsub("^scripts/", ""))
end
for i = 1, #patches do
    local patch = patches[i]
    local filename = path(patch.filename)
    if entries[filename] then
        error("duplicate Lua source transform: "..filename)
    end
    entries[filename] = patch
    failures[filename] = patch.on_failure
    arguments[#arguments + 1] = filename
    arguments[#arguments + 1] = not not patch.reload
end
local function dispatch(filename, source)
    local name = path(filename)
    local entry = entries[name]
    if not entry.reload then entries[name] = nil end
    return entry.transform(source)
end
local function failed(filename, reason, original_source)
    local callback = failures[path(filename)]
    if callback then return callback(reason, filename, original_source) end
end
bind(dispatch, failed, unpack(arguments))
return true
