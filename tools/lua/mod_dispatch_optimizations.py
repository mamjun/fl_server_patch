"""Component action indexing and event snapshot source recipes."""

def rule(label, old, new):
    return dict(label=label, old=old, new=new, count=1)


DISPATCH_OLD = '''            --make a copy list of all callbacks first in case
            --listener tables become altered in some handlers
            local tocall = {}
            for entity, fns in pairs(listeners) do
                for i, fn in ipairs(fns) do
                    table.insert(tocall, fn)
                end
            end
            for i, fn in ipairs(tocall) do
                fn(self, data)
            end'''

DISPATCH_NEW = '''            local snapshots = self._fl_event_callbacks
            if snapshots == nil then
                snapshots = {}
                self._fl_event_callbacks = snapshots
            end
            local tocall = snapshots[event]
            if tocall == nil then
                tocall = {}
                for entity, fns in pairs(listeners) do
                    for i, fn in ipairs(fns) do
                        tocall[#tocall + 1] = fn
                    end
                end
                snapshots[event] = tocall
            end
            -- Mutations drop the cached reference, never alter this active list.
            for i = 1, #tocall do
                tocall[i](self, data)
            end'''

EDITS = {
    "componentactions": [
        rule("component action reverse index state",
             "local MOD_ACTION_COMPONENT_IDS = {}\n",
             "local MOD_ACTION_COMPONENT_IDS = {}\nlocal FL_MOD_ACTIONS_BY_COMPONENT = {}\n"),
        rule("component action reverse index registration",
             "    MOD_ACTION_COMPONENT_IDS[modname][component] = #MOD_ACTION_COMPONENT_NAMES[modname]\n",
             '''    local id = #MOD_ACTION_COMPONENT_NAMES[modname]
    MOD_ACTION_COMPONENT_IDS[modname][component] = id
    local modids = FL_MOD_ACTIONS_BY_COMPONENT[component]
    if modids == nil then
        modids = {}
        FL_MOD_ACTIONS_BY_COMPONENT[component] = modids
    end
    modids[modname] = id
'''),
        rule("component action indexed dispatch",
             '''    for modname, idmap in pairs(MOD_ACTION_COMPONENT_IDS) do
        id = idmap[name]
        if id ~= nil then''',
             '''    local modids = FL_MOD_ACTIONS_BY_COMPONENT[name]
    if modids ~= nil then
        for modname, id in pairs(modids) do'''),
        rule("component action indexed removal",
             '''    if self.modactioncomponents ~= nil then
        for modname, cmplist in pairs(self.modactioncomponents) do
            id = CheckModComponentIds(self, modname)[name]
            for i, v in ipairs(cmplist) do
                if v == id then
                    table.remove(cmplist, i)
                    if self.actionreplica ~= nil then
                        self.actionreplica.modactioncomponents[modname]:set(cmplist)
                    end
                    break
                end
            end
        end
    end''',
             '''    local held = self.modactioncomponents
    local candidates = held and FL_MOD_ACTIONS_BY_COMPONENT[name]
    if candidates then
        for modname, modid in pairs(candidates) do
            local cmplist = held[modname]
            if cmplist then
                for i, v in ipairs(cmplist) do
                    if v == modid then
                        table.remove(cmplist, i)
                        if self.actionreplica ~= nil then
                            self.actionreplica.modactioncomponents[modname]:set(cmplist)
                        end
                        break
                    end
                end
            end
        end
    end'''),
        rule("component action indexed membership",
             '''    if self.modactioncomponents ~= nil then
        for modname, cmplist in pairs(self.modactioncomponents) do
            id = CheckModComponentIds(self, modname)[name]
            if id ~= nil then
                for i, v in ipairs(cmplist) do
                    if v == id then
                        return true''',
             '''    local held = self.modactioncomponents
    local candidates = held and FL_MOD_ACTIONS_BY_COMPONENT[name]
    if candidates then
        for modname, modid in pairs(candidates) do
            local cmplist = held[modname]
            if cmplist then
                for _, v in ipairs(cmplist) do
                    if v == modid then
                        return true'''),
    ],
    "entityscript": [
        rule("invalidate event snapshot on listen",
             "    AddListener(source.event_listeners, event, self, fn)\n",
             '''    AddListener(source.event_listeners, event, self, fn)
    if source._fl_event_callbacks ~= nil then
        source._fl_event_callbacks[event] = nil
    end
'''),
        rule("invalidate event snapshot on remove",
             "    RemoveListener(source.event_listeners, event, self, fn)\n",
             '''    RemoveListener(source.event_listeners, event, self, fn)
    if source._fl_event_callbacks ~= nil then
        source._fl_event_callbacks[event] = nil
    end
'''),
        rule("release own snapshots on bulk cleanup",
             "function EntityScript:RemoveAllEventCallbacks()\n",
             "function EntityScript:RemoveAllEventCallbacks()\n    self._fl_event_callbacks = nil\n"),
        rule("invalidate source snapshots on bulk cleanup",
             "                        listeners[self] = nil\n",
             '''                        listeners[self] = nil
                        if source._fl_event_callbacks ~= nil then
                            source._fl_event_callbacks[event] = nil
                        end
'''),
        rule("reuse immutable event callback snapshot", DISPATCH_OLD, DISPATCH_NEW),
    ],
}



def patch(module, text, replace_once):
    for edit in EDITS[module]:
        text = replace_once(text, edit["old"], edit["new"], edit["label"])
    return text
