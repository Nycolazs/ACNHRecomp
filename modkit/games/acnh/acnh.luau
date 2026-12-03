-- Animal Crossing: New Horizons 3.0.3. Addresses and layouts: tools/gen_types.py's.
if game.version ~= "3.0.3" then
    error(`@acnh knows 3.0.3, this is {game.version}`)
end

local struct = require("@struct")
local data = require("@acnh/types-3.0.3")

local classes = data.classes
local types = struct(classes)
local acnh = { types = types }

-- A mod's own classes, which can use the game's: see @struct. One that adds to a game's with an instance has
-- instance() too, which gives it as the one it adds to
function acnh.define(defs)
    local made
    for name, def in defs do
        local offset = data.instances[name]
        if offset and not def.base and not (def.lua and def.lua.instance) then
            def.lua = table.clone(def.lua or {})
            def.lua.instance = function()
                local address = mem.read("u64", game.base + offset)
                return if address ~= 0 then made[name](address) else nil
            end
        end
    end
    made = struct(defs, types)
    return made
end

-- The address of a function, vtable or global, by its name
function acnh.address(name)
    return game.base + (data.symbols[name] or error(`no symbol {name}`, 2))
end

local hashes = {}

-- The CRC32 the game has instead of a text: a parameter table's .hshCstringRef
function acnh.hash(text)
    local hash = hashes[text]
    if not hash then
        hash = 0xffffffff
        for i = 1, #text do
            hash = bit32.bxor(hash, string.byte(text, i))
            for _ = 1, 8 do
                hash = bit32.bxor(bit32.rshift(hash, 1), if bit32.btest(hash, 1) then 0xedb88320 else 0)
            end
        end
        hash = bit32.bnot(hash)
        hashes[text] = hash
    end
    return hash
end

-- ---- classes -----------------------------------------------------------------------------------------------------

local byVtable = {}
for name, class in classes do
    class.lua = {}
    if class.vtable then
        byVtable[class.vtable] = name
    end
end

