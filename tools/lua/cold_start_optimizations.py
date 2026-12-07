"""Select the headless entry after the shared loader and runtime modules."""

from textwrap import indent


def edits(mods_source, minimal_main, minimal_data):
    # If the mods transform failed while loading the shared prefix, continue
    # directly into the ordinary main with its original global environment.
    frontend = 'require("frontend")\n'
    branch = ('if FL_SERVER_PATCH_STARTUP_LUA.cold_start then\n'
              + minimal_main.rstrip() + '\nreturn\nend\n' + frontend)

    start = "        self.currentlyloadingmod = mod.modname\n"
    stop = "        self.currentlyloadingmod = nil\n"
    begin = mods_source.index(start)
    block = mods_source[begin:mods_source.index(stop, begin) + len(stop)]
    guarded = "        if not startup_skip_scripts then\n" + "".join(
        "    " + line for line in block.splitlines(keepends=True)) + "        end\n"
    # The game selects its dedicated locale before loading its PO dictionary.
    # Keep that selection for modinfo and the advertised language tag.
    locale = 'LOC.SetCurrentLocale(GetCurrentLocale())'
    untranslated = locale + """
if FL_SERVER_PATCH_STARTUP_LUA.cold_start then
    FL_SERVER_PATCH_STARTUP_LUA.first_main_no_po = true
    return
end"""
    translate = '\nTranslateStringTable( STRINGS )\n'
    translate_if_loaded = ('\nif not FL_SERVER_PATCH_STARTUP_LUA.first_main_no_po then'
                           + '\n    TranslateStringTable(STRINGS)\nend\n')
    create = '\t\t\tlocal env = CreateEnvironment(modname,  self.worldgen)'
    metadata = """\t\t\tlocal env
\t\t\tif startup_cold_start then
\t\t\t\tenv = { modname = modname, postinitfns = {}, postinitdata = {} }
\t\t\telse
\t\t\t\tenv = CreateEnvironment(modname, self.worldgen)
\t\t\tend"""
    # Compile every module owning cold rules before replacing catalogs. The
    # group activates only if all transforms matched, and the compiled mods,
    # language and gamelogic chunks are reused by their later require calls.
    shared = 'require("mainfunctions")\n'
    first_data = """local function cold_chunk(name)
    local ok, chunk = pcall(loadfn, name)
    if ok then return chunk end
end
local function cold_slots_available()
    for _, name in ipairs({"mods", "languages/language", "gamelogic"}) do
        if package.preload[name] ~= nil or package.loaded[name] ~= nil then return false end
    end
    return true
end
local cold_mods_chunk, cold_language_chunk, cold_gamelogic_chunk
if cold_slots_available() then
    cold_mods_chunk = cold_chunk("mods")
    cold_language_chunk = cold_chunk("languages/language")
    cold_gamelogic_chunk = cold_chunk("gamelogic")
end
-- A wrapped file loader can register a module while preparing these chunks.
local cold_preloaded = FL_SERVER_PATCH_STARTUP_LUA.finish_cold_preload(
    cold_mods_chunk and cold_slots_available() and cold_mods_chunk,
    cold_language_chunk, cold_gamelogic_chunk)
if cold_preloaded then
    package.preload.mods = cold_mods_chunk
    package.preload["languages/language"] = cold_language_chunk
    package.preload.gamelogic = function(...)
        package.preload.gamelogic = nil
        return cold_gamelogic_chunk(...)
    end
end
if cold_preloaded then
""" + indent(minimal_data.rstrip(), "    ") + '\nend\n' + shared
    clear_preload = """require("languages/language")
if cold_preloaded and package.preload.mods == cold_mods_chunk then package.preload.mods = nil end
if cold_preloaded and package.preload["languages/language"] == cold_language_chunk then
    package.preload["languages/language"] = nil
end
cold_mods_chunk = nil
cold_language_chunk = nil
"""
    return {
        'main': [('first instance gameplay catalogs', shared, first_data),
                 ('release prefetched cold modules',
                  'require("languages/language")\n', clear_preload),
                 ('skip empty first translation', translate, translate_if_loaded),
                 ('minimal dedicated main', frontend, branch)],
        'languages/language': [('first instance locale without PO', locale, untranslated)],
        'mods': [('first instance mod metadata', create, metadata),
                 ('skip inactive mod main calls', block, guarded)],
    }
