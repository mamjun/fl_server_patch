-- Installed before mainfunctions can import constants through UI modules.
-- Stock require still creates the character table with its original keys.
for _, character in ipairs({
    "wilson", "waxwell", "wolfgang", "wx78", "willow", "wendy", "woodie",
    "wickerbottom", "wathgrithr", "webber", "winona", "wortox", "wormwood",
    "warly", "wurt", "walter", "wanda",
}) do
    package.loaded["speech_"..character] = {}
end
package.loaded.strings_stageactor = {}
package.preload.skin_strings = function()
    STRINGS.SKIN_NAMES = { missing = "Thingamabob" }
    STRINGS.SKIN_DESCRIPTIONS = { missing = "This item completely mystifies you." }
end

-- constants adds the default clothing entries. Prefab consults PREFAB_SKINS
-- when registering the global and event asset lists in this VM.
PREFAB_SKINS, PREFAB_SKINS_IDS, PREFAB_SKINS_SHOULD_NOT_SELECT = {}, {}, {}
CLOTHING, BEEFALO_CLOTHING, MISC_ITEMS = {}, {}, {}
EMOTE_ITEMS, IDLEANIMATIONS_ITEMS = {}, {}
ITEM_DISPLAY_BLACKLIST, HIDE_SKIN_DECORATIONS, SKINS_EVENTLOCK = {}, {}, {}
UNLOCKABLE_SKINS, CRAFTING_RECIPE_UNLOCKED_SKIN, SKINOVERRIDES = {}, {}, {}
ENTITLEMENTLOOKUPS = { PSN = {} }
for _, module in ipairs({
    "prefabskins", "clothing", "beefalo_clothing", "misc_items", "emote_items",
    "idleanimations_items", "item_blacklist", "entitlementlookups",
}) do
    package.loaded[module] = true
end

-- The bootstrap has no gameplay entities or mod actions to register.
ACTIONS, ACTION_IDS, ACTION_MOD_IDS = {}, {}, {}
ACTIONS_BY_ACTION_CODE, MOD_ACTIONS_BY_ACTION_CODE = {}, {}
AllRecipes = {}
package.loaded.actions = true
package.loaded.recipes = true
