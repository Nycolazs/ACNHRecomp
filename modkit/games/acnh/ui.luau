-- Pages, their panes and scroll lists (3.0.3).
local acnh = require("@acnh")

local types = acnh.types
local ui = {}

local NONE = -1
local MAX_PLAYERS = 8
local CONTROL_EVENTS = { focus = 0, decide = 5 } -- the rows of ViewPage.controlEvents
local PAUSE_KEEP_BUTTONS = 2

local NO_BUTTON = 0xff
local TEXT_LABEL = "modkit:" -- and the address of the text, so that any mod's is found

-- What a list of ours needs in the game's memory; leaked with its page
local own = acnh.define({
    ListMemory = {
        size = 0xc0,
        fields = {
            group = "0x0 ListBtnGroup",
            updater = "0x20 ItemUpdater",
            attach = "0x50 AttachParams",
            content = "0x70 SetContentParams",
            enable = "0xa0 EnableParams",
            event = "0xb0 ptr",
        },
    },
})

-- The game's names of the buttons, as its key events have them ("KEY_B", 0x3c71f50): its ButtonId's (0x4a5e9f8, "cB")
local KEY_NAMES = {
    up = "Up", down = "Down", left = "Left", right = "Right", a = "A", b = "B", x = "X", y = "Y", l = "L", r = "R",
    zl = "ZL", zr = "ZR", leftStick = "LS", rightStick = "RS", plus = "Plus", minus = "Minus",
}

local run = game.run

local function fire(callbacks, ...)
    for _, f in callbacks do
        run(f, ...)
    end
end

-- A sead::Delegate is { vtable, object, method }; ours have a vtable whose invoke is a Luau function, which gets what
-- `targets` has for the object, when it still has it
local targets = {}

local clone = game.callback("p(pp)", function(delegate, heap)
    local copy = if heap ~= 0
        then types.Heap(heap):tryAlloc(0x20, 8)
        else game.call(acnh.address("operator_new"), "p(l)", 0x20)
    if copy and copy ~= 0 then
        mem.copy(copy, delegate, 0x20)
    end
    return copy or 0
end)

local isBound = game.callback("b(p)", function()
    return true
end)

local function delegateClass(signature, f)
    local vtable = mem.alloc(0x18)
    mem.write("u64", vtable, game.callback(signature, function(delegate, ...)
        local target = targets[mem.read("u64", delegate + 8)]
        if target then
            f(target, ...)
        end
    end))
    mem.write("u64", vtable + 0x8, clone)
    mem.write("u64", vtable + 0x10, isBound)
    return vtable
end

local function bind(delegate, vtable, object, method)
    delegate.vtable = vtable
    delegate.object = object
    delegate.method = method or vtable -- not null, as a bound one's
    delegate.methodAdj = 0
end

-- ---- lists -------------------------------------------------------------------------------------------------------

local List = {}
List.__index = List

-- The button at a place of the slots
local function buttonAt(view, slot)
    return if slot >= 0 and slot < view.buttonCount then view.buttons[slot] else nil
end

