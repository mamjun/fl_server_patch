#pragma once
#include "diagnostics.hpp"
#include <cstddef>
#include <cstdint>
namespace fl_server_patch::po_source {
inline constexpr char bootstrap[]=R"FL_PO(-- Build one entry for the shared compile-before-source-transform registry.
-- Native cache_get restores a real Lua table from the retained string map.
-- scripts.zip size/mtime controls freshness; no executable cache or VM dumps.
local cache_get, cache_put = ...
local getenv = getfenv
local print = print
local bootstrap_environment = getenv(1)
local protected = pcall
local sub, find, gsub = string.sub, string.find, string.gsub
local meta = getmetatable
local io_open, io_lines = io.open, io.lines

local function prepare(environment, class)
    -- Custom environments may replace parser helpers and filesystem functions.
    -- The injected locals remain nil and the original parser body runs normally.
    if environment ~= bootstrap_environment then return end
    local original, convert = class.LoadPOFile, class.ConvertEscapeCharactersToRaw
    if getenv(original) ~= environment or getenv(convert) ~= environment then return end
    local function compatible(self, lang)
        return type(self)=="table" and type(lang)=="string"
            and self.ConvertEscapeCharactersToRaw==convert
            and type(self.languages)=="table" and meta(self.languages)==nil
            and string.find==find and string.gsub==gsub and string.sub==sub
            and io.open==io_open and io.lines==io_lines
    end
    local function read(self,fname,lang)
        if type(fname)~="string" or not compatible(self,lang) then
            return false
        end
        local ok, path = protected(resolvefilepath,fname)
        if not ok or type(path)~="string" then return false end
        local got, strings, key=protected(cache_get,path)
        if got and strings then
)FL_PO"
#if FL_SERVER_PATCH_DIAGNOSTICS
R"FL_PO(            print("Translator:LoadPOFile - loading file: "..path)
)FL_PO"
#endif
R"FL_PO(            self.languages[lang]=strings
            self.defaultlang=lang
            return true
        end
        return false, got and key or nil
    end
    local function write(self,lang,key)
        if compatible(self,lang) then
            protected(cache_put,key,self.languages[lang])
        end
    end
    return read, write
end

-- Called once per translator execution, including explicit same-VM reloads.
FL_SERVER_PATCH_PO_CACHE = prepare

local function replace_once(source, old, new)
    local first, last = find(source, old, 1, true)
    if not first or find(source, old, last + 1, true) then
        error("PO cache source edit requires one anchor: "..old)
    end
    return sub(source, 1, first - 1)..new..sub(source, last + 1)
end

return {
    filename = "scripts/translator.lua",
    reload = true,
    transform = function(source)
        source = gsub(source, "\r\n", "\n")
        local declaration = "function Translator:LoadPOFile(fname,lang)"
        source = replace_once(source, declaration, [[local fl_po_read, fl_po_write
]]..declaration.."\n"..[[
    local fl_po_key
    if fl_po_read then
        local fl_po_hit
        fl_po_hit, fl_po_key = fl_po_read(self, fname, lang)
        if fl_po_hit then return end
    end]])
        local publish = "\tself.languages[lang] = strings\n\tself.defaultlang = lang\nend"
        source = replace_once(source, publish, [[
	self.languages[lang] = strings
	self.defaultlang = lang
    if fl_po_key and fl_po_write then fl_po_write(self, lang, fl_po_key) end
end]])
        local instance = "LanguageTranslator = Translator()"
        return replace_once(source, instance, [[local fl_po_factory = FL_SERVER_PATCH_PO_CACHE
if fl_po_factory then
    fl_po_read, fl_po_write = fl_po_factory(getfenv(1), Translator)
end
]]..instance)
    end,
}
)FL_PO";
struct Reference {std::size_t at, displacement, size;};
inline constexpr std::int16_t tolstring_bytes[]={243,15,30,250,65,84,65,137,244,85,72,137,253,83,72,137,211,232,-1,-1,-1,-1,131,120,8,4,72,137,198,117,33,72,139,6,72,133,219,116,10,72,139,64,16,72,137,3,72,139,6,72,131,192,24,91,93,65,92,195,102,15,31,68,0,0,72,137,239,232,-1,-1,-1,-1,133,192,116,60,128,189,192,0,0,0,0,116,14,72,139,69,32,72,139,72,112,72,57,72,120,115,21,68,137,230,72,137,239,232,-1,-1,-1,-1,72,137,198,235,172,15,31,68,0,0,72,137,239,232,-1,-1,-1,-1,235,225,102,15,31,68,0,0,49,192,72,133,219,116,166,72,199,3,0,0,0,0,235,157};
inline constexpr Reference tolstring_refs[]={{17,1,5},{67,1,5},{105,1,5},{123,1,5}};
inline constexpr std::int16_t pushlstring_bytes[]={243,15,30,250,85,83,72,137,251,72,131,236,24,128,191,192,0,0,0,0,116,14,72,139,71,32,72,139,72,112,72,57,72,120,115,44,72,139,107,16,72,137,223,232,-1,-1,-1,-1,72,137,69,0,199,69,8,4,0,0,0,72,131,67,16,16,72,131,196,24,91,93,195,102,15,31,132,0,0,0,0,0,72,137,84,36,8,72,137,52,36,232,-1,-1,-1,-1,72,139,84,36,8,72,139,52,36,235,187};
inline constexpr Reference pushlstring_refs[]={{43,1,5},{89,1,5}};
}