-- A class with states, "0 init <enter>,<update>,<exit>;...", has enterInit and so on (a "v" before a virtual's offset),
-- and an enum of their names
local function readStates(name, class)
    class.virtuals = class.virtuals or {}
    local values, names = {}, {}
    for _, text in string.split(class.states, ";") do
        local index, label, functions = string.match(text, "^(%d+) (%w+) (.*)$")
        index = tonumber(index)
        values[label], names[index] = index, label
        local suffix = string.gsub(label, "^%l", string.upper)
        for i, at in string.split(functions, ",") do
            local kind = if i == 1 then "enter" elseif i == 2 then "update" else "exit"
            local virtual = string.match(at, "^v(.*)$")
            if at ~= "" then
                local methods = if virtual then class.virtuals else class.own
                methods[kind .. suffix] = `0x{virtual or at} void({if i == 3 then name .. "State" else ""})`
            end
        end
    end
    classes[name .. "State"] = { enum = "s32", values = values }
    return { values = values, names = names }
end

local NO_REQUEST, NO_ITEM = -1, 0xfffe

local function addStates(name, class)
    local states
    local function read()
        if not states then
            states = readStates(name, class)
        end
        return states
    end

    -- Most are never looked at
    class.own = setmetatable({}, {
        __index = function(own, key)
            setmetatable(own, nil)
            read()
            return own[key]
        end,
    })
    local function machineOf(self)
        return (if class.machine then self[class.machine] else self).stateMachine
    end
    function class.lua.state(self)
        local index = machineOf(self).currentState
        return read().names[index] or index
    end
    local function stateOf(label)
        return read().values[label] or error(`{label} is no state of {name}`, 3)
    end
    function class.lua.changeState(self, label)
        machineOf(self):changeState(stateOf(label))
    end
    -- A sequence's own way: at its next update; false when it already goes to another
    function class.lua.requestState(self, label)
        local state = stateOf(label)
        local free = self.requests[self.requestSlot] == NO_REQUEST
        if free then
            self.requests[self.requestSlot] = state
        end
        return free
    end
end

for name, class in table.clone(classes) do
    if class.states then
        addStates(name, class)
    end
end

-- types.SaveMgr.instance(): nil before the game makes it
for name, offset in data.instances do
    classes[name].lua.instance = function()
        local address = mem.read("u64", game.base + offset)
        return if address ~= 0 then types[name](address) else nil
    end
end

local typeInfos = {}
local derived = {} -- by class, by vtable: the game's answer is always the same

-- Whether an actor, control, page or sequence is of a class or derives from it
function acnh.is(object, class)
    local known = derived[class]
    if not known then
        known = {}
        derived[class] = known
    end
    local vtable = mem.read("u64", object)
    local is = known[vtable]
    if is ~= nil then
        return is
    end
    local info = typeInfos[class]
    if not info then
        local get = classes[class] and classes[class].rtti or error(`no type info for {class}`, 2)
        info = game.call(game.base + get, "p(p)", 0)
        typeInfos[class] = info
    end
    local root = classes[class]
    while root.base do
        root = classes[root.base]
    end
    -- Actors and their parts do not have it first
    is = game.call(mem.read("u64", vtable + (root.typeInfo or 0)), "b(pp)", object, info)
    known[vtable] = is
    return is
end

-- A control, page or sequence as what it is, the nearest class with a name: a Control becomes an AppUniteBtnCtrl
function acnh.cast(object)
    local vtable = mem.read("u64", object)
    local class = byVtable[vtable - game.base]
    if not class then
        local sequence = acnh.is(object, "SequenceBase") and "SequenceBase" or acnh.is(object, "Sequence") and "Sequence"
        class = sequence or types.Control(object):getClassInfo():text()
    end
    return types[class](object)
end

local strings = {}

-- A Luau string passed for a SafeString*; kept for the next time
function classes.SafeString.coerce(text)
    if type(text) ~= "string" then
        return text
    end
    local at = strings[text]
    if not at then
        at = mem.alloc(0x10 + #text + 1)
        mem.write("u64", at, acnh.address("sead::SafeStringBase<char>::vtable"))
        mem.write("u64", at + 8, at + 0x10)
        for i = 1, #text do
            mem.write("u8", at + 0x10 + i - 1, string.byte(text, i))
        end
        strings[text] = at
    end
    return at
end

-- As UTF-16 in the game's memory, and how many units with the one at its end
function acnh.utf16(text)
    local units = 1
    for _, code in utf8.codes(text) do
        units += if code > 0xffff then 2 else 1
    end
    local at = mem.alloc(units * 2)
    mem.setutf16(at, units, text)
    return at, units
end

local wideStrings = {}

-- As a SafeString
function classes.WideString.coerce(text)
    if type(text) ~= "string" then
        return text
    end
    if not wideStrings[text] then
        local at, units = acnh.utf16(text)
        local string = types.WideString.new()
        string.vtable, string.text, string.capacity = acnh.address("sead::SafeStringBase<char16>::vtable"), at, units
        wideStrings[text] = string
    end
    return wideStrings[text]
end

-- A number passed for a pointer to one
local function coerceNumber(class, field)
    local numbers = {}
    classes[class].coerce = function(value)
        if type(value) ~= "number" then
            return value
        end
        if not numbers[value] then
            numbers[value] = types[class].new()
            numbers[value][field] = value
        end
        return numbers[value]._address
    end
end
coerceNumber("PlayerIndex", "index")
coerceNumber("ItemCount", "count")

function classes.SafeString.lua.text(self)
    return self.stringTop or ""
end

function classes.Name.lua.text(self)
    return self.string:text()
end

-- Cut to what it has room for
classes["FixedSafeString<64>"].lua.set = function(self, text)
    local buffer = self.buffer
    self.vtable = acnh.address("sead::FixedSafeString<64>::vtable")
    mem.write("u64", self._address + 8, buffer._address)
    self.bufferSize = #buffer
    for i = 0, #buffer - 1 do
        buffer[i] = if i < #buffer - 1 then string.byte(text, i + 1) or 0 else 0
    end
end

-- Whether a sequence goes to another state
function classes.SequenceBase.lua.hasRequest(self)
    for i = 0, #self.requests - 1 do
        if self.requests[i] ~= NO_REQUEST then
            return true
        end
    end
    return false
end

-- Whether it is bound to a class's method
function classes.Delegate.lua.calls(self, method)
    return self.method == method:address() and self.methodAdj == 0
end

-- What the popup would show, in order
local list, callback
function classes.CommandSelectSeq.lua.commands(self)
    list = list or types.CommandList.new() -- they are asked about later too
    local commands = {}
    callback = callback or types.CommandCallback.new()
    mem.copy(list.bank._address, classes.SafeString.coerce("CmnSubWin"), types.SafeString.size)
    list.count = 0
    for i = 0, #list.callbacks - 1 do
        list.callbacks[i] = callback
    end
    if self.builder:canBuild() then
        self.builder:build(list)
    end
    for i = 0, list.count - 1 do
        table.insert(commands, list.rows[i])
    end
    return commands
end

-- The sequence that shows it
function classes.CommandSelectSeq.lua.owner(self)
    return acnh.cast(self.builder.object)
end

-- Its Label in the game's ItemUIContextMenu, a row for each: "Wear", "Eat", "PutUnitIcon" (drop)...
function classes.Command.lua.name(self)
    local rows = require("@acnh/tables").ItemUIContextMenu
    return rows and self.command >= 0 and self.command < #rows and rows[self.command].Label or nil
end

-- Played here, not by another of an online session
function classes.PlayerActor.lua.isLocal(self)
    return self.controlledBy == 0
end

local NO_SLOT = -1

-- Takes to the hands what is in a slot of the pockets, nil for nothing: at once, or `animated`
function classes.PlayerActor.lua.hold(self, slot, animated)
    local request = types.PlayerRequest.temp()
    request.common = self.request.common
    if slot then
        request.item = types.Pockets.item(self.index, slot)
    else
        request.item.UniqueID = NO_ITEM
    end
    request.slot, request.shortcut, request.animated = slot or NO_SLOT, true, animated or false
    return self:requestAction("toolChange", request)
end

-- Whether what is on the screen, or the page itself, keeps its input
function classes.InputRoot.lua.isBlocked(self)
    local system = types.UiSystem.instance()
    local contexts = system and system.contexts
    return self.disabled or (contexts ~= nil and bit32.btest(self.contextMask, contexts.mask))
end

local DIRECTIONS = { up = 0, down = 1, left = 2, right = 3 } -- FocusNode's links

-- A move in `direction` from this button focuses another one, or a line of a ui list: its first button, or its last
function classes.BtnPartsCtrl.lua.link(self, direction, target, line, last)
    local index = DIRECTIONS[direction] or error(`{direction} is no direction`, 2)
    if target and not rawget(target, "_address") then
        target:linkFrom(self, index, line or 0, last or false)
    elseif self.focusNode then
        self.focusNode.links[index] = target and target.focusNode
    end
end

-- ---- containers --------------------------------------------------------------------------------------------------

local function iterate(self)
    return function(_, i)
        if i + 1 < #self then
            return i + 1, self[i + 1]
        end
        return nil
    end, nil, -1
end

local function checked(self, i)
    if i % 1 ~= 0 or i < 0 or i >= #self then
        error(`no item {i}`, 3)
    end
    return i
end

local pointers = classes["PtrArray<T>"].lua
pointers.__iter = iterate

function pointers.__len(self)
    return math.max(self.size, 0)
end

function pointers.__item(self, i)
    return self.ptrs[checked(self, i)]
end

-- The values of an array of numbers, in a Luau table
function pointers.values(self)
    local values = {}
    for i, item in self do
        values[i + 1] = item[0]
    end
    return values
end

local swaps = {} -- by address: the game's storage, while it shows a mod's

-- An array of numbers shows these until restore(), which has to come before the game refills it
function pointers.swap(self, values)
    self:restore()
    local swap = swaps[self._address]
    if not swap or swap.room < #values then
        local room = math.max(#values, 64)
        swap = { room = room, items = mem.alloc(room * 8), pointers = mem.alloc(room * 8) }
        swaps[self._address] = swap
    end
    for i, value in values do
        local item = swap.items + (i - 1) * 8
        mem.write("u64", item, value)
        mem.write("u64", swap.pointers + (i - 1) * 8, item)
    end
    swap.size, swap.capacity, swap.own = self.size, self.capacity, mem.read("u64", self._address + 8)
    self.size, self.capacity, self.ptrs = #values, #values, swap.pointers
end

function pointers.restore(self)
    local swap = swaps[self._address]
    if not swap then
        return
    end
    if swap.own and mem.read("u64", self._address + 8) == swap.pointers then
        self.size, self.capacity, self.ptrs = swap.size, swap.capacity, swap.own
    end
    swap.own = nil
end

local list = classes["OffsetList<T>"].lua

function list.__len(self)
    return math.max(self.count, 0)
end

-- In a Luau table, from 1
function list.items(self)
    local items = {}
    local item, offset = getmetatable(self).item, self.offset
    local node = self.startEnd.next
    while node and node ~= self do
        table.insert(items, item.get(node._address - offset))
        node = node.next
    end
    return items
end

local buffer = classes["Buffer<T>"].lua
buffer.__iter = iterate

function buffer.__len(self)
    return math.max(self.size, 0)
end

function buffer.__item(self, i)
    return self.buffer[checked(self, i)]
end

-- How many rows a parameter table has
function classes.Table.lua.rowCount(self)
    if self.orderedCount > 0 then
        return self.orderedCount
    end
    local rows = self.resource and self.resource.rawData
    return if rows then types.FileHeader(rows).rowCount else 0
end

-- ---- the save ----------------------------------------------------------------------------------------------------

local DEFAULT_LOOKUP = 1

-- What a SaveIoNode holds, as a class
function classes.SaveIoNode.lua.payload(self, class)
    local at = self.buffer
    return if at then types[class](at._address + self.payloadOffset) else nil
end

local START_TAG, END_TAG = 0xe, 0xf

-- nil when it is none: a tag's group, type and size of what follows, in bytes
local function tagSize(units, at, limit)
    if units[at] == START_TAG and at + 3 < limit then
        return 4 + units[at + 3] // 2
    end
    return if units[at] == END_TAG then 3 else nil
end

local PLURAL_ONLY = 2 -- an ItemNameText's kind

function classes.SaveItemName.lua.isEmpty(self)
    return self.UniqueID == NO_ITEM
end

-- What the game asks about it: how many it is, how many stack
function classes.SaveItemName.lua.accessor(self)
    local accessor = types.ItemAccessor.temp()
    accessor:init(self)
    return accessor
end

-- Units of UTF-16 as text, without the game's tags
local function plain(units, limit)
    local text, at = {}, 0
    while at < limit and units[at] ~= 0 do
        local unit, tag = units[at], tagSize(units, at, limit)
        if tag then
            at += tag
        elseif unit >= 0xd800 and unit < 0xdc00 then
            table.insert(text, utf8.char(0x10000 + (unit - 0xd800) * 0x400 + units[at + 1] - 0xdc00))
            at += 2
        else
            table.insert(text, utf8.char(unit))
            at += 1
        end
    end
    return table.concat(text)
end

-- As the game writes it
function classes.SaveItemName.lua.name(self)
    local itemName = types.ItemNameText.temp()
    itemName:init(self, acnh.address("itemNameLoader"))
    local form = if itemName.kind == PLURAL_ONLY then itemName.plural else itemName.singular
    return plain(form.text, form.capacity)
end

local MESSAGE_UNITS = 256

-- What a message of the game's UI says, in its language: acnh.message("KeyGuide", "3915"); nil when there is none. Longer
-- ones are cut
function acnh.message(file, label)
    local buffer = types.WideBuffer.temp()
    buffer.vtable = acnh.address("sead::SafeStringBase<char16>::vtable")
    buffer.text, buffer.capacity = mem.temp(MESSAGE_UNITS * 2), MESSAGE_UNITS
    return if types.UIMgr.findMessage(buffer, file, label) then plain(buffer.text, MESSAGE_UNITS) else nil
end

-- Its row of @acnh/tables' ItemParam, of what it is now: a wrapped one is the paper's
function classes.SaveItemName.lua.row(self)
    local items = require("@acnh/tables").ItemParam
    return items and items:find("UniqueID", self:resolvedId())
end

local kinds -- by hash

-- The Label of its ItemKind: "Fish", "Tops", "Money"...
function classes.SaveItemName.lua.kind(self)
    local row, all = self:row(), require("@acnh/tables").ItemKind
    if not row or not all then
        return nil
    end
    if not kinds then
        kinds = {}
        for _, kind in all do
            kinds[acnh.hash(kind.Label)] = kind.Label
        end
    end
    return kinds[row.ItemKind]
end

-- What it says, as the game's files have it: "SP_boc:001"
function classes.TalkMessage.lua.id(self)
    return `{string.match(self.bank:text(), "[^/]*$")}:{self.label:text()}`
end

-- Who says it: the actor its speaker is a part of, the nearest one below it. nil when none
function classes.TalkMessage.lua.speakerActor(self)
    local speaker = self.speaker
    if not speaker then
        return nil
    end
    local at, owner = speaker._address, nil
    for _, actor in acnh.actors() do
        -- shortcut: 0x20000 covers the offsets seen (0x278 to a villager's 0x18a30), raise it for one further in
        local a = actor._address
        if a <= at and at - a < 0x20000 and (not owner or a > owner._address) then
            owner = actor
        end
    end
    return owner
end

local NO_RECIPE, NO_VARIANT = 0x4c7b, 0xffffffff

-- The recipe a card teaches, or makes it: its number
function classes.SaveItemName.lua.recipe(self)
    local card = self:accessor()
    for _, recipe in { card:diyCard(), card:cookingCard(), self:madeBy() } do
        recipe = bit32.band(recipe, 0xffff)
        if recipe ~= NO_RECIPE then
            return recipe
        end
    end
    return nil
end

-- The texture of its icon in the pockets, for ui.texture: one of some 600 for all items
function classes.SaveItemName.lua.icon(self)
    local icons = require("@acnh/tables").ItemMenuIcon
    local row = icons and icons[self:accessor():menuIcon()]
    return row and `Layout_MenuIcon_{row.ResName}`
end

-- The one of the item itself, as catalogs have it
function classes.SaveItemName.lua.picture(self)
    local name = types["FixedSafeString<64>"].temp()
    name:set("")
    self:accessor():picture(name)
    return name:text()
end

-- Whether a catalog lists it, also when it can't be ordered
function classes.SaveItemName.lua.inCatalog(self)
    local kind = self:row()
    kind = kind and kind.ItemCatalogType
    return kind == acnh.hash("Sale") or kind == acnh.hash("NotForSale")
end

-- Whether the player has had it, any of its variants or (`variant`) this one
function classes.SavePlayerOther.lua.hasCataloged(self, item, variant)
    local all, id = self.ItemCollectBit.CollectBitFlag, item:resolvedId()
    if id >= #all or not all[id] then
        return false
    end
    local index = if variant then item:variantIndex() else NO_VARIANT
    return index == NO_VARIANT or self.ItemRemakeCollectBit.CollectBitFlag[index]
end

function classes.SavePlayerOther.lua.hasLearned(self, recipe)
    return self.CraftingRecipeCollect.RecipeCollectBit[recipe]
end

-- Text after the rest, also after its tags; false when there is no room
function classes.TextForm.lua.append(self, text)
    local units, at, capacity = self.text, 0, self.capacity
    if not units then
        return false
    end
    while at < capacity and units[at] ~= 0 do
        at += tagSize(units, at, capacity) or 1
    end
    local more = {}
    for _, code in utf8.codes(text) do
        table.insert(more, code)
    end
    if at + #more >= capacity then
        return false
    end
    table.insert(more, 0)
    for i, unit in more do
        units[at + i - 1] = unit
    end
    return true
end
classes.WideBuffer.lua.append = classes.TextForm.lua.append

-- What is drawn in a control, at any depth, nil when there is none
function classes.PartsCtrl.lua.find(self, name)
    local pane = self.rootPane and self.rootPane.pane
    return pane and pane:find(name)
end

function classes.Pane.lua.moveTo(self, x, y)
    self.translate = vector.create(x, y, self.translate.z)
    self.moved = true
end

-- Around its middle
function classes.Pane.lua.resize(self, scale)
    self.scale = vector.create(scale, scale, 0)
    self.moved = true
end

-- What a picture's black is drawn as, 0 to 255 each; false when the pane has no such color.
-- An animation of it may set it again
function classes.Pane.lua.tint(self, red, green, blue)
    local material = self:materialCount() > 0 and self:material(0)
    if not material or material.floatBlack or material.floatWhite or material.ownsFloats then
        return false
    end
    local black = material.black
    black[0], black[1], black[2] = red, green, blue
    return true
end

-- Another texture in a picture (ui.texture); false when the pane cannot
function classes.Pane.lua.show(self, texture)
    local material = self:materialCount() > 0 and self:material(0)
    local map = material and (material.oddTextures or material.manyTextures) and material.texture
    if not map or map.isCaptured or map.isOwned then
        return false
    end
    map.texture = texture
    return true
end

-- The pockets, in a Luau table: as many as there are, from the first slot, the empty ones too
function classes.SavePlayerItemBaggage.lua.items(self)
    local items = {}
    for _, holder in { self.ItemPocket.ItemHolder, self.ItemBag.ItemHolder } do
        for i = 0, math.min(holder.CurrentUseSize, 20) - 1 do
            table.insert(items, holder.Item[i])
        end
    end
    return items
end

-- The island's SaveLand, nil before a save loads
function acnh.land()
    local mgr = types.SaveMgr.instance()
    local node = mgr and mgr:landNode()
    return node and node:payload("SaveLand")
end

-- The actors in the world that are of a class or derive from it, in a Luau table: "NpcActor"
function acnh.actors(class)
    local found = {}
    local mgr = types.ActorMgr.instance()
    local all = mgr and mgr.actors
    if not all then
        return found
    end
    -- Hundreds, so no call nor view for those that are of another class
    local known, base = class and derived[class] or {}, game.base
    for at = all.actors._address, all.last - 8, 8 do
        local address = mem.read("u64", at)
        local vtable = if address ~= 0 then mem.read("u64", address) else nil
        local is = vtable and (class == nil or known[vtable])
        if is == nil and vtable then
            is = acnh.is(address, class)
        end
        if is then
            local actor = types[byVtable[vtable - base] or class or "ActorBase"](address)
            if not actor.dead then
                table.insert(found, actor)
            end
        end
    end
    return found
end

-- What events of the game do and ask, by the game's names: acnh.actions.ShopBuyDone, acnh.queries.ShopHasBellCount
local function eventClasses(kind)
    return setmetatable({}, {
        __index = function(self, name)
            local vtable = string.match(data.events, `\n{kind}{name} (%x+)\n`) or error(`no event {name}`, 2)
            local full = `EventFlow{kind}{name}`
            local class = acnh.define({ [full] = { base = `EventFlow{kind}`, vtable = tonumber(vtable, 16) } })[full]
            rawset(self, name, class)
            return class
        end,
    })
end
acnh.actions, acnh.queries = eventClasses("Action"), eventClasses("Query")

local paramKinds = {}
for _, kind in { "flag", "integer", "number", "text" } do
    paramKinds[acnh.address(`EventParam::{kind}`)] = kind
end

local function param(event, name)
    for i = 0, event.paramCount - 1 do
        local found = event.params[i]
        if found.name:text() == name then
            return found, paramKinds[found.kind]
        end
    end
    return error(`no parameter {name}`, 3)
end

-- What the event gives one of its parameters, and to have another
for _, class in { "EventFlowAction", "EventFlowQuery" } do
    classes[class].lua.get = function(self, name)
        local found, kind = param(self, name)
        return found[kind]
    end
    classes[class].lua.set = function(self, name, value)
        local found, kind = param(self, name)
        found[kind] = value
    end
end

-- The name of where the game is now: "MarketSmall"
function acnh.stage()
    return types.SafeString(acnh.address("stageName")):text()
end

-- Who plays here: the PlayerActor, nil when there is none yet
function acnh.player()
    for _, player in acnh.actors("PlayerActor") do
        if player:isLocal() then
            return player
        end
    end
    return nil
end

-- Sets the game's clock to { year, month, day, hour?, minute?, second? }: a later day loads the island again, from 5 AM
-- for a new one; an earlier day keeps the island's until it loads
function acnh.setTime(time)
    local clock = types.GameClock.instance()
    local request = clock.request
    request.year, request.month, request.day = time.year, time.month, time.day
    request.hour, request.minute, request.second = time.hour or 0, time.minute or 0, time.second or 0
    clock.requested = true
end

-- Plays a sound of the game by its trigger's name ("CleanedTwinkle"), next frame, as SoundTriggerEmit does: at a
-- position (a vector), or everywhere. False when its list is full
function acnh.playSound(name, position)
    local sound = types.SoundMgr.instance()
    if not sound or not sound.triggers or sound.triggerCount >= sound.triggerRoom then
        return false
    end
    local index = (sound.triggerStart + sound.triggerCount) % sound.triggerRoom
    local trigger = types.SoundTrigger(sound.triggers._address + index * types.SoundTrigger.size)
    trigger.id = -1
    trigger.position = position or vector.zero
    trigger.name:set(name, -1)
    sound.triggerCount += 1
    return true
end

local EMPTY, FILLER = 0xfffe, 0xfffd -- an item's UniqueID for none, and for a cell of another's space
local DROP_LANDING = 1 -- an ItemDrop's state that lands (2 is one that is done)
-- The item on a layer's cell, x and z the field's
local function cell(layer, x, z)
    local grid = layer.cells:grid()
    return types.SaveItemName(grid.save + grid:offset(x - layer.originX, z - layer.originZ))
end

-- The cells within the walls of the house's room the player is in (minX, minZ, maxX, maxZ), nil when there is none.
-- Its floor's model is named for its size in spaces of 10, x by z ("RoomMdlFloor%dx%d", 0x16a1a40), and stands at
-- its middle; the field's cells reach past its walls when the room is smaller than its 20 by 20
local function roomCells()
    for _, part in acnh.actors("IndoorActorParts") do
        local x, z = string.match(part.name:text(), "^RoomMdlFloor(%d+)x(%d+)/FLOOR:")
        if x then
            local middle, halfX, halfZ = part.spawnPosition, tonumber(x) * 5, tonumber(z) * 5
            return (middle.x - halfX) // 5, (middle.z - halfZ) // 5, (middle.x + halfX) // 5 - 1,
                (middle.z + halfZ) // 5 - 1
        end
    end
    return nil
end

-- An item's furniture made at once in a house, as its room's loading does
local function makeIndoor(layer, index, x, z)
    local made, at, layers = mem.temp(4), types.FieldCell.temp(), mem.temp(4)
    mem.write("u32", layers, index)
    at.x, at.z = x, z
    for _, manager in acnh.actors("FtrActorMgr") do
        types.FtrActorMgr(manager._address):make(made, cell(layer, x, z), at, layers)
    end
end

local GOES_ON_TOP = { [5] = true, [7] = true } -- ItemAccessor placements that go on another's top

-- The field where items can be put and taken: the island's or a room's, nil elsewhere
local function itemField()
    local stage = acnh.stage()
    local indoor = string.find(stage, "^PlayerHouse") ~= nil
    if stage ~= "MainField" and not indoor then
        return nil
    end
    return types.FieldItemMgr.instance().field, indoor
end

-- The item whose space has a cell of a layer, and its own cell: nil when there is none or it is past the field
local function owner(layer, x, z)
    local grid = layer.cells:grid()
    if x - layer.originX < 0 or z - layer.originZ < 0 or x - layer.originX >= grid:width()
        or z - layer.originZ >= grid:height() then
        return nil
    end
    local item = cell(layer, x, z)
    if item.UniqueID == FILLER then -- a filler's FreeParam is how far its owner is (0x11e4f58)
        local from = item.FreeParam.value
        x, z = x - bit32.band(bit32.rshift(from, 16), 0xff), z - bit32.rshift(from, 24)
        item = cell(layer, x, z)
    end
    if item.UniqueID == EMPTY then
        return nil
    end
    return item, x, z
end

local function asItem(item)
    if type(item) ~= "table" then
        return acnh.item(item) or error(`no item {item}`, 3)
    end
    return item
end

-- A copy of an item, for as long as mem.temp's
local function copyOf(item)
    local copy = types.SaveItemName.temp()
    mem.copy(copy._address, item._address, types.SaveItemName.size)
    return copy
end

-- Whether the space of an item is free at a cell of a layer (free(layer, x, z)), within the field (in a house, the room's
-- walls), and its space; nil when there is no room
local function spaceFor(field, indoor, item)
    local minX, minZ, maxX, maxZ = field.area.minX, field.area.minZ, field.area.maxX, field.area.maxZ
    if indoor then
        minX, minZ, maxX, maxZ = roomCells()
        if not minX then
            return false
        end
    end
    local space = types.ItemArea.temp()
    space.minX, space.minZ, space.maxX, space.maxZ = 0, 0, 0, 0
    space:measure(item)
    local function free(layer, x, z)
        for cx = x + space.minX, x + space.maxX do
            for cz = z + space.minZ, z + space.maxZ do
                if cx < minX or cz < minZ or cx > maxX or cz > maxZ or cell(layer, cx, cz).UniqueID ~= EMPTY then
                    return false
                end
            end
        end
        return true
    end
    return free, space
end

-- An item on the ground, as a drop that lands at a position does: on the cells (p - 2.5) / 5 made even (0x10f0c94)
local function landDrop(item, position)
    local drop, landing = types.ItemDrop.temp(), types.DropAt.temp()
    drop.state = DROP_LANDING
    mem.copy(drop.item._address, item._address, types.SaveItemName.size)
    landing.position = position
    drop:land(landing)
end

-- Drops an item (as acnh.item takes it) that is not furniture where the player is, the island or a room of a house:
-- on the ground at a position (a vector), as a drop that lands does, where its whole space is free. False when it
-- does not fit (in a house, within the room's walls) or the player is elsewhere
function acnh.dropItem(item, position)
    item = asItem(item)
    if item:accessor():isFurniture() then
        error("furniture is put with placeFurniture", 2)
    end
    local field, indoor = itemField()
    if not field then
        return false
    end
    local free = spaceFor(field, indoor, item)
    local x = bit32.band(math.floor(math.floor(position.x - 2.5) / 5), 0xfffffffe)
    local z = bit32.band(math.floor(math.floor(position.z - 2.5) / 5), 0xfffffffe)
    if not free or not free(field.layers[0].layer, x, z) then
        return false
    end
    landDrop(item, position)
    return true
end

-- Puts a piece of furniture (as acnh.item takes it) where the player is, the island or a room of a house, at a
-- position (a vector): on the ground where its whole space is free, else on top of what is there (a table's) when
-- it is of those that go on one and fits it, as the game keeps them (0x1288cf0). It shows at once. False when it does
-- not fit or the player is elsewhere
function acnh.placeFurniture(item, position)
    item = asItem(item)
    if not item:accessor():isFurniture() then
        error("an item that is not furniture is put with dropItem", 2)
    end
    local field, indoor = itemField()
    if not field then
        return false
    end
    local free, space = spaceFor(field, indoor, item)
    if not free then
        return false
    end
    local ground, top = field.layers[0].layer, field.layers[1].layer
    -- the cell as a drop's own (0x10f0c94): (p - 2.5) / 5, made even on the ground
    local x, z = math.floor(math.floor(position.x - 2.5) / 5), math.floor(math.floor(position.z - 2.5) / 5)
    local at, layer = types.FieldCell.temp(), 0
    if free(ground, bit32.band(x, 0xfffffffe), bit32.band(z, 0xfffffffe)) then
        x, z = bit32.band(x, 0xfffffffe), bit32.band(z, 0xfffffffe)
        landDrop(item, position)
    else
        if not GOES_ON_TOP[item:accessor():placement()] then
            return false
        end
        -- on a top as on the ground, else half a space over (tops take those)
        local function fits(tx, tz)
            local below, bx, bz = owner(ground, tx, tz)
            if not below then
                return false
            end
            local direction, surface = mem.temp(4), types.ItemArea.temp()
            mem.write("u32", direction, below:accessor():direction())
            at.x, at.z = bx, bz
            return surface:support(below, at, direction) and tx + space.minX >= surface.minX
                and tz + space.minZ >= surface.minZ and tx + space.maxX <= surface.maxX
                and tz + space.maxZ <= surface.maxZ and free(top, tx, tz)
        end
        if fits(bit32.band(x, 0xfffffffe), bit32.band(z, 0xfffffffe)) then
            x, z = bit32.band(x, 0xfffffffe), bit32.band(z, 0xfffffffe)
        elseif not fits(x, z) then
            return false
        end
        at.x, at.z, layer = x, z, 1
        if not top:put(item, at) then
            return false
        end
    end
    if indoor then -- made as its manager does
        makeIndoor(field.layers[layer].layer, layer, x, z)
    end
    for _, manager in acnh.actors("FtrActorMgr") do
        for _, child in manager.children:items() do -- outdoors when it looks again
            if acnh.is(child._address, "FtrActorMgrModeOutdoor") then
                local outdoor = types.FtrActorMgrModeOutdoor(child._address)
                outdoor.rescanAsked, outdoor.rescanSeen = true, true
            end
        end
    end
    return true
end

-- What is at a position (a vector) of the field the player is in: on the ground and on top of it, nil for none.
-- Views of the field's own cells
function acnh.itemAt(position)
    local field = itemField()
    if not field then
        return nil, nil
    end
    local x, z = math.floor(position.x / 5), math.floor(position.z / 5)
    return (owner(field.layers[0].layer, x, z)), (owner(field.layers[1].layer, x, z))
end

-- Picks up what is on the ground at a position (a vector) and is not furniture, where the player is, the island or a room
-- of a house: a copy of it (for as long as mem.temp's), nil when there is none. Anything not furniture: a drop, but also
-- what grows or is built there
function acnh.pickupItem(position)
    local field = itemField()
    if not field then
        return nil
    end
    local layer = field.layers[0].layer
    local item, x, z = owner(layer, math.floor(position.x / 5), math.floor(position.z / 5))
    if not item or item:accessor():isFurniture() then
        return nil
    end
    local copy, at = copyOf(item), types.FieldCell.temp()
    at.x, at.z = x, z
    layer:clear(at)
    at:redraw(0)
    return copy
end

-- Takes away furniture at its own cell of a layer, as the game's own taking away does: a copy of it, nil when it is
-- still there (no manager took it)
local function takeFurniture(item, index, x, z)
    local copy, at, layer, mode = copyOf(item), types.FieldCell.temp(), mem.temp(4), mem.temp(4)
    at.x, at.z = x, z
    mem.write("u32", layer, index)
    for _, manager in acnh.actors("FtrActorMgr") do
        types.FtrActorMgr(manager._address):remove(layer, at, mode)
    end
    if cell(types.FieldItemMgr.instance().field.layers[index].layer, x, z).UniqueID ~= EMPTY then
        return nil
    end
    return copy
end

-- Takes away the furniture at a position (a vector) where the player is, the island or a room of a house, as the
-- game's own taking away does: what is on top of another first, else what is on the ground when nothing is on it. A copy
-- of it (for as long as mem.temp's), nil when there is none
function acnh.removeFurniture(position)
    local field = itemField()
    if not field then
        return nil
    end
    local x, z = math.floor(position.x / 5), math.floor(position.z / 5)
    local index = 1
    local item, ox, oz = owner(field.layers[1].layer, x, z)
    if not item or not item:accessor():isFurniture() then
        index = 0
        item, ox, oz = owner(field.layers[0].layer, x, z)
        if not item or not item:accessor():isFurniture() then
            return nil
        end
        local space, top = types.ItemArea.temp(), field.layers[1].layer
        space.minX, space.minZ, space.maxX, space.maxZ = 0, 0, 0, 0
        space:measure(item)
        for cx = ox + space.minX, ox + space.maxX do
            for cz = oz + space.minZ, oz + space.maxZ do
                if owner(top, cx, cz) then -- the game's would take it too
                    return nil
                end
            end
        end
    end
    return takeFurniture(item, index, ox, oz)
end

local WALLS = { back = 2, left = 3, right = 5 } -- a room's layers; 4, the front's, is not drawn
local WALL_ROWS = 8 -- of 5 each, from 40 high (0) to the floor (7), as the game shows its walls' items

-- Hangs an item (as acnh.item takes it) on a wall of the room of a house the player is in: "back", "left" or "right",
-- along (the field's cell along it, 0 to 19: world x on the back, z on the right, z from the front on the left) and row
-- (0 at the top to 7) its first. It faces the room as the wall's items do. False when its space is taken, past the room's
-- walls or the player is not in a house; windows and doorways are not looked at
function acnh.hangItem(item, wall, along, row)
    if type(item) ~= "table" then
        item = acnh.item(item) or error(`no item {item}`, 2)
    end
    local index = WALLS[wall] or error(`no wall {wall}`, 2)
    if not string.find(acnh.stage(), "^PlayerHouse") then
        return false
    end
    local hung = types.SaveItemName.temp()
    mem.copy(hung._address, item._address, types.SaveItemName.size)
    local system = hung._address + 2 -- SystemParam: its 2 low bits are the direction, 2 + it the wall (0x13d6060)
    mem.write("u8", system, bit32.bor(bit32.band(mem.read("u8", system), 0xfc), index - 2))
    local minX, minZ, maxX, maxZ = roomCells()
    if not minX then
        return false
    end
    if wall ~= "back" then -- along the sides is along z
        minX, maxX = minZ, maxZ
    end
    local layer = types.FieldItemMgr.instance().field.layers[index].layer
    local x, z = layer.originX + along, layer.originZ + row
    local space = types.ItemArea.temp()
    space.minX, space.minZ, space.maxX, space.maxZ = 0, 0, 0, 0
    space:measure(hung)
    for cx = x + space.minX, x + space.maxX do
        for cz = z + space.minZ, z + space.maxZ do
            if cx < minX or cx > maxX or cz < layer.originZ or cz >= layer.originZ + WALL_ROWS
                or cell(layer, cx, cz).UniqueID ~= EMPTY then
                return false
            end
        end
    end
    local at = types.FieldCell.temp()
    at.x, at.z = x, z
    if not layer:put(hung, at) then
        return false
    end
    makeIndoor(layer, index, x, z)
    return true
end

-- The item on a wall of the room of a house the player is in whose space has a cell of it (as hangItem takes them), its
-- own cell and the wall's layer; nil for none
local function wallOwner(wall, along, row)
    local index = WALLS[wall] or error(`no wall {wall}`, 3)
    if not string.find(acnh.stage(), "^PlayerHouse") then
        return nil
    end
    local layer = types.FieldItemMgr.instance().field.layers[index].layer
    local item, x, z = owner(layer, layer.originX + along, layer.originZ + row)
    return item, x, z, index
end

-- What hangs on a wall of the room of a house the player is in, at a cell of it (as hangItem takes them): a view of the
-- field's cell, nil for none
function acnh.wallItemAt(wall, along, row)
    return (wallOwner(wall, along, row))
end

-- Takes down what hangs on a wall of the room of a house the player is in, at a cell of it (as hangItem takes them), as
-- the game's own taking away does: a copy of it (for as long as mem.temp's), nil for none
function acnh.removeWallItem(wall, along, row)
    local item, x, z, index = wallOwner(wall, along, row)
    if not item then
        return nil
    end
    return takeFurniture(item, index, x, z)
end

local PLAYERS = 8

-- An item, for as long as mem.temp's: by its UniqueID or Label of @acnh/tables' ItemParam, nil when there is none
function acnh.item(id, quantity)
    local items = require("@acnh/tables").ItemParam
    local row = items and items:find(if type(id) == "string" then "Label" else "UniqueID", id)
    if not row then
        return nil
    end
    local item = types.SaveItemName.temp()
    item.UniqueID = row.UniqueID
    item:init()
    if quantity and quantity ~= 1 then
        local accessor = item:accessor()
        if not accessor:setQuantity(quantity) then
            return nil
        end
        item.FreeParam = accessor.item.FreeParam
    end
    return item
end

-- The card of the DIY recipe of an item, as acnh.item takes it; nil when that has none (or is a dish)
function acnh.recipe(id)
    local made = acnh.item(id)
    local recipes = require("@acnh/tables").RecipeCraftParam
    local recipe = made and recipes and recipes:find("Item", made.UniqueID)
    local card = recipe and acnh.item("DIYRecipe")
    if not card then
        return nil
    end
    card.FreeParam.value = recipe.UniqueID
    return if card:accessor():diyCard() == recipe.UniqueID then card else nil
end

local Resident = {}
Resident.__index = Resident

local AS_NEW = 1 -- what the game's events mark what they put in with

-- `count` of an item, in stacks when it does, with put(item): how many it put
local function putAll(item, count, put)
    if type(item) ~= "table" then
        item = acnh.item(item) or error(`no item {item}`, 3)
    end
    if item:isEmpty() then
        return 0
    end
    local accessor = item:accessor()
    local stacks = accessor:isStackable()
    local left = count or if stacks then accessor:quantity() else 1
    local total, limit = left, if stacks then accessor:stackLimit() else 1
    while left > 0 do
        local quantity = math.min(left, limit)
        if stacks then
            accessor:setQuantity(quantity)
        end
        if put(accessor.item) then
            left -= quantity
        elseif quantity == 1 then
            break
        else
            limit = 1 -- a stack is put in whole or not
        end
    end
    return total - left
end

-- Puts an item in the pockets, as an event's: a SaveItemName, or acnh.item's id. How many it gave: fewer when there is
-- no room
function Resident:give(item, count)
    return putAll(item, count, function(stack)
        return types.Pockets.put(self.index, stack, AS_NEW, nil)
    end)
end

-- The same, in the home's storage
function Resident:store(item, count)
    return putAll(item, count, function(stack)
        return types.Storage.put(self.index, stack)
    end)
end

-- Adds, up to `room`, or takes, down to 0: how much it changed
local function change(index, amount, total, room, add, take)
    local changed = if amount < 0 then math.max(amount, -total) else math.min(amount, room)
    if changed > 0 then
        add(index, changed)
    elseif changed < 0 then
        take(index, -changed)
    end
    return changed
end

local MOST_SAVINGS, MOST_MILES, MOST_TICKETS, MOST_POKI = 999999999, 9999999, 999999, 999999

-- The slots of the pockets, from 1, empty ones too
function Resident:pockets()
    return self.other.ItemBaggage:items()
end

function Resident:bells()
    return types.Wallet.total(self.index)
end

-- In the wallet and the pockets; as many as there is room for. How many were added, or taken when negative
function Resident:addBells(count)
    local room = types.Wallet.capacity(self.index, 0)
    return change(self.index, count, self:bells(), room, types.Wallet.add, types.Wallet.pay)
end

function Resident:savings()
    return types.Savings.total(self.index)
end

function Resident:addSavings(count)
    local now = self:savings()
    return change(self.index, count, now, MOST_SAVINGS - now, types.Savings.deposit, types.Savings.withdraw)
end

function Resident:miles()
    return types.Miles.total(self.index)
end

function Resident:addMiles(count)
    local now = self:miles()
    return change(self.index, count, now, MOST_MILES - now, types.Miles.add, types.Miles.pay)
end

-- Of the hotel's
function Resident:tickets()
    return types.HotelTickets.total(self.index)
end

function Resident:addTickets(count)
    local now = self:tickets()
    return change(self.index, count, now, MOST_TICKETS - now, types.HotelTickets.add, types.HotelTickets.pay)
end

-- Of who plays here: the game only has theirs
function acnh.poki()
    return types.Poki.total(0)
end

function acnh.addPoki(count)
    local now = acnh.poki()
    return change(0, count, now, MOST_POKI - now, types.Poki.add, types.Poki.pay)
end

local flagKeys = {} -- by table, those it was asked for

-- The game gives 0 for a key that is not there
local function checkFlag(tableName, key)
    local known = flagKeys[tableName] or {}
    flagKeys[tableName] = known
    if not known[key] then
        local flags = require("@acnh/tables")[tableName]
        if flags and not flags:find("Key", key) then
            error(`no flag {key} in {tableName}`, 3)
        end
        known[key] = true
    end
    return key
end

-- What the game remembers of a player: a Key of @acnh/tables' EventFlagsPlayerParam
function Resident:flag(key)
    return types.PlayerFlags.get(self.index, checkFlag("EventFlagsPlayerParam", key))
end

function Resident:setFlag(key, value)
    types.PlayerFlags.set(self.index, checkFlag("EventFlagsPlayerParam", key), value)
end

-- And of the island: EventFlagsLandParam
function acnh.flag(key)
    return types.LandFlags.get(checkFlag("EventFlagsLandParam", key))
end

function acnh.setFlag(key, value)
    types.LandFlags.set(checkFlag("EventFlagsLandParam", key), value)
end

local Villager = {}
Villager.__index = Villager

-- `player`: a resident or a PlayerActor. 0 to 255; 25 at first
function Villager:friendship(player)
    return types.Villager.friendship(self.index, player.index)
end

-- As a gift does: how much it changed
function Villager:addFriendship(player, change)
    local before = self:friendship(player)
    types.Villager.befriend(self.index, player.index, change)
    return self:friendship(player) - before
end

-- What the game remembers of a villager: EventFlagsNpcSaveParam
function Villager:flag(key)
    return types.Villager.flag(self.index, checkFlag("EventFlagsNpcSaveParam", key))
end

function Villager:setFlag(key, value)
    types.Villager.setFlag(self.index, checkFlag("EventFlagsNpcSaveParam", key), value)
end

-- And of a villager and a player: EventFlagsNpcMemoryParam
function Villager:memory(player, key)
    return types.Villager.memory(self.index, player.index, checkFlag("EventFlagsNpcMemoryParam", key))
end

function Villager:setMemory(player, key, value)
    types.Villager.setMemory(self.index, player.index, checkFlag("EventFlagsNpcMemoryParam", key), value)
end

-- Where the villager is now, nil while that is nowhere near
function Villager:actor()
    for _, npc in acnh.actors("NpcActor") do
        if string.match(npc.name:text(), "^[^/]+") == self.id then
            return npc
        end
    end
    return nil
end

-- Who lives here: { index = 0 to 9, id = "cat23", name, save = SaveAnimal } and the above
function acnh.villagers()
    local land, villagers = acnh.land(), {}
    local id = types["FixedSafeString<64>"].temp()
    for index = 0, if land then #land.Npc.NpcVillager.Animal - 1 else -1 do
        id:set("")
        if types.Villager.id(id, index) then
            local text = id:text()
            table.insert(villagers, setmetatable({
                index = index,
                id = text,
                name = acnh.message("STR_NNpcName", text),
                save = land.Npc.NpcVillager.Animal[index],
            }, Villager))
        end
    end
    return villagers
end

-- A player of the save, by number: { index = 0 to 7, name, save = SavePlayer, other = SavePlayerOther } and the above
function acnh.resident(index)
    local mgr = index < PLAYERS and types.PlayerSaveMgr.instance()
    if not mgr then
        return nil
    end
    local number = mem.temp(1)
    mem.write("u8", number, index)
    -- Nil when there is none (availablePlayerMask is not the local players': it stays 0)
    local slot = mgr:playerSlot(number, DEFAULT_LOOKUP)
    local save = slot and slot.player:payload("SavePlayer")
    local other = slot and slot.other:payload("SavePlayerOther")
    if not save or not other then
        return nil
    end
    local name = save.PlayerId.BaseId.Name.PlayerName.Buffer
    return setmetatable({ index = index, name = name, save = save, other = other }, Resident)
end

-- Who plays here, as a resident
function acnh.me()
    local player = acnh.player()
    return player and acnh.resident(player.index)
end

-- All of them
function acnh.players()
    local players = {}
    for index = 0, PLAYERS - 1 do
        table.insert(players, acnh.resident(index))
    end
    return players
end

-- A table by the game's objects, which are not keys of other tables. An actor that takes another's place has nothing,
-- or what make(object) returns
local Store = {}

local isActor = {} -- by class

local function handleOf(object)
    local class = getmetatable(object).class
    if isActor[class] == nil then
        local base = class
        while base and base ~= types.ActorBase do
            base = base.base
        end
        isActor[class] = base == types.ActorBase
    end
    return if isActor[class] then object.handle else 0
end

function Store.__index(store, object)
    local entry = store.entries[object._address]
    if entry and entry.handle == handleOf(object) then
        return entry.value
    end
    local value = store.make and store.make(object)
    if value ~= nil and value ~= false then
        store[object] = value
        return value
    end
    return nil
end

function Store.__newindex(store, object, value)
    store.entries[object._address] = if value == nil then nil else { handle = handleOf(object), value = value }
end

function acnh.store(make)
    return setmetatable({ entries = {}, make = make or false }, Store)
end

local LOOK_EVERY = 15 -- calls: half a second, for what is asked each frame

-- acnh.actors for each frame: a function that gives what make(actor) returned (or the actors) of those still there. New
-- ones are only looked for now and then, as that is slow; make is called again then, and nothing is for those not to have
function acnh.watch(class, make)
    local entries, calls = {}, 0
    return function()
        if calls % LOOK_EVERY == 0 then
            entries = {}
            for _, actor in acnh.actors(class) do
                local value = if make then make(actor) else actor
                if value then
                    table.insert(entries, { actor = actor, handle = actor.handle, value = value })
                end
            end
        end
        calls += 1
        local found = {}
        for _, entry in entries do
            if entry.actor.handle == entry.handle and not entry.actor.dead then
                table.insert(found, entry.value)
            end
        end
        return found
    end
end

return acnh