-- The buttons are a ring of lines: how many, and the one of the first visible line
local function ring(view)
    local lineSize = math.max(view.lineSize, 1)
    local lines = math.max(view.buttonCount // lineSize, 1)
    return lineSize, lines, math.max(view.firstButtonLine, 0)
end

local onScroll = delegateClass("v(pp)", function(list, event)
    list.own.event = event
    list.own.updater:update(list.own._address + 0xb0)
    list.own.group:refresh(list.view)
end)

local ITEM_OPS = { [0] = "render", [1] = "move", [2] = "clear" }

local onItem = delegateClass("v(pp)", function(list, at)
    local event = types.ItemEvent(at)
    local op = ITEM_OPS[event.op]
    if op == "clear" then
        fire(list.callbacks.item, op, event.slot)
    elseif op then
        local item = event.slot + event.scroll.firstItem
        fire(list.callbacks.item, op, event.slot, item, if op == "move" then event.fromSlot else nil)
    end
end)

local LEAVE_DIRECTIONS = { [0] = "up", [1] = "down" }

local onLeave = delegateClass("v(ppp)", function(list, target, event)
    local direction = LEAVE_DIRECTIONS[types.LeaveEvent(event).direction]
    if not direction or target == 0 then
        return
    end

    local line = nil
    local slot = list.view.focusedSlot
    if slot >= 0 then
        local lineSize, lines, first = ring(list.view)
        line = (slot // lineSize + lines - first % lines) % lines
    end
    for _, f in list.callbacks.leave do
        local pane = run(f, direction, line)
        if pane then
            mem.write("u64", target, pane)
        end
    end
end)

-- Once the page's sequence is made
local function setup(list)
    local view, group = list.view, list.own.group
    local root = list.page:root()
    local params = list.own.attach
    params.page = list.page.view
    params.player = 0
    params.root = if root and acnh.is(root, "AppBodyCtrl") then root else nil
    params.keys[0], params.keys[1] = "invalid", "invalid"
    view:attach(params)

    group.vtable = acnh.address("game::UI::ListBtnGroup::vtable")
    group.enabled, group.toggle = true, true

    bind(view.scrollDelegate, onScroll, view)
    bind(view.leaveDelegate, onLeave, view)

    local selectable = acnh.address("game::UI::ListBtnGroup::SelectableDelegate::vtable")
    local isSelectable = acnh.address("game::UI::ListBtnGroup::isSelectable")
    for slot = 0, list:slots() - 1 do
        local button = buttonAt(view, slot)
        if button then
            button.modeBits = bit32.bor(bit32.band(button.modeBits, 0xf8), 1)
            button.listMode = 2
            bind(button.groupDelegate, selectable, group, isSelectable)
        end
    end

    list.own.updater.count = list:slots()
    bind(list.own.updater.delegate, onItem, view)
    list.active = false
end

function List.slots(list)
    return math.max(list.view.slotCount, 0)
end

-- The button of a slot, nil when there is none
function List.button(list, slot)
    return buttonAt(list.view, slot)
end

-- All of them, by slot
function List.buttons(list)
    local buttons = {}
    for slot = 0, list:slots() - 1 do
        buttons[slot] = list:button(slot)
    end
    return buttons
end

-- f(op, slot, item, from): "render" item in slot, "move" it there from the slot `from`, "clear" slot
function List.onItem(list, f)
    table.insert(list.callbacks.item, f)
end

-- f(item)
function List.onFocus(list, f)
    table.insert(list.callbacks.focus, f)
end

-- f(item), once the list's selection took the press
function List.onDecide(list, f)
    table.insert(list.callbacks.decide, f)
end

-- f(direction, visible line or nil): the pane the focus goes to when it leaves the list "up" or "down"
function List.onLeave(list, f)
    table.insert(list.callbacks.leave, f)
end

-- The values CharaMake gives its eye list
function List.setItems(list, count, selected)
    list.own.group.selected = selected

    local params = list.own.content
    params.vtable = acnh.address("game::UISys::ScrollBtnListCtrl::SetContentParams::vtable")
    params.itemCount, params.scrollItem, params.focusItem = count, selected, selected
    params.unk20, params.unk24, params.unk28 = 0, 0xc, 6
    for i = 0, #params.flags - 1 do
        params.flags[i] = if i == 2 or i == 5 then 1 else 0
    end
    local player = list.page.sequence.player
    params.player = if player < MAX_PLAYERS then player else 0xff
    list.view:setContent(params)

    if list.active then
        list:relink()
    end
end

function List.setEnabled(list, enable, mode)
    local view = list.view
    list.active = enable
    if not enable then
        view:disable(mode)
    elseif view.stateMachine.currentState > 1 then
        local params = list.own.enable
        params.vtable = acnh.address("game::UISys::ScrollBtnListCtrl::EnableParams::vtable")
        params.updateCursorButton = false
        params.cursorButtonArg0, params.cursorButtonArg1 = 1, 0
        params.focusCursor = true
        params.cursorItem = NONE
        view:enable(params)
    else
        local slide, handler = view.slideArea, view.keyHandlers[0].handler
        local ready = view.slotCount ~= 0
            and view.buttonCount ~= 0
            and slide
            and slide[0][1]
            and (not handler or handler.key ~= "invalid")
            and view.focusManager
            and view.scrollRange > 0
            and view.paddedItemCount ~= 0
        if ready then
            view:changeState("play")
        end
    end
end

-- What button:link(direction, list, line, last) does
function List.linkFrom(list, button, direction, line, last)
    table.insert(list.links, { from = button, direction = direction, line = line, last = last })
end

-- Those links again, when the game wrote its own
function List.relink(list)
    local lineSize, lines, first = ring(list.view)
    for _, link in list.links do
        local target = buttonAt(list.view, (first + link.line) % lines * lineSize + if link.last then lineSize - 1 else 0)
        local node = link.from.focusNode
        local targetNode = target and target.focusNode
        if node and targetNode then
            node.links[link.direction] = targetNode
        end
    end
end

-- When the focus goes elsewhere the list stops taking the D-pad, with its visible buttons still focusable: the
-- neighbours link to every line
local function pause(list)
    local view = list.view
    view.focusedSlot = NONE
    if view:state() == "play" then
        view.pauseButtonMode = PAUSE_KEEP_BUTTONS
        view:changeState("pause")
    end

    local lineSize = math.max(view.lineSize, 1)
    local first, count = view.firstLine, view.paddedItemCount
    for slot = 0, view.buttonCount - 1 do
        local button = buttonAt(view, slot)
        local item = if button then view:itemIndexOf(button) else NONE
        local line = item // lineSize
        if item >= 0 and item < count and line >= first and line < first + view.visibleLines then
            button:setFocusable(view.player, true)
        end
    end
    list:relink()
end

local function listFocused(list, control)
    local item = list.view:itemIndexOf(control)
    if item >= 0 then
        fire(list.callbacks.focus, item)
    elseif list.active then
        pause(list)
    end
end

local function listDecided(list, control)
    local item = list.view:itemIndexOf(control)
    local group = list.own.group
    if item < 0 or group.locked then
        return
    end

    if group:isChanged(item) then
        group:clearSelection(list.view)
        group:setSelected(item)
    elseif not group.toggle then
        group:clearSelection(list.view)
        group:setSelected(NONE)
        return
    elseif group.keep == 0 then
        return
    end
    fire(list.callbacks.decide, math.max(group:getSelected(), 0))
end

-- ---- layouts: what the pages are made from (nn::ui2d) ---------------------------------------------------------------

local layoutListeners = {} -- by layout: { f, within }
local builtLayouts = {} -- by layout, and the one it is a part of when that matters: { file, size }
local building = game.scope() -- the layout that is being made

local PANES = { pan1 = true, pic1 = true, txt1 = true, wnd1 = true, bnd1 = true, prt1 = true, ali1 = true, scr1 = true, cpt1 = true }

-- A layout to be made: its blocks, in order
local LayoutEdit = {}
LayoutEdit.__index = LayoutEdit

local function findBlock(edit, name)
    for i, block in edit.blocks do
        if PANES[block.kind] and types.LayoutPane(block).name == name then
            return i
        end
    end
    error(`no pane {name} in the layout {edit.name}`, 3)
end

-- A block as ours to change: the game has its own
local function ownBlock(edit, i)
    local block = edit.blocks[i]
    if not edit.owned[block._address] then
        local copy = mem.alloc(block.blockSize)
        mem.copy(copy, block._address, block.blockSize)
        edit.owned[copy] = true
        block = types.LayoutBlock(copy)
        edit.blocks[i] = block
    end
    return block
end

-- A copy of a pane (not of what is in it), drawn just before it or the pane `before`: a LayoutPane to change. With `part`,
-- for one that is another layout's: which one it is of
function LayoutEdit.copy(edit, name, newName, part, before)
    local at = findBlock(edit, name)
    local block = edit.blocks[at]
    local size = block.blockSize
    if part then
        if block.kind ~= "prt1" or types.LayoutParts(block).propertyCount ~= 0 then
            error(`{name} of the layout {edit.name} cannot be another part`, 2)
        end
        size = (types.LayoutParts.size + #part + 4) // 4 * 4
    end
    local labelAt = size -- of a text: the game says the same in those of one label
    if block.kind == "txt1" then
        size += types.LayoutTextLabel.size
    end
    local copy = types.LayoutParts(mem.alloc(size))
    mem.copy(copy._address, block._address, if part then types.LayoutParts.size else labelAt)
    copy.blockSize, copy.name = size, newName
    edit.owned[copy._address] = true
    if block.kind == "txt1" then
        types.LayoutText(copy._address).labelOffset = labelAt
        types.LayoutTextLabel(copy._address + labelAt).text = "@" .. newName
    end
    if part then
        copy.part = part
    end
    table.insert(edit.blocks, if before then findBlock(edit, before) else at, types.LayoutBlock(copy._address))
    return if block.kind == "txt1" then types.LayoutText(copy._address) else copy
end

-- A pane that is there, to change
function LayoutEdit.pane(edit, name)
    local block = ownBlock(edit, findBlock(edit, name))
    return (if block.kind == "txt1" then types.LayoutText else types.LayoutPane)(block._address)
end

-- A pane without its user data ("AdjustToTextOn", "TextScaleOn"...)
function LayoutEdit.plain(edit, name)
    local at = findBlock(edit, name) + 1
    if edit.blocks[at] and edit.blocks[at].kind == "usd1" then
        table.remove(edit.blocks, at)
    end
end

-- A material: its `black` and `white`, and its `name`, by which the layout's animations find it
function LayoutEdit.material(edit, name)
    for i, block in edit.blocks do
        if block.kind == "mat1" then
            local materials = types.LayoutMaterials(ownBlock(edit, i)._address)
            for m = 0, materials.count - 1 do
                local material = types.LayoutMaterial(materials._address + materials.offsets[m])
                if material.name == name then
                    return material
                end
            end
        end
    end
    error(`no material {name} in the layout {edit.name}`, 2)
end

local function editLayout(file, name, parent)
    local at = file._address + file.headerSize
    local edit = setmetatable({ name = name, blocks = {}, owned = {} }, LayoutEdit)
    for i = 1, file.blockCount do
        edit.blocks[i] = types.LayoutBlock(at)
        at += edit.blocks[i].blockSize
    end
    for _, listener in layoutListeners[name] do
        if not listener.within or listener.within == parent then
            run(listener.f, edit)
        end
    end

    local size = file.headerSize
    for _, block in edit.blocks do
        size += block.blockSize
    end
    local made = types.LayoutFile(mem.alloc(size))
    mem.copy(made._address, file._address, file.headerSize)
    made.fileSize, made.blockCount = size, #edit.blocks
    at = made._address + file.headerSize
    for _, block in edit.blocks do
        mem.copy(at, block._address, block.blockSize)
        at += block.blockSize
    end
    return made
end

types.Layout.build:replace(function(original, layout, result, device, file, ...)
    local first = next(layoutListeners) and types.LayoutInfo(file._address + file.headerSize)
    local of = first and first.kind == "lyt1" and first.name
    if layoutListeners[of] then
        local parent = building:get()
        local key = of
        for _, listener in layoutListeners[of] do
            if listener.within and listener.within == parent then
                key = `{of} {parent}`
            end
        end
        local built = builtLayouts[key]
        if not built or built.size ~= file.fileSize then
            built = { size = file.fileSize, file = editLayout(file, of, parent) }
            builtLayouts[key] = built
        end
        file = built.file
    end
    return building:with(of or false, original, layout, result, device, file, ...)
end)

-- f(layout) once, before a layout of a name ("LMap", the .bflyt) is first made: what it changes is in all of them, or with
-- `within` only in those that are a part of that layout
function ui.onLayout(name, f, within)
    local key = if within then `{name} {within}` else name
    if builtLayouts[key] then
        print(`the layout {name} was made before: only those made from now on change`)
        builtLayouts[key] = nil
    end
    layoutListeners[name] = layoutListeners[name] or {}
    table.insert(layoutListeners[name], { f = f, within = within })
end

-- ---- textures ------------------------------------------------------------------------------------------------------

local UI_POOL = 2 -- of the model manager's
local UNUSED, UNLOAD_AFTER = 64, 30 -- textures that stay for the next time, and frames until they are not drawn any more

local pools = acnh.define({
    ModelMgr = { fields = { pools = "0x10 ModelPool**" } },
    ModelPool = { fields = { mutex = "0x268 MutexType" }, virtuals = { release = "0x38 void(ModelLoader* loader)" } },
})

local textures = {} -- by name: { name, loader, info, asked, done, isLoaded, stays, users }
local unused = {} -- those without users, the oldest first, with the frame they had the last
local spare = {} -- loaders and infos of those unloaded: the game's memory is not given back
local frame = 0

local function textureOf(name)
    local found = textures[name]
    if not found then
        found = table.remove(spare)
        if not found then
            local loader, handle = types.ModelLoader.new(), types.ModelHandle.temp()
            handle.isFree, handle.task = true, types.ModelTask.temp()
            loader.handle, loader.index, loader.heap = handle, -1, "ui"
            found = { loader = loader, info = types.TextureInfo.new() }
        end
        found.name, found.users = name, 0
        textures[name] = found
    end
    return found
end

local function load(found)
    if not found.asked then
        local manager = types.ModelMgr.instance()
        found.asked = manager and manager:load(found.loader, found.name, "ui", "")
    elseif not found.done and found.loader:isDone() then
        found.info.descriptor = -1
        found.done, found.isLoaded = true, found.loader:texture(0, found.info)
    end
    return if found.isLoaded then found.info else nil
end

-- What is in Model/<name>.Nin_NX_NVN.zs ("Layout_NpcIcon_cat23"), for pane:show: nil while it loads, so ask again, or
-- when there is none. It stays loaded: the panes it is shown in need it.
function ui.texture(name)
    local found = textureOf(name)
    found.stays = true
    return load(found)
end

local Borrowed = {}
Borrowed.__index = Borrowed

-- The same, until it is given back: :info() is what ui.texture returns, and :drop(), when no pane shows it, lets it go
function ui.borrow(name)
    local found = textureOf(name)
    found.users += 1
    return setmetatable({ found = found }, Borrowed)
end

function Borrowed.info(self)
    return self.found and load(self.found)
end

function Borrowed.drop(self)
    local found = self.found
    if found then
        self.found = nil
        found.users -= 1
        if found.users == 0 then
            found.since = frame
            if not table.find(unused, found) then
                table.insert(unused, found)
            end
        end
    end
end

-- As the pages' icons do it (State::cDelete)
local function unload(found)
    local manager = pools.ModelMgr.instance()
    if found.asked and manager then
        local pool = manager.pools[UI_POOL]
        pool.mutex:lock()
        pool:release(found.loader)
        pool.mutex:unlock()
    end
    textures[found.name] = nil
    table.insert(spare, { loader = found.loader, info = found.info })
end

game.onFrame(function()
    frame += 1
    for i = #unused, 1, -1 do
        if unused[i].users > 0 or unused[i].stays then
            table.remove(unused, i)
        end
    end
    while #unused > UNUSED and frame - unused[1].since > UNLOAD_AFTER do
        unload(table.remove(unused, 1))
    end
end)

-- ---- the island's map ----------------------------------------------------------------------------------------------

local MARKS, MARK_PART, MARK_SIZE = 48, 64, 44 -- as many, how large a picture's part is, and what it is without a size
local mapListeners = {}

local function markNames(i)
    return string.format("L_MarkPin_%02d", i), string.format("L_MarkPicture_%02d", i)
end

local function iconsOf(page, map, path)
    local icons = {}
    for i = 1, MARKS do
        local pin, picture = markNames(i)
        local control = page:pane(`{path}/{pin}`)
        control.inOutState:setIn(true)
        icons[i] = { pin = control.rootPane.pane, color = control:find("P_Player_00"), picture = map:find(picture) }
        icons[i].shows = icons[i].picture:find("P_Icon_00")
    end
    return icons
end

local FAR = 1000

-- What is the same as the last time is not set again. origin, far: where the island's corner and FAR from it are
local function showMark(origin, far, icon, mark)
    local texture = mark and mark.texture
    if icon.texture ~= texture then
        icon.texture, icon.hasPicture = texture, texture ~= nil and icon.shows:show(texture)
    end
    local pane = mark and (if icon.hasPicture then icon.picture else icon.pin)
    if icon.shown ~= pane then
        icon.shown = pane
        icon.picture.visible, icon.pin.visible = pane == icon.picture, pane == icon.pin
    end
    if not mark then
        return
    end
    local position = mark.position
    local x = origin.x + (far.x - origin.x) * position.x / FAR
    local y = origin.y + (far.y - origin.y) * position.z / FAR
    if icon.moved ~= pane or icon.x ~= x or icon.y ~= y then
        icon.moved, icon.x, icon.y = pane, x, y
        pane:moveTo(x, y)
    end
    if pane == icon.picture then
        local size = mark.size or MARK_SIZE
        if icon.size ~= size then
            icon.size = size
            pane:resize(size / MARK_PART)
        end
    elseif mark.color then
        icon.color:tint(table.unpack(mark.color)) -- each time: the part's animation sets it too
    end
end

local function addMarks(class, layout, path, corner)
    ui.onLayout(layout, function(made)
        for i = 1, MARKS do
            local pin, picture = markNames(i)
            made:copy("L_MapIconPlayer_00", pin, "LMapIconPlayerS").visible = false
            made:copy("L_MapIconPlayer_00", picture, "LBtnListDreamIslandNameNpcIcon").visible = false
        end
    end)
    ui.pages[class].onBuilt(function(page)
        local map, icons, before
        page:onUpdate(function()
            if not icons then
                map, before = page:pane(path), 0
                icons = iconsOf(page, map, path)
            end
            local marks = {}
            for _, f in if acnh.stage() == "MainField" then mapListeners else {} do
                for _, mark in run(f, corner) or {} do
                    table.insert(marks, mark)
                end
            end
            local count = math.min(#marks, MARKS)
            local origin, far
            if count > 0 then -- it is linear: two calls for all of them
                origin, far = map:toMap(vector.zero), map:toMap(vector.create(FAR, 0, FAR))
            end
            for i = 1, math.max(count, before) do
                showMark(origin, far, icons[i], marks[i])
            end
            before = count
        end)
    end)
end

-- f(corner), while the island's map shows, the phone's or the one in the corner: the marks to have on it, each { position }
-- with a `texture` and its `size`, or a pin with a `color` ({ red, green, blue })
function ui.onMap(f)
    if #mapListeners == 0 then
        addMarks("MapPage", "LMap", "/L_Map_00", false)
        addMarks("MapMiniPage", "LMapMini", "/L_MapMini_00", true)
    end
    table.insert(mapListeners, f)
end

-- ---- pages -------------------------------------------------------------------------------------------------------

local pages = {} -- by address: those with a listener
local listeners = {} -- by class
local sequenceListeners = {}

-- A page: .view (its own class), .sequence once it is made, .panes
local Page = {}
Page.__index = Page

-- Its root control, as what it is (an AppBodyCtrl)
function Page.root(page)
    local roots = page.view.rootControls
    local root = roots and roots[0]
    return root and acnh.cast(root)
end

-- Plays what the page's sounds have for one of its events ("KEY_B", "TabCtrl_SelectNext"), as when a control of the
-- game's fires it: false when the page has no such event. Its sounds and effects (XLink) are what the SLink and ELink
-- users that Param/Layout/3_0_0/<layout>.byml names have for each event its controls fire by name. The page's builder
-- makes the events and gives them to its root (0x3c72e88), whose control they are queued through, to be played on its
-- update (0x3da7e00)
function Page.sound(page, name)
    local root = page:root()
    local events = root and acnh.is(root, "PartsCtrl") and root.xlinkEvents
    if events then
        for _, event in events.all:items() do
            if event.name:text() == name then
                root:fireEvent(name, event)
                return true
            end
        end
    end
    return false
end

-- The event of a button ("b": "KEY_B"), as a page of the game's has for the buttons it uses
function ui.keyEvent(button)
    return "KEY_" .. (KEY_NAMES[button] or error(`no button {button}`, 2))
end

-- The control at "/L_BtnOk_00", as what it is
function Page.pane(page, path)
    local root = page:root()
    local control = root and root:findByPath(path)
    if not control then
        error(`no pane {path} in {page.class}`, 2)
    end
    return acnh.cast(control)
end

local Panes = {}

function Panes.__index(panes, name)
    local pane = rawget(panes, 1):pane("/" .. name)
    rawset(panes, name, pane)
    return pane
end

-- The scroll list at a path, which the game does not use itself
function Page.list(page, path)
    local view = page:pane(path)
    if not acnh.is(view, "ScrollBtnListCtrl") then
        error(`{path} of {page.class} is no list`, 2)
    end

    local list = targets[view._address]
    if list then
        return list -- of another mod, or of this one before it was loaded again
    elseif page.sequence then
        error(`the list {path} of {page.class} has to be there when the game builds the page`, 2)
    end
    list = setmetatable({
        view = view,
        page = page,
        own = own.ListMemory.new(),
        active = false,
        links = {},
        callbacks = { item = {}, focus = {}, decide = {}, leave = {} },
    }, List)
    targets[view._address] = list
    table.insert(page.lists, list)
    page:onFocus(function(control)
        listFocused(list, control)
    end)
    page:onDecide(function(control)
        listDecided(list, control)
    end)
    return list
end

local function controlEvent(kind)
    return delegateClass("v(pp)", function(page, event)
        fire(page.callbacks[kind], acnh.cast(types.ControlEvent(event).control))
    end)
end

local eventDelegates = { focus = controlEvent("focus"), decide = controlEvent("decide") }

local function onControlEvent(page, kind, f)
    if #page.callbacks[kind] == 0 then
        local events = page.view.controlEvents
        local row = CONTROL_EVENTS[kind]
        local free = {}
        if events.delegates and row < events.kinds then
            for slot = events.slots - 1, 0, -1 do
                local delegate = events.delegates[row * events.slots + slot]
                if not delegate:isBound() then
                    table.insert(free, delegate)
                end
            end
        end

        -- The last one: the page's sequence takes the first once it is set up, and runs before ours
        if #free < if page.sequence then 1 else 2 then
            error(`no room for {kind} events in {page.class}`, 3)
        end
        bind(free[1], eventDelegates[kind], page.view)
    end
    table.insert(page.callbacks[kind], f)
end

local KEY_TRIGGER = 0

local onKey = delegateClass("v(pup)", function(key, kind, event)
    local sequence = kind == KEY_TRIGGER and key.page.sequence
    if sequence then
        fire({ key.f }, acnh.cast(sequence), types.KeyEvent(event).handler.player)
    end
end)

local texts = {} -- as the game's, by what they say

local function textLabel(text)
    if not texts[text] then
        texts[text] = string.format("%s%d", TEXT_LABEL, (acnh.utf16(text)))
    end
    return texts[text]
end

local function hintOf(key)
    local hint = key.hint
    if type(hint) ~= "function" then
        return hint
    end
    local sequence = key.page.sequence
    return sequence and run(hint, acnh.cast(sequence))
end

local function followPlayer(page)
    local player = page.sequence and page.sequence.player or 0
    for _, key in page.keys do
        key.handler.player = if player < MAX_PLAYERS then player else 0
        local live = game.isLoaded(key.f)
        if key.takes or not live then
            key.handler.enabled = live and hintOf(key) ~= nil
        end
    end
end

local function moveToFront(list, node)
    local head = list.startEnd
    local first = head.next
    if first ~= node then
        node.prev.next, node.next.prev = node.next, node.prev
        node.prev, node.next = head, first
        first.prev, head.next = node, node
    end
end

local function addKey(page, button, hint, f, takes)
    for _, key in page.keys do
        if key.button == button and key.takes == takes and not game.isLoaded(key.f) then
            key.hint, key.f, key.handler.enabled = hint, f, true
            followPlayer(page)
            return
        end
    end
    local handler = types.KeyHandler.new()
    handler.state, handler.enabled, handler.key = -2, true, button -- -2: what is held already does not count
    handler.consumeKey = takes
    for i = 0, #handler.eventDelegates - 1 do
        bind(handler.eventDelegates[i], onKey, handler)
    end
    local key = { page = page, handler = handler, button = button, hint = hint, f = f, takes = takes }
    targets[handler._address] = key
    table.insert(page.keys, key)
    page.view:addKeyHandler(0, button, handler)
    if takes then
        moveToFront(page.view.inputRoot.keyHandlers, handler.listNode) -- the first one gets it
    end
    followPlayer(page)
end

-- f(sequence, player) when a button the page does not use itself ("zr") is pressed. `hint` is what the bar at the bottom
-- says it does, or a function of the sequence for it, nil for nothing
function Page.key(page, button, hint, f)
    addKey(page, button, hint, f, false)
end

-- In place of what the page does with the button, when the page opens and there is a hint
function Page.takeKey(page, button, hint, f)
    addKey(page, button, hint, f, true)
end

-- f(control)
function Page.onFocus(page, f)
    onControlEvent(page, "focus", f)
end

function Page.onDecide(page, f)
    onControlEvent(page, "decide", f)
end

-- f(sequence): the page's sequence is made, its lists can be used
function Page.onReady(page, f)
    table.insert(page.callbacks.ready, f)
end

-- f(sequence), each time the sequence updates
function Page.onUpdate(page, f)
    table.insert(page.callbacks.update, f)
end

-- ui.pages.CharaMakePage.onBuilt(f), while the mod loads: f(page) when the game builds one; those there are when they update
ui.pages = setmetatable({}, {
    __index = function(_, class)
        local good, known = pcall(function()
            return types[class]
        end)
        if not good or not string.find(class, "Page$") then
            error(`no page {class}`, 2)
        end
        return {
            class = known,
            onBuilt = function(f)
                listeners[class] = listeners[class] or {}
                table.insert(listeners[class], f)
                for _, page in pages do
                    if page.class == class then
                        table.insert(page.late, f)
                    end
                end
            end,
        }
    end,
})

-- The page of a sequence, when a mod listens to its class
function ui.pageOf(sequence)
    local holder = sequence.pageHolder
    local view = holder and holder.pages:items()[1]
    return view and pages[view._address]
end

-- f(sequence, name) as a UI sequence (a menu, a window) opens
function ui.onSequence(f)
    table.insert(sequenceListeners, f)
end

local commandListeners = {}

-- f(owner, commands) before a menu's popup of commands (CommandSelectSeq) shows: the one to do without showing it, false
-- to close it, nil to show it. What f leaves in `commands`, in its order, is what shows. With a class ("PocketMenuSeq"),
-- only that menu's
function ui.onCommands(class, f)
    if type(class) == "function" then
        class, f = nil, class
    end
    table.insert(commandListeners, { class = class, f = f })
end

local Commands = {}
Commands.__index = Commands

-- The first that has one of these names, and where it is
function Commands.find(commands, ...)
    local names = { ... }
    for i, command in commands do
        if table.find(names, command:name()) then
            return command, i
        end
    end
    return nil
end

function Commands.remove(commands, ...)
    local _, at = commands:find(...)
    while at do
        table.remove(commands, at)
        _, at = commands:find(...)
    end
end

local ownCommands = {} -- by what they do and say
local likes = {} -- the command a command of ours does, by their addresses

-- A command that does what another one does and says `text`, to put in `commands`
function ui.command(like, text)
    local key = `{like.command} {text}`
    local command = ownCommands[key] or types.Command.new()
    ownCommands[key] = command
    mem.copy(command._address, like._address, types.Command.size)
    command.label = textLabel(text)
    likes[command._address] = like._address
    return command
end

local shown = {} -- what a popup showed last

-- The command chosen last in a popup, one of those `commands` had
function ui.chosenCommand(popup)
    return shown.popup == popup and shown.commands[popup.count - popup.selectedButton] or nil
end

local arranging -- { builder, vtable, made, commands }
local was -- the list before

local function fillCommands(list)
    local from = {}
    for i, command in arranging.made do
        from[command._address] = i - 1
    end
    was = was or types.CommandList.new()
    mem.copy(was._address, list._address, types.CommandList.size)
    list.count = #arranging.commands
    for i, command in arranging.commands do
        local like = likes[command._address]
        local index = from[like or command._address]
        list.rows[i - 1] = if like then command else was.rows[index]
        list.callbacks[i - 1] = was.callbacks[index]
    end
end

local arrangedBuilder = mem.alloc(0x18) -- CommandBuilder's vtable
mem.write("u64", arrangedBuilder, game.callback("v(pp)", function(_, list)
    arranging.builder.vtable = arranging.vtable
    arranging.builder:build(types.CommandList(list))
    run(fillCommands, types.CommandList(list))
end))
mem.write("u64", arrangedBuilder + 0x8, isBound)
mem.write("u64", arrangedBuilder + 0x10, clone)

local function isArranged(commands, made)
    for i = 1, math.max(#commands, #made) do
        if not commands[i] or not made[i] or commands[i]._address ~= made[i]._address then
            return true
        end
    end
    return false
end

local asked -- { pocket, slot, choose }: the popup to come

-- Does one of the commands of an item in the pockets, as if chosen: choose(commands) says which, nil for none. false when
-- it can't be now
function ui.useItem(pocket, slot, choose)
    local page = pocket.page
    local ready = pocket:state() == "play"
        and not pocket:hasRequest()
        and pocket.mode == "use"
        and pocket.events == 0
        and slot < math.min(pocket.capacity, #page.slots)
        and not pocket.blockedSlots[slot]
        and page.slots[slot].dispValid
    if ready then
        pocket.commandSlot, pocket.opensCommands = slot, true
        asked = { pocket = pocket, slot = slot, choose = choose }
    end
    return ready
end

ui.onCommands(function(owner, commands)
    local asks = asked
    asked = nil
    if not asks or asks.pocket ~= owner or owner:state() ~= "commandSelect" or owner.latchedSlot ~= asks.slot then
        return nil
    end
    return asks.choose(commands) or false
end)

local covered -- { page, sequence, f }: what the pockets are open over

local function pocketsClosed(pockets)
    return pockets:isIdle() and not pockets.pendingFocusRestore and not pockets:hasRequest()
end

-- Opens the pockets over a page, which gets no input until they close; then f(sequence). false when they can't
function ui.openPockets(page, f)
    local menus, sequence = types.MenuSequences.instance(), page.sequence
    local pockets = menus and menus.pockets
    if covered or not sequence or not pockets or not pocketsClosed(pockets) then
        return false
    end
    local options = types.PocketOpenOptions.temp()
    options.closeEnabled = true
    types.PocketMenuSeq.requestOpen(sequence.player, options)
    if pocketsClosed(pockets) then
        return false
    end
    page.view.inputRoot.disabled, page.active = true, false
    covered = { page = page, sequence = sequence, f = f }
    return true
end

local function uncover()
    local menus = types.MenuSequences.instance()
    local pockets = menus and menus.pockets
    if pockets and not pocketsClosed(pockets) then
        return
    end
    local top = pockets and ui.pageOf(pockets)
    if top then
        top.active = false -- it is told later, after the bar is filled again
    end
    local page, sequence, f = covered.page, covered.sequence, covered.f
    covered = nil
    page.view.inputRoot.disabled, page.active = false, true
    fire({ f }, acnh.cast(sequence))
end

local CHAT_FRAMES = 150 -- the game's, of what is said

-- Text in a bubble over a player's head, only here. false: the player says something, or there are no bubbles yet
function ui.bubble(player, text, frames)
    local chat = types.ChatBalloonSeq.instance()
    local balloon = chat and chat.balloons[player]
    if not balloon or balloon.isShown then
        return false
    end
    chat:setTyped(text, player, false)
    local taken = balloon.isShown and balloon.kind == "typed"
    if taken then
        -- What is typed waits to be said
        balloon.kind, balloon.frames, balloon.isTyped = "chat", frames or CHAT_FRAMES, false
    end
    return taken
end

-- ---- the game's events -------------------------------------------------------------------------------------------

local function classOf(view)
    return view:getClassInfo():text()
end

local function forget(at)
    local page = pages[at]
    pages[at] = nil
    if covered and covered.page == page then
        covered = nil
    end
    targets[at] = nil
    for _, key in page and page.keys or {} do
        targets[key.handler._address] = nil
    end
    for _, list in page and page.lists or {} do
        targets[list.view._address] = nil
    end
end

types.ViewPage.initializePage:after(function(view)
    forget(view._address)
    local class = classOf(view)
    if listeners[class] then
        local callbacks = { focus = {}, decide = {}, ready = {}, update = {} }
        local page = { view = types[class](view), class = class, late = {}, lists = {}, keys = {}, callbacks = callbacks }
        page.panes = setmetatable({ page }, Panes)
        pages[view._address] = setmetatable(page, Page)
        targets[view._address] = page
        fire(listeners[class], page)
    end
end)

types.ViewPage.destroy:after(function(view)
    forget(view._address)
end)

-- The page binds its own lists: one still without buttons is a mod's
local function bindLists(control, builder)
    if acnh.is(control, "ScrollBtnListCtrl") then
        local list = types.ScrollBtnListCtrl(control)
        if list.buttonCount == 0 then
            list:bindButtons(builder)
        end
        return
    end
    for _, child in control.childList:items() do
        bindLists(child, builder)
    end
end

types.ViewPage.dispatchLayoutBuilt:after(function(view, event)
    if listeners[classOf(view)] then
        bindLists(event.parent, event.builder)
    end
end)

types.Sequence.create:after(function(sequence)
    local page = ui.pageOf(sequence)
    if page and acnh.is(sequence, "SequenceBase") then
        page.sequence = acnh.cast(sequence)
        for _, list in page.lists do
            run(setup, list)
        end
        fire(page.callbacks.ready, page.sequence)
    end
end)

types.SequenceBase.baseOnActivate:after(function(sequence)
    local page = next(pages) and ui.pageOf(sequence)
    if page then
        page.active = true
        followPlayer(page)
    end
    if #sequenceListeners > 0 then
        fire(sequenceListeners, acnh.cast(sequence), sequence.name:text())
    end
end)

types.SequenceBase.baseOnDeactivated:after(function(sequence)
    local page = ui.pageOf(sequence)
    if page then
        page.active = false
    end
    for _, list in page and page.lists or {} do
        list.active = false
    end
end)

-- The popup's first update makes its records, still hidden: it goes back to idle from there
types.CommandSelectSeq.updateAppear:replace(function(original, popup)
    local chosen, commands, made
    if popup.stateMachine.frame == 0 and not popup:hasRequest() then
        local owner = popup:owner()
        made = popup:commands()
        commands = setmetatable(table.clone(made), Commands)
        for _, listener in commandListeners do
            if not listener.class or acnh.is(owner, listener.class) then
                chosen = run(listener.f, owner, commands)
            end
            if chosen ~= nil then
                break
            end
        end
        if #commands == 0 and #made > 0 and chosen == nil then
            chosen = false
        end
        shown = { popup = popup, commands = if chosen then { chosen } else commands }
    end
    local command = chosen and chosen.command
    if chosen == nil or not popup:requestState("idle") then
        if commands and isArranged(commands, made) and #commands <= #popup.records then
            arranging = { builder = popup.builder, vtable = popup.builder.vtable, made = made, commands = commands }
            popup.builder.vtable = arrangedBuilder
        end
        original(popup)
        if arranging then
            arranging.builder.vtable = arranging.vtable
            arranging = nil
        end
        return
    end
    popup.count = 0
    original(popup)
    popup.selectedButton = NO_BUTTON
    for i = 0, popup.count - 1 do
        if popup.records[i].command == command then
            popup.selectedButton = popup.count - 1 - i
        end
    end
end)
-- What opens no popup must not answer the next one
types.PocketMenuSeq.updatePlay:after(function(pocket)
    if asked and asked.pocket == pocket and pocket:state() == "play" and pocket.events == 0 and not pocket:hasRequest() then
        asked = nil
    end
end)

-- A page fills the bar again from nothing
types.KeyGuideSeq.addGuide:replace(function(original, bar, entry, flag)
    for _, page in pages do
        for _, key in if page.active then page.keys else {} do
            if key.takes and key.handler.enabled and key.handler.key == entry.key then
                return
            end
        end
    end
    local first = bar.pending.size == 0
    original(bar, entry, flag)
    if not first or bar.pending.size ~= 1 then
        return
    end
    for _, page in pages do
        for _, key in if page.active then page.keys else {} do
            local hint = hintOf(key)
            if hint and key.handler.enabled then
                local guide = key.guide or types.KeyGuideEntry.new()
                key.guide = guide
                guide.key = key.handler.key
                guide.keyAlt, guide.key2, guide.key2Alt = NONE, NONE, NONE
                guide.overrideKey, guide.overrideKeyAlt, guide.iconIndex = NONE, NONE, NONE
                guide.player = key.handler.player
                guide.label:set(textLabel(hint))
                original(bar, guide, flag)
            end
        end
    end
end)

types.UIMgr.findMessage:replace(function(original, text, file, label)
    local name = label:text()
    local at = string.sub(name, 1, #TEXT_LABEL) == TEXT_LABEL and tonumber(string.sub(name, #TEXT_LABEL + 1))
    if not at then
        return original(text, file, label)
    end
    for i = 0, text.capacity - 1 do
        local unit = if i < text.capacity - 1 then mem.read("u16", at + i * 2) else 0
        text.text[i] = unit
        if unit == 0 then
            break
        end
    end
    return true
end)

-- What listens to a page since it is there
local function catchUp(page)
    local late, ready = page.late, page.callbacks.ready
    page.late = {}
    local before = #ready
    fire(late, page)
    for i = before + 1, #ready do
        run(ready[i], page.sequence)
    end
end

types.SequenceBase.baseUpdate:after(function(sequence)
    local page = next(pages) and ui.pageOf(sequence)
    if page then
        if #page.late > 0 and page.sequence then
            catchUp(page)
        end
        if covered and covered.page == page then
            uncover()
        end
        fire(page.callbacks.update, page.sequence or sequence)
    end
end)

return ui
