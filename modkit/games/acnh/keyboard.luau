-- The game's keyboard (3.0.3), as its sequences use it (FriendListSeq, MenuChatSeq). What is under it has to wait: see
-- screen.prompt
local acnh = require("@acnh")

local keyboard = {}

local KIND, MOST = 8, 32 -- the chat's, which has nothing around it, and its letters
-- The number pad: the Gyroid's kind (SwkbdSeq's table of them, at 0x5635a28), with nothing around it either. The keyboard's
-- max is ours, what "As Much As Possible" types; the bank's kinds have 9 digits at most
local NUMBER_KIND, MOST_NUMBER = 22, 999999999

local types = acnh.define({
    MenuSequences = { fields = { uiLoad = "0x18 UILoad*", keyboard = "0x70 SwkbdSeq*" } },
    UILoad = { fields = { state = "0x30 s32", job = "0x38 ptr" } }, -- the thread that loads menus (ThreadMgr::createInstance)
    SwkbdSeq = {
        fields = {
            kind = "0x9fc s32", skips = "0xa00 s32", capacity = "0xa04 s32", unkA08 = "0xa08 s32", unkA0C = "0xa0c u16",
            unkA10 = "0xa10 s32", unkA14 = "0xa14 u64", unkA1C = "0xa1c u64", unkA24 = "0xa24 s32", unkA28 = "0xa28 s32",
        },
        methods = { deactivate = "0x3269590 void()" },
        virtuals = { isPlaying = "0xe0 bool()", isClosed = "0xe8 bool()", isIdle = "0xf0 bool()" },
    },
    KeyboardMgr = {
        fields = {
            parts = "0x20 KeyboardParts*", mode = "0x38 s32", digits = "0x468 ptr", length = "0x474 s32", limit = "0x490 s32",
            isShown = "0x498 bool", first = "0xa68 ptr", firstLength = "0xbdc s32", most = "0xf7c s32", capped = "0xf80 bool",
        },
        methods = { text = "0x31fc1e0 ptr()" }, -- mode: 0 letters, 1 digits
    },
    KeyboardParts = { fields = { dialogs = "0x528 KeyboardDialogs*", decision = "0x6e0 KeyboardDecision*", limit = "0x710 s32" } },
    KeyboardDialogs = { fields = { first = "0x20 KeyboardDialog*", none = "0x38 KeyboardDialog" } },
    KeyboardDialog = { size = 0x10, fields = { next = "0x0 ptr" } },
    KeyboardDecision = { fields = { keys = "0x8 KeyboardKeys*" } },
    KeyboardKeys = { fields = { isClosing = "0x15f0 bool" }, virtuals = { isCancelled = "0x0 bool()" } },
})

local run = game.run
local asking -- { options, done, player, step }

local function sequence()
    local menus = types.MenuSequences.instance()
    return menus and menus.keyboard
end

-- As it is when there is nothing over the keys
local function keysOf(made)
    local parts = made.parts
    local dialogs, decision = parts.dialogs, parts.decision
    return if dialogs.first == dialogs.none and decision then decision.keys else nil
end

-- What is typed on the number pad, at most what is asked: nil when nothing is
local function numberOf(made)
    local typed = if made.mode == 1 and made.length > 0 then tonumber(mem.utf16(made.digits, made.length)) else nil
    return typed and math.min(typed, asking.most)
end

local steps = {}

function steps.wake(keys)
    keys.player = asking.player
    keys.context:activate(keys)
    keys.page:wake(0)
    return "appear"
end

function steps.appear(keys)
    if not keys:isIdle() then
        return "appear"
    end
    keys.kind, keys.capacity = if asking.most then NUMBER_KIND else KIND, asking.letters + 1
    keys.skips, keys.unkA08, keys.unkA0C, keys.unkA10, keys.unkA14, keys.unkA1C, keys.unkA24, keys.unkA28 = 0, 0, 0, 0, 0, 0, 0, 0
    keys:requestAppear()
    local text = asking.options.text or ""
    local made = types.KeyboardMgr.instance()
    if made and made.first ~= 0 and text ~= "" and not asking.most then
        made.firstLength = math.min(utf8.len(text) or 0, asking.letters)
        mem.setutf16(made.first, made.firstLength + 1, text)
    end
    return "play"
end

function steps.play(keys)
    local made = keys:isPlaying() and types.KeyboardMgr.instance()
    if not made then
        if asking.played then -- it closed itself: B with nothing typed
            asking.said = nil
            return "close"
        end
        return "play"
    end
    asking.played = true
    made.limit, made.parts.limit = asking.letters, asking.letters -- to confirm, to type
    if asking.most then
        made.most, made.capped = asking.most, true
    end
    local its = keysOf(made)
    if not its or not (its.isClosing or its:isCancelled()) or not made.isShown then
        return "play"
    end
    asking.said = if its:isCancelled() then nil
        elseif asking.most then numberOf(made)
        elseif made.mode == 0 then mem.utf16(made:text(), MOST)
        else nil
    keys:requestCloseAndReturnFocus()
    return "close"
end

function steps.close(keys)
    -- It waits for the menus' loads to be done (cWaitDisappear_Exec), with a state that only one has set: none is
    -- loading, so it goes on as it does then
    local loads = types.MenuSequences.instance().uiLoad
    if keys:state() == "waitDisappear" and loads.job == 0 then
        keys:requestState("disappear")
    end
    if not keys:isClosed() then
        return "close"
    end
    keys:deactivate()
    local done, said = asking.done, asking.said
    asking = nil
    if game.isLoaded(done) then
        run(done, said)
    end
    return nil
end

-- A text of the player's: `text`, what it is first, `letters`, how many at most (32). done(text), nil when they do not say
-- one. With `max`, a number on the number pad instead, up to it (999,999,999). false when it is in use
function keyboard.ask(options, player, done)
    local keys = sequence()
    if asking or not keys or not keys:isClosed() then
        return false
    end
    local most = options.max and math.clamp(math.floor(options.max), 0, MOST_NUMBER)
    local letters = if most then #tostring(most) else math.clamp(options.letters or MOST, 1, MOST)
    asking = { options = options, done = done, player = player, letters = letters, most = most, step = "wake" }
    return true
end

-- While it asks for a number: what is typed so far, nil when nothing is
function keyboard.typed()
    local made = asking and asking.most and asking.played and types.KeyboardMgr.instance()
    return made and numberOf(made)
end

game.onFrame(function()
    if not asking then
        return
    end
    local keys = sequence()
    if not keys then
        local done = asking.done
        asking = nil
        return game.isLoaded(done) and run(done, nil)
    end
    local step = steps[asking.step](keys)
    if asking and step then
        asking.step = step
    end
end)

return keyboard
