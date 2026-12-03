-- Screens of a mod's own (3.0.3): made when they open, of what the mod puts in them, and gone when they close.
--
-- The game makes a page for a sequence of any class, at any time. Ours is of one of its simplest (AmiiboStationBGSeq: idle,
-- appear, play, disappear), in a heap of our own, with a layout we write: the panes are the mod's, the materials and font are
-- those of one of the game's (BASE), which come with the shaders they need.
local acnh = require("@acnh")
local keyboard = require("@acnh/_keyboard")
local ui = require("@acnh/ui")

local screen = {}

local BASE = "LShopPriceTagSonkatsu"
local PANEL, IMAGE, TEXT = "W_BellBase_00", "P_Unit_00", "T_Price_00" -- what ours are copies of
local FILL = "W_BellBase_00C" -- a material without a texture
local PANEL_RADIUS = 32 -- of its corners
local FONT = 0.0208 -- a text's scale for one unit of size

local SOUNDS = "MenuBook" -- the layout whose sounds a screen has: the Critterpedia's
local KEYS = { "up", "down", "left", "right", "a", "b", "x", "y", "l", "r", "zl", "zr", "leftStick", "rightStick", "plus", "minus" }
local TAB_EVENTS = { "TabCtrl_SelectPrev", "TabCtrl_SelectNext" }
local HIT = "LMobileBankBtn" -- a button of the game's, for the cursor: what it looks like can be hidden
local HIT_HEIGHT, HIT_ENDS, HIT_IDLE = 120, 284, 0.95 -- how high it is, how wide its ends are, its scale without the cursor

local HEAP, OWN = 8 * 1024 * 1024, 1024 * 1024 -- what of it is for what we write
local ZEROS = 0x10000 -- as many units at a time
local HEAP_OF = "cOthers" -- which has room: what the game takes for its pages is full
local TRIES = 60 -- frames it waits for the player
local GONE = 10 -- frames until what is closed is not drawn any more

local INK, WHITE, COLOR, OFF = { 118, 105, 85 }, { 255, 255, 255 }, { 17, 190, 178 }, { 170, 165, 150 }
local PAPER, BLACK, TRACK = { 255, 250, 230 }, { 0, 0, 0 }, { 220, 210, 190 }
local STRIPES, STRIPES_DARK = 0.85, 0.65
local TEXT_ROOM, TEXT_UNITS = 96, 512
local LETTER, LINE = 0.56, 1.3 -- of a text's size: how wide a letter is, how high a line
local MENU, MENU_LOCK, NOBODY = 4, 4, -1 -- what the player does, and waits for, as a plain menu opens
local SCROLL, MARGIN = 0.3, 12
local STICK = 0.5 -- how far a stick is for a press
local STICK_STILL, STICK_SCROLL = 0.2, 1400 -- how far it is at rest, and units a second
local AROUND = 2 -- lines of a list there are above and below what is seen

local types = acnh.define({
    ScreenMaker = {
        functions = { make = "0x32a9bf8 AmiiboStationBGSeq*(SequenceMgr* manager, SafeString* name, void* arg)" },
    },
    ExpHeap = {
        base = "Heap",
        functions = {
            create = "0x37c6d48 Heap*(u64 size, SafeString* name, Heap* parent, s32 alignment, s32 direction, bool locks)",
        },
    },
    PageConfig = { fields = { events = "0x8 u32", slots = "0xc u32", input = "0x28 bool" } },
    ViewPage = { methods = { initializePage = "0x3759dd0 void(PageConfig* config)" } },
    -- What a page's builder makes when its build flags ask for one (0x2b0254c): its sounds are the SLink user that
    -- Param/Layout/3_0_0/<layout>.byml names (0x3c73188 reads it)
    XLinkPageContext = { fields = { hold = "0x18 XLinkHold*" }, methods = { prepare = "0x3c72b50 void(SafeString* layout)" } },
    -- Where the controls make their events while the page is built (0x3b68fb0), which the builder then binds (0x3c72e88)
    XLinkHold = { methods = { add = "0x3da4cf4 ptr(SafeString* name)" } },
    TextureSrt = { size = 0x14, fields = { x = "0x0 f32" } },
    TextBox = { methods = { allocate = "0x28a300 void(ptr device, u16 units, u16 drawn)" } },
    -- What a sequence's pages are in (Sequence.create makes one): heaps for them, each with a manager of the layouts' files
    PageHolder = {
        fields = { slot = "0x68 HeapSlot*" },
        methods = {
            construct = "0x3c5bdf0 void(SafeString* name)",
            -- In the game's group of layout files unless it has its own (Sequence.pageHolderFlagA), as pages are
            setUp = "0x3c5c3d8 void(Heap* parent, bool ownGroup, bool ownsHeap)",
            addSlot = "0x3c5c508 void(SafeString* name)", -- with a heap of all the parent has, until it is adjusted
        },
    },
    HeapSlot = { size = 0x50, fields = { heap = "0x10 Heap*", files = "0x20 LayoutFiles" } },
    -- A page's layouts' archives. Its get(name) (0x3ba21a0) shares the one in the group that has the name, else makes one
    LayoutFiles = { size = 0x30, fields = { group = "0x0 LayoutGroup*" } },
    -- All the managers' archives, the latest first. loadFlag: what get passes on to the loader with the name
    LayoutGroup = { fields = { loadFlag = "0x0 bool", mutex = "0x60 MutexType" } },
    -- A layout's archive, or what shares one (get makes those, 0x98). Deleted once no layout uses it (0x3ba2064,
    -- 0x3ba48b4: its canDelete is always true), and then what shares it is cut from it (0x3ba4040). construct adds it to
    -- the group of the manager; load reads the archive's file, as get does with one it makes
    LayoutArchive = {
        size = 0xd8,
        fields = { users = "0x28 OffsetList<void>", hasLayout = "0xd0 bool" }, -- hasLayout: <name>.bflyt is in it
        methods = {
            construct = "0x3ba3de4 void(LayoutFiles* files)",
            load = "0x3ba4210 void(SafeString* name, bool flag, bool loadFlag)",
        },
        virtuals = { files = "0x20 ArchiveAccessor*()" },
    },
    -- nn::ui2d's. A texture or shader it makes stays in the archive while no other manager shares it (0x3ba3630,
    -- 0x3ba3a00), else in the one that shares it, where the next ones find it
    ArchiveAccessor = {
        virtuals = {
            find = "0x50 ptr(ArchiveKind kind, cstr name)",
            acquireTexture = "0x70 ptr(void* device, cstr name)",
            -- The archive's shader (__ArchiveShader.bnsh), all of it, for a variation its table has (0x3a27800)
            acquireArchiveShader = "0x90 ptr(void* device, ShaderKind kind, u64 count, ptr words)",
        },
    },
    ArchiveKind = { enum = "u32", values = { blyt = 0x626c7974, bgsh = 0x62677368 } },
    -- A shader's table (__ArchiveShader.bushvt): how many, then each with its words after it
    ShaderVariations = { size = 0x4, fields = { count = "0x0 u32" } },
    ShaderVariation = { size = 0x8, fields = { kind = "0x0 ShaderKind", count = "0x4 u32" } },
    ShaderKind = { enum = "u32", values = { NORM = 0x4d524f4e, CBUS = 0x53554243 } }, -- CBUS's has 4 textures, not 3
    LayoutName = { fields = { name = "0x0 char8[128]" } },
    -- Where ui2d's allocations go (0x3ba088c): the heap of the latest scope, added under the mutex (as 0x3ba0ac0 does)
    EuiHeaps = { fields = { top = "0x0 EuiHeapScope*", mutex = "0x28 MutexType" } },
    EuiHeapScope = { size = 0x18, fields = { heap = "0x0 Heap*", previous = "0x10 EuiHeapScope*" } },
    LayoutUserData = {
        base = "LayoutBlock",
        size = 0x34,
        fields = {
            count = "0x8 u32", nameOffset = "0xc u32", dataOffset = "0x10 u32", values = "0x14 u16", valueKind = "0x16 u8",
            value = "0x1c s32", name = "0x20 char8[20]",
        },
    },
})

local run = game.run

local function valueOf(value)
    return if type(value) == "function" then run(value) else value
end

-- ---- what a screen has ---------------------------------------------------------------------------------------------

-- A thing in a screen: a pane at x, y (from the middle of what it is in, up is more), with what it shows and what is in it
local Node = {}
Node.__index = Node

local function newNode(owner, parent, kind, props)
    local node = setmetatable({
        owner = owner, parent = parent, kind = kind, props = table.clone(props or {}), children = {}, asked = {}, tweens = {},
    }, Node)
    if parent then
        table.insert(parent.children, node)
        node.cell = parent.cell
    end
    return node
end

local function add(parent, kind, props)
    parent = parent.content or parent
    parent.owner.changed = true -- it is made again, with the same nodes
    return newNode(parent.owner, parent, kind, props)
end

local function discard(node)
    node.isRemoved = true
    if node.borrowed then
        node.borrowed:drop()
        node.borrowed = nil
    end
    for _, child in node.children do
        discard(child)
    end
end

-- Not in the screen any more
function Node.remove(node)
    local siblings = node.parent and node.parent.children
    local at = siblings and table.find(siblings, node)
    if at then
        table.remove(siblings, at)
        discard(node)
        node.owner.changed = true
        if node.pane and node.page == node.owner.page then
            node.pane.visible = false
        end
    end
end

-- Nothing in it
function Node.clear(node)
    for _, child in table.clone((node.content or node).children) do
        child:remove()
    end
    return node
end

-- `props` of all: x, y, width, height, scale, rotate (degrees), alpha (0 to 1), visible, color ({ red, green, blue } to 255).
-- One that is a function is asked each frame; what is in a container has its x and y from it

-- Only what is in it
function Node.group(node, props)
    return add(node, "group", props)
end

-- A filled rectangle
function Node.rect(node, props)
    return add(node, "rect", props)
end

-- One with round corners: `radius`
function Node.panel(node, props)
    return add(node, "panel", props)
end

-- `texture`: ui.texture's name
function Node.image(node, props)
    return add(node, "image", props)
end

-- A text, or a function for it. `size`, `align` ("left", "center", "right"), `wrap`: in lines as wide as it is, `room`: how
-- many letters it can have, for one that changes
function Node.text(node, text, props)
    local made = add(node, "text", props)
    made.props.text = text
    made.props.size = made.props.size or 32
    return made
end

-- A layout of the game's that others have as a part ("LCmnDialogBtn"): node.control is its control. onFrame(control, node):
-- what the mod changes in its panes (control:find("P_Icon_00")), each frame
function Node.part(node, layout, props)
    local made = add(node, "part", props)
    made.props.layout = layout
    return made
end

-- What the cursor goes to: onPress(), onFocus(), onBlur(), enabled (or a function). With `text`, and a `value` at its right,
-- it looks as the game's, of a `color`; without, it is only what is put in it. `up`, `down`, `left`, `right`: where the D-pad
-- goes from it, a button or false, instead of the nearest. onLeft(), onRight(): what that does there instead, again while held
function Node.button(node, props)
    local made = add(node, "button", props)
    local own = made.props
    local text, value = own.text, own.value
    own.text, own.value, own.pill = nil, nil, text ~= nil
    if text then
        own.size = own.size or 32
        local label = made:text(text, { size = own.size, color = WHITE, align = if value then "left" else "center", inset = true })
        made.label = label
        if value then
            made.valueLabel = made:text(value, { size = own.size, color = WHITE, align = "right", inset = true })
        end
    end
    return made
end

local function plain(value, otherwise)
    return if type(value) == "number" then value else otherwise
end

local function with(props, more)
    props = table.clone(props or {})
    for key, value in more do
        props[key] = value
    end
    return props
end

local OF_ROW = { x = true, y = true, width = true, alpha = true, visible = true, grow = true }

-- As the bank app's: the name at the left, a button at the right with what `button` says, each half of the row (as its
-- window of 1000 and buttons of 551), or the button `valueWidth` wide
local function labeled(node, text, button, props)
    props = props or {}
    local line = node:row({ gap = props.gap })
    local own = { width = props.valueWidth }
    for key, value in props do
        if OF_ROW[key] then
            line.props[key] = value
        elseif key ~= "gap" and key ~= "valueWidth" then
            own[key] = value
        end
    end
    line:text(text, { size = props.size, color = INK, align = "left", grow = 1 })
    return line:button(with(own, button))
end

-- Whether something is on: get() and set(on)
function Node.toggle(node, text, get, set, props)
    return labeled(node, text, {
        text = function()
            return if get() then "On" else "Off"
        end,
        onPress = function()
            set(not get())
        end,
    }, props)
end

-- One of a list: get() and set(value). `name(value)` is what it says, the value itself without
function Node.choice(node, text, values, get, set, props)
    local name = props and props.name or tostring
    local function turn(by)
        return function()
            set(values[((table.find(values, get()) or 0) - 1 + by) % #values + 1])
        end
    end
    return labeled(node, text, {
        text = function()
            return name(get())
        end,
        onPress = turn(1), onLeft = turn(-1), onRight = turn(1),
        isPolite = true, -- when there is no button that way
    }, props)
end

-- A number between a - and a +: get() and set(number). `min`, `max`, `step`, `name(number)`
function Node.number(node, text, get, set, props)
    props = props or {}
    local step, least, most, name = props.step or 1, props.min or -math.huge, props.max or math.huge, props.name or tostring
    local line = node:row({ gap = props.gap })
    local function change(label, by)
        line:button(with(props, {
            text = label, width = props.width or 110,
            onPress = function()
                set(math.clamp(get() + by, least, most))
            end,
        }))
    end
    line:text(text, { size = props.size, align = "left", grow = 2 })
    change("-", -step)
    line:text(function()
        return name(get())
    end, { size = props.size })
    change("+", step)
    return line
end

-- How much of it: get(), 0 to 1. `width`, `height`, `color`, `back`
function Node.progress(node, get, props)
    local width, height = plain(props and props.width, 400), plain(props and props.height, 30)
    local back = node:panel(with(props, { width = width, height = height, radius = height / 2, color = props and props.back or TRACK }))
    local function long()
        return height + (width - height) * math.clamp(get(), 0, 1)
    end
    back:panel({
        height = height, radius = height / 2, color = props and props.color or COLOR, width = long,
        x = function()
            return (long() - width) / 2
        end,
    })
    return back
end

-- As the music player's volume (Audio's N_Volume_00), with the D-pad's icons for what changes it: its left lit, the track,
-- its right lit, at the right of the name
local DPAD_LEFT, DPAD_RIGHT = utf8.char(0xE0AE), utf8.char(0xE0AB) -- STR_KeyIcon's 016 and 013, of ParkExt (in every font)
local TRACK_HEIGHT, TRACK_ENDS, DPAD_AT, SLIDER_NUMBER, SLIDER_ICON = 16, 76, 24, 120, 72 -- DPAD_AT: from the end
local SLIDER_WIDTH = 551 -- of the D-pad's icons and the track: as wide as the bank app's buttons

-- A number that left and right change: get() and set(number). `min`, `max`, `step`, `name(number)`, `icon`: a texture
-- (ui.texture's) before the name
function Node.slider(node, text, get, set, props)
    props = props or {}
    local least, most = props.min or 0, props.max or 100
    local step, name, size = props.step or 1, props.name or tostring, props.size or 32
    local function turn(by)
        return function()
            set(math.clamp(get() + by, least, most))
        end
    end
    local own = with(props, { onLeft = turn(-step), onRight = turn(step) })
    own.icon = nil
    local made = node:button(own)
    local wide = props.valueWidth or SLIDER_WIDTH
    local function from(right) -- x of what is that far from its right
        return function()
            return made.width / 2 - right
        end
    end
    local indent = if props.icon then SLIDER_ICON + 16 else 0
    if props.icon then
        made:image({ width = SLIDER_ICON, x = function()
            return -made.width / 2 + SLIDER_ICON / 2
        end, texture = props.icon })
    end
    made:text(text, {
        size = size, color = INK, align = "left",
        width = function()
            return made.width - wide - SLIDER_NUMBER - indent
        end,
        x = function()
            return -made.width / 2 + indent + (made.width - wide - SLIDER_NUMBER - indent) / 2
        end,
    })
    made:text(function()
        return name(get())
    end, { size = size, color = INK, align = "right", width = SLIDER_NUMBER, x = from(wide + SLIDER_NUMBER / 2 + 16), room = 8 })
    local long = wide - TRACK_ENDS * 2
    local function filled()
        return TRACK_HEIGHT + (long - TRACK_HEIGHT) * math.clamp((get() - least) / (most - least), 0, 1)
    end
    made:text(DPAD_LEFT, { size = size * 1.25, color = INK, x = from(wide - DPAD_AT) })
    made:panel({ width = long, height = TRACK_HEIGHT, radius = TRACK_HEIGHT / 2, color = TRACK, x = from(wide / 2) })
    made:panel({
        height = TRACK_HEIGHT, radius = TRACK_HEIGHT / 2, color = props.color or node.owner.options.color or COLOR,
        width = filled,
        x = function()
            return made.width / 2 - wide + TRACK_ENDS + filled() / 2
        end,
    })
    made:text(DPAD_RIGHT, { size = size * 1.25, color = INK, x = from(DPAD_AT) })
    return made
end

-- A number as the game says it: 9,999,999
local function grouped(number)
    local text, changes = tostring(number), 1
    while changes > 0 do
        text, changes = string.gsub(text, "^(%d+)(%d%d%d)", "%1,%2")
    end
    return text
end

-- A text of the player's, typed on the game's keyboard: get() and set(text). `letters`: as screen.prompt's. With `max`, a
-- number on the number pad instead, up to it: get() and set(number), with `unit` after it
function Node.input(node, text, get, set, props)
    props = props or {}
    local most, unit = props.max, props.unit
    return labeled(node, text, {
        text = if most then function()
            local value = get()
            return if value == nil then "-" elseif unit then `{grouped(value)} {unit}` else grouped(value)
        end else get,
        onPress = function()
            local asked = if most then { max = most, title = text, unit = unit } else { text = get(), letters = props.letters }
            screen.prompt(asked, function(typed)
                if typed then
                    set(typed)
                end
            end)
        end,
    }, props)
end

-- As the DIY app's (MenuRecipe's N_Category_00): a button of its (LRecipeCategory) for each, with an icon of ours, on the base
-- with the L and R of Nook Shopping's (LCatalogCategoryOther, which has them as a part). The one that shows is as
-- LRecipeCategory_Select's last frame, the others as its first; the name's window as wide as the name (AdjustToTextMargin)
local TAB_HEADER, TAB_BUTTON, TAB_MOST = "LCatalogCategoryOther", "LRecipeCategory", 9
local TAB_PITCH, TAB_ROOM, TAB_HEIGHT = 98, 40, 138 -- the base: as wide as its buttons and this (922 for 9, MenuBook's 334 for 3)
local TAB_EVEN_SHIFT, TEXTURE_MAP = -0.5, 0x10 -- CategoryNum's for an even count (0 for odd); nn::ui2d's TexMap size
local TAB_KEY, TAB_KEY_OUT = 318, 4 -- the L and R in N_L_00..02, which put them that far past the base
local TAB_SCALE, TAB_ALPHA = { 0.5, 0.75 }, { 160, 255 } -- N_Icon_00's, not shown and shown
local TAB_INK = { { 65, 50, 35 }, { 229, 80, 0 } } -- P_Icon_00's
local TAB_NAME_INK, TAB_NAME_FONT, TAB_NAME_UP, TAB_NAME_MARGIN, TAB_NAME_HEIGHT = { 241, 235, 201 }, 0.6, 71, 30, 70

-- As the game's animations do: the values as they are in the material
local function setInk(pane, ink)
    for m = 0, pane:materialCount() - 1 do
        local material = pane:material(m)
        for i = 1, 3 do
            material.black[i - 1], material.white[i - 1] = ink[i], ink[i]
        end
    end
end

local function iconTabs(node, tabs, names, get, props)
    if #tabs > TAB_MOST then
        error(`at most {TAB_MOST} tabs with icons`, 3)
    end
    local wide = #tabs * TAB_PITCH + TAB_ROOM
    local made = node:group(with(props, { width = wide, height = (TAB_NAME_UP + TAB_NAME_HEIGHT / 2) * 2 }))
    local function at(i)
        return (i - (#tabs + 1) / 2) * TAB_PITCH
    end
    local header = made:part(TAB_HEADER, { width = wide, height = TAB_HEIGHT })
    header.props.onFrame = function(control)
        local base = control:find("W_CategoryBase_00")
        base.size, base.moved = vector.create(wide, TAB_HEIGHT), true
        -- As LCatalogCategoryOther_CategoryNum keys W_CategoryBase_00C's texture: its bumps between the buttons
        local held = base:material(0)
        if bit32.extract(held.counts, 2, 2) > 0 then
            types.TextureSrt(held.block + bit32.band(held.mapRoom, 3) * TEXTURE_MAP).x = if #tabs % 2 == 0 then TAB_EVEN_SHIFT else 0
        end
        for i = 0, TAB_MOST - 1 do
            control:find(`L_Category_0{i}`).visible = false
        end
        for side, sign in { L = -1, R = 1 } do
            for k = 0, 2 do
                local pane = control:find(`N_{side}_0{k}`)
                pane:moveTo(sign * (wide / 2 + TAB_KEY_OUT - TAB_KEY), pane.translate.y)
            end
        end
    end
    for i, tab in tabs do
        local button = made:part(TAB_BUTTON, { x = at(i), width = TAB_PITCH, height = TAB_PITCH })
        local name = made:text(tab.name, {
            x = at(i), y = TAB_NAME_UP, size = TAB_NAME_FONT / FONT,
            alpha = function()
                return if names[i] == get() then 1 else 0
            end,
        })
        button.props.onFrame = function(control)
            local k = if names[i] == get() then 2 else 1
            local icon = control:find("N_Icon_00")
            icon:resize(TAB_SCALE[k])
            icon.alpha = TAB_ALPHA[k]
            local picture = control:find("P_Icon_00")
            local texture = ui.texture(tab.icon)
            if texture then
                picture:show(texture)
            end
            setInk(picture, TAB_INK[k])
            local window = control:find("W_Base_00")
            window.alpha = if k == 2 then 255 else 0
            window.size, window.moved = vector.create(name.width + TAB_NAME_MARGIN * 2, TAB_NAME_HEIGHT), true
            control:find("W_Base_01").visible, control:find("P_Icon_01").visible = false, false
            control:find("P_Size_00").visible = false -- its size, of a capture
            control:find("T_Category_00").visible = false -- ours is over it
            if name.visual then
                setInk(name.visual, TAB_NAME_INK)
            end
        end
    end
    return made
end

-- Which page of it shows, that L and R change too: get() and set(name). Names, or { name =, icon = } (ui.texture's) as the
-- Critterpedia's. What set changes in the screen shows, with the cursor at its first button; otherwise it is built again
function Node.tabs(node, tabs, get, set, props)
    local of = node.owner
    props = props or {}
    local names = {}
    for i, tab in tabs do
        names[i] = if type(tab) == "table" then tab.name else tab
    end
    local function go(name)
        set(name)
        if of.changed then
            of.focusNumber = 1
        else
            of:rebuild()
        end
    end
    local function turn(by)
        return function()
            go(names[((table.find(names, get()) or 1) - 1 + by) % #names + 1])
        end
    end
    local hasIcons = type(tabs[1]) == "table" -- which show the L and R: not in the bar
    of:key("l", if hasIcons then false else "Previous", turn(-1), { sound = "TabCtrl_SelectPrev" })
    of:key("r", if hasIcons then false else "Next", turn(1), { sound = "TabCtrl_SelectNext" })
    if hasIcons then
        return iconTabs(node, tabs, names, get, props)
    end
    local line = node:row({ gap = props.gap })
    for _, name in names do
        line:button(with(props, {
            text = name, color = if get() == name then props.color or of.options.color or COLOR else OFF,
            onPress = function()
                go(name)
            end,
        }))
    end
    return line
end

-- Containers: what is in them one below the other, side by side, or in `columns`. `gap`, `padding`, `align` ("start",
-- "center", "end"): across. What has no width has the column's; in a row that has one, what is left of it, as much as
-- its `grow` (1)
function Node.column(node, props)
    return add(node, "column", props)
end

function Node.row(node, props)
    return add(node, "row", props)
end

function Node.grid(node, props)
    return add(node, "grid", props)
end

-- A column that is cut to its height, and moves to what has the cursor
function Node.scroll(node, props)
    local made = add(node, "scroll", props)
    made.content = newNode(made.owner, made, "column", { gap = made.props.gap, padding = made.props.padding, align = made.props.align })
    return made
end

local function linesOf(made)
    return math.max(math.ceil(made.ring.count / made.ring.columns), 1)
end

-- What the cells of a list are for, with that line the first of theirs
local function fillList(made, first)
    local list, height = made.ring, made.content.height
    list.first = first
    for at, cell in list.cells do
        local row, column = (at - 1) // list.columns, (at - 1) % list.columns
        local line = first + (row - first) % list.lines
        local index = line * list.columns + column + 1
        local isThere = index <= list.count
        cell.index, cell.isEmpty = if isThere then index else 1, not isThere
        -- past the cells there are more: not to what is past the list
        cell.props.up = if line == first and line > 0 then false else nil
        cell.props.down = if line == first + list.lines - 1 and line < linesOf(made) - 1 then false else nil
        cell:set({ y = height / 2 - list.rowHeight / 2 - line * list.pitch, visible = isThere })
    end
end

-- As many as it wants, of which only those that are seen are there: `count`, a number or a function; `columns`, `rowHeight`,
-- `gap`, `padding`, `around`: lines made past those seen (2). cell(cell, index) says what is in one, which is another's
-- later: what it shows is functions of index(). Or text(index) and value(index), for buttons as the game's. onPress(index),
-- onFocus(index)
function Node.list(node, props)
    local made = add(node, "scroll", props)
    local own = made.props
    local columns, rowHeight, gap, padding = own.columns or 1, own.rowHeight or 80, plain(own.gap, 16), plain(own.padding, 0)
    own.width, own.height = plain(own.width, 600), plain(own.height, 600)
    local text, value = own.text, own.value
    own.text, own.value = nil, nil
    local pitch, width = rowHeight + gap, (own.width - padding * 2 - gap * (columns - 1)) / columns
    made.content = newNode(made.owner, made, "group", { width = own.width })
    made.ring = {
        columns = columns, pitch = pitch, rowHeight = rowHeight, gap = gap, around = own.around or AROUND,
        cells = {}, first = 0, count = 0,
    }
    made.ring.lines = math.ceil(own.height / pitch) + made.ring.around * 2
    for at = 0, made.ring.lines * columns - 1 do
        local cell
        local function of(f)
            return f and function()
                return f(cell.index)
            end
        end
        cell = made.content:button({
            x = padding - own.width / 2 + width / 2 + at % columns * (width + gap), width = width, height = rowHeight, size = own.size,
            color = own.color, text = of(text), value = of(value), onPress = of(own.onPress), onFocus = of(own.onFocus),
        })
        cell.cell, cell.index, cell.of = cell, 1, made
        for _, child in cell.children do
            child.cell = cell
        end
        table.insert(made.ring.cells, cell)
        if own.cell then
            run(own.cell, cell, function()
                return cell.index
            end)
        end
    end
    return made
end

-- A space in a container
function Node.space(node, size)
    return add(node, "group", { width = size or 24, height = size or 24 })
end

-- ---- where everything is -------------------------------------------------------------------------------------------

-- shortcut: of so many letters, the game knows how wide they are; when a text is cut or leaves the screen
local function wrap(text, letters)
    local lines = {}
    for paragraph in string.gmatch(text .. "\n", "(.-)\n") do
        local line = ""
        for word in string.gmatch(paragraph, "%S+") do
            if line ~= "" and (utf8.len(line) or #line) + 1 + (utf8.len(word) or #word) > letters then
                table.insert(lines, line)
                line = word
            else
                line = if line == "" then word else `{line} {word}`
            end
        end
        table.insert(lines, line)
    end
    return table.concat(lines, "\n")
end

local measure

local function measureLine(node, inner, padding, gap) -- a row's
    local free, shares = (inner or 0) - gap * math.max(#node.children - 1, 0), 0
    for _, child in node.children do
        if inner and not plain(child.props.width) and child.kind ~= "image" then
            shares += child.props.grow or 1
        else
            measure(child)
            free -= child.width
        end
    end
    for _, child in node.children do
        if not child.width then
            measure(child, math.max(free * (child.props.grow or 1) / shares, 0))
        end
    end
    local width, height = gap * math.max(#node.children - 1, 0), 0
    for _, child in node.children do
        width += child.width
        height = math.max(height, child.height)
    end
    node.width = if inner then inner + padding * 2 else width + padding * 2
    node.height = plain(node.props.height, height + padding * 2)
    return width
end

local ACROSS = { start = -1, center = 0, ["end"] = 1 }

local function measureContainer(node, given)
    local props, kind, children = node.props, node.kind, node.children
    local padding, gap, across = plain(props.padding, 0), plain(props.gap, 16), ACROSS[props.align or "center"] or 0
    local width = plain(props.width, given)
    local inner = width and width - padding * 2
    if kind == "row" then
        local used = measureLine(node, inner, padding, gap)
        local x, room = -used / 2, node.height - padding * 2
        for _, child in children do
            child.props.x, child.props.y = x + child.width / 2, -across * (room - child.height) / 2
            x += child.width + gap
        end
        return
    end

    local columns = if kind == "grid" then props.columns or 3 else 1
    local cell = if kind == "grid" then inner and (inner - gap * (columns - 1)) / columns else inner
    local widest, tallest, total = 0, 0, 0
    for _, child in children do
        measure(child, if child.kind ~= "image" then cell else nil)
        widest, tallest, total = math.max(widest, child.width), math.max(tallest, child.height), total + child.height
    end
    local rows = math.ceil(#children / columns)
    local cellWidth = cell or widest
    node.width = width or columns * cellWidth + (columns - 1) * gap + padding * 2
    node.height = plain(props.height, (if kind == "grid" then rows * tallest else total) + gap * math.max(rows - 1, 0) + padding * 2)
    local left, y = padding - node.width / 2, node.height / 2 - padding
    for i, child in children do
        local column = (i - 1) % columns
        local height = if kind == "grid" then tallest else child.height
        child.props.x = left + cellWidth / 2 + column * (cellWidth + gap) + across * (cellWidth - child.width) / 2
        child.props.y = y - height / 2
        if column == columns - 1 then
            y -= height + gap
        end
    end
end

-- Its width and height, with the one it can have, and where what is in it is
function measure(node, given)
    local props, kind = node.props, node.kind
    if kind == "column" or kind == "row" or kind == "grid" then
        return measureContainer(node, given)
    end
    local width, height = plain(props.width), plain(props.height)
    if kind == "text" then
        local text, size = props.text, plain(props.size, 32)
        local letters = type(text) == "string" and (utf8.len(text) or #text) or TEXT_ROOM / 4
        width = width or given or letters * size * LETTER
        if props.wrap and type(text) == "string" then
            node.unwrapped = if text == node.wrapped then node.unwrapped else text
            node.wrapped = wrap(node.unwrapped, math.max(width // (size * LETTER), 1))
            props.text = node.wrapped
        end
        local _, breaks = string.gsub(if type(props.text) == "string" then props.text else "", "\n", "")
        height = height or size * LINE * (breaks + 1)
    elseif kind == "image" then
        width = width or height or 128
        height = height or width
    elseif kind == "button" then
        width, height = width or given or 300, height or 80
    elseif kind == "scroll" then
        width, height = width or given or 600, height or 600
    end
    node.width, node.height = width or given or 0, height or 0
    if kind == "scroll" then
        if node.ring then
            node.ring.count = valueOf(props.count)
            node.content.props.height = linesOf(node) * node.ring.pitch - node.ring.gap
        end
        local above = if node.start then plain(node.content.props.y, 0) - node.start else 0
        measure(node.content, node.width)
        node.start = (node.height - node.content.height) / 2
        node.content.props.y = node.start + math.clamp(above, 0, math.max(node.content.height - node.height, 0))
        if node.ring then
            fillList(node, math.min(node.ring.first, math.max(linesOf(node) - node.ring.lines, 0)))
        end
        return
    end
    for _, child in node.children do
        if child.props.inset then
            child.props.width = node.width * HIT_IDLE - node.height * 0.8 -- as round as it is at its ends
        end
        measure(child)
    end
end

-- ---- its layout ----------------------------------------------------------------------------------------------------

local makings = game.scope() -- the screen whose page the game makes: it makes others on other threads
local own -- the blocks of BASE ours are copies of

-- In the screen's heap, gone with it: of what is taken before the game takes all the rest to make the page
local function alloc(of, size)
    local at = of.taken
    of.taken += (size + 7) // 8 * 8
    if of.taken > of.ownEnd then
        error("the screen has too much in it")
    end
    return at
end

local function copyOf(of, block, size)
    local copy = alloc(of, size or block.blockSize)
    mem.copy(copy, block._address, block.blockSize)
    return copy
end

local function keep(block)
    local copy = mem.alloc(block.blockSize)
    mem.copy(copy, block._address, block.blockSize)
    return types.LayoutBlock(copy)
end

local function findOwn(file)
    local found = { before = {}, after = {} }
    local at = file._address + file.headerSize
    local panes, depth, materials = false, 0, nil
    for _ = 1, file.blockCount do
        local block = types.LayoutBlock(at)
        local kind = block.kind
        local name = kind ~= "grp1" and types.LayoutPane(block).name
        if name == "RootPane" then
            panes, found.root = true, keep(block)
        elseif kind == "pas1" then
            found.open = found.open or keep(block)
        elseif kind == "pae1" then
            found.close = found.close or keep(block)
        elseif name == PANEL or name == IMAGE or name == TEXT then
            found[name] = keep(block)
        elseif kind == "grs1" then
            depth += 1
        elseif kind == "gre1" then
            depth -= 1
        elseif kind == "cnt1" or kind == "grp1" and depth == 0 then
            table.insert(found.after, keep(block))
        elseif not panes and kind ~= "usd1" then
            local kept = keep(block)
            table.insert(found.before, kept)
            materials = if kind == "mat1" then types.LayoutMaterials(kept._address) else materials
        end
        at += block.blockSize
    end
    for m = 0, materials.count - 1 do
        local name = types.LayoutMaterial(materials._address + materials.offsets[m]).name
        if string.sub(name, 1, #FILL) == FILL then -- what the game made of a window's has more after it
            found.fill = m
        end
    end
    return found
end

local function wrapperName(node)
    return `N_Mod{node.id}`
end

local function paneName(node)
    return (if node.kind == "text" then "T_Mod" elseif node.kind == "part" or node.kind == "button" then "L_Mod" else "P_Mod") .. node.id
end

local LABEL = 32

local makes = {
    rect = function(of)
        local picture = types.LayoutPicture(copyOf(of, own[IMAGE]))
        picture.material, picture.uvCount = own.fill, 0
        return picture
    end,
    image = function(of)
        return types.LayoutPane(copyOf(of, own[IMAGE]))
    end,
    panel = function(of)
        return types.LayoutPane(copyOf(of, own[PANEL]))
    end,
    text = function(of, node)
        local size = own[TEXT].blockSize
        local text = types.LayoutText(copyOf(of, own[TEXT], size + LABEL))
        text.blockSize, text.labelOffset = size + LABEL, size
        types.LayoutTextLabel(text._address + size).text = "@" .. paneName(node)
        text.position = node.props.align or "center"
        return text
    end,
}

local function makePart(of, layout)
    local size = (types.LayoutParts.size + #layout + 4) // 4 * 4
    local part = types.LayoutParts(copyOf(of, own.root, size))
    part.kind, part.blockSize, part.propertyCount = "prt1", size, 0
    part.magnify, part.part = vector.one, layout
    return part
end

local scissor = types.LayoutUserData.new() -- cut to the pane
scissor.kind, scissor.blockSize = "usd1", types.LayoutUserData.size
scissor.count, scissor.nameOffset, scissor.dataOffset, scissor.values = 1, 0x14, 0x10, 1
scissor.valueKind, scissor.value, scissor.name = 1, 1, "ScissorOn"

local function emit(of, blocks, node)
    local props = node.props
    local wrapper = types.LayoutPane(copyOf(of, own.root))
    wrapper.name, wrapper.visible, wrapper.fades = wrapperName(node), true, true
    wrapper.translate = vector.create(plain(props.x, 0), plain(props.y, 0), 0)
    wrapper.size = vector.create(node.width, node.height)
    table.insert(blocks, wrapper)
    if node.kind == "scroll" then
        table.insert(blocks, scissor)
    end
    table.insert(blocks, own.open)

    local make = makes[node.kind]
    local pane = make and make(of, node) or node.kind == "part" and makePart(of, props.layout) or node.kind == "button" and makePart(of, HIT)
    if pane then
        pane.name, pane.visible, pane.origin = paneName(node), true, 0
        pane.translate, pane.scale, pane.rotate = vector.zero, vector.one, vector.zero
        if node.kind ~= "part" then
            pane.size = vector.create(node.width, node.height)
        end
        table.insert(blocks, pane)
    end
    for _, child in node.children do
        emit(of, blocks, child)
    end
    table.insert(blocks, own.close)
end

local function writeLayout(of, file)
    own = own or findOwn(file)
    local blocks = table.clone(own.before)
    table.insert(blocks, own.root)
    table.insert(blocks, own.open)
    emit(of, blocks, of.root)
    table.insert(blocks, own.close)
    for _, block in own.after do
        table.insert(blocks, block)
    end

    local size = file.headerSize
    for _, block in blocks do
        size += block.blockSize
    end
    local made = types.LayoutFile(alloc(of, size))
    mem.copy(made._address, file._address, file.headerSize)
    made.fileSize, made.blockCount = size, #blocks
    local at = made._address + file.headerSize
    for _, block in blocks do
        mem.copy(at, block._address, block.blockSize)
        at += block.blockSize
    end
    return made
end

types.Layout.build:replace(function(original, layout, result, device, file, ...)
    local making = makings:get()
    if making and not making.written then
        local first = types.LayoutInfo(file._address + file.headerSize)
        if first.kind == "lyt1" and first.name == BASE then
            making.written = true
            file = writeLayout(making, file)
        end
    end
    return original(layout, result, device, file, ...)
end)

ui.onLayout(HIT, function(layout)
    for _, name in { "B_Btn_02", "W_BaseL_00", "W_BaseLoop_00" } do
        layout:plain(name)
    end
    layout:pane("W_Icon_00").visible = false
    layout:pane("T_Text_02").visible = false
    layout:material("W_BaseL_00LT").name = "W_ModBaseLT" -- the animation of the cursor has a color of its own for it
end, BASE)

-- ---- the game makes it ---------------------------------------------------------------------------------------------

types.AmiiboStationBGPage.getLayoutName:replace(function(original, page)
    return if makings:get() then BASE else original(page)
end)

-- Its sounds: those of a layout of the game's, as that layout's page has them. With the events it fires itself, made as
-- the game's key bindings make theirs (0x3c71f50): its buttons', and its tabs' (TabCtrl's, 0x30d0eec)
types.XLinkPageContext.prepare:replace(function(original, context, layout)
    local making = makings:get()
    if not making or making.options.sounds == false then
        return original(context, layout)
    end
    original(context, making.options.sounds or SOUNDS)
    local hold = context.hold
    if hold then
        for _, key in KEYS do
            hold:add(ui.keyEvent(key))
        end
        for _, name in TAB_EVENTS do
            hold:add(name)
        end
    end
end)

types.ViewPage.initializePage:before(function(_, config)
    local making = makings:get()
    if making then
        config.events, config.slots, config.input = 1, 4, not making.options.passive
    end
end)

types.AmiiboStationBGPage.onInitialize:replace(function(original, page)
    local making = makings:get()
    if not making then
        return original(page)
    end
    page:initializeBase()
    if making.options.passive then
        return
    end
    local cursors = types.CursorCount.temp()
    cursors.count = 1
    page:makeNavigator(cursors)
end)

types.ControlParts.make:before(function(_, control, wanted)
    local making = makings:get()
    if making and not making.named then
        making.named = true
        local names = {}
        for _, node in making.nodes do
            if node.kind == "text" then
                table.insert(names, "@" .. paneName(node))
            end
        end
        local array = types.NameArray(alloc(making, types.NameArray.size))
        array.count, array.namesAt = #names, alloc(making, math.max(#names, 1) * types.SafeString.size)
        for i, name in names do
            array.names[i - 1] = name
        end
        wanted.texts = array
    end
end)

-- The game makes room for what the texts of a layout say first: ours say nothing there
types.TextBox.allocate:replace(function(original, box, device, units, drawn)
    local making = makings:get()
    local number = making and tonumber(string.match(box.name, "^T_Mod(%d+)$"))
    local node = number and making.nodes[number]
    if node then
        local room = node.props.room
        if not room then
            room = if type(node.props.text) == "string" then (utf8.len(node.props.text) or #node.props.text) + 1 else TEXT_ROOM
        end
        units, drawn = room * 2, room
    end
    original(box, device, units, drawn)
end)

local function manager()
    local menus = types.MenuSequences.instance()
    local device = menus and menus.device
    return device and device.context
end

-- The game's heap that has room for ours
local function roomOf(sequences)
    local parent = types.HeapMgr.instance():findContainHeap(sequences.heap._address)
    while parent and parent.name:text() ~= HEAP_OF do
        parent = parent.parent
    end
    return parent
end

local function makeHeap(sequences)
    local parent = roomOf(sequences)
    return parent and types.ExpHeap.create(HEAP, "ModScreen", parent, 8, 1, true)
end

-- In the list of the game's, which updates what is there
local function enlist(sequences, sequence)
    local link, list = sequence.link, sequences.sequences
    sequence.context = sequences
    sequences.mutex:lock()
    link.next, link.previous = list.next, list
    list.next.previous = link
    list.next = link
    sequences.count += 1
    sequences.mutex:unlock()
end

local function isListed(sequences, sequence)
    local link, list = sequence.link, sequences.sequences
    local found = false
    sequences.mutex:lock()
    local at = list.next
    while at and at ~= list and not found do
        found, at = at == link, at.next
    end
    sequences.mutex:unlock()
    return found
end

local function delist(sequences, sequence)
    local link = sequence.link
    sequences.mutex:lock()
    link.previous.next, link.next.previous = link.next, link.previous
    sequences.count -= 1
    sequences.mutex:unlock()
end

-- ---- text, colors, focus -------------------------------------------------------------------------------------------

local target = types.TextTarget.new()

local function say(node, text)
    if node.said == text then
        return
    end
    node.said = text
    node.textAt = node.textAt or alloc(node.owner, TEXT_UNITS * 2)
    mem.setutf16(node.textAt, TEXT_UNITS, text)
    target.control = node.control
    types.TextTarget.set(target, "MenuDevice", `modkit:{node.textAt}`)
end

-- A material's colors are linear, ours are as in a picture (sRGB)
local function fill(to, color, shade)
    for i = 1, 3 do
        local part = color[i] / 255
        local linear = if part <= 0.04045 then part / 12.92 else ((part + 0.055) / 1.055) ^ 2.4
        to[i - 1] = math.floor(linear * shade * 255 + 0.5)
    end
end

local function paint(pane, color)
    for m = 0, pane:materialCount() - 1 do
        fill(pane:material(m).white, color, 1)
        pane:material(m).white[3] = 255
    end
end

local function widen(pane, width, height)
    pane.size = vector.create(width, height)
    pane.moved = true
end

local function makeFocusable(page, control)
    local node = control.focusNode
    local navigator = page.view.inputRoot.focusNavigator
    local list, last = navigator.nodes, navigator.nodes.startEnd.prev
    node.navigator = navigator
    node.listNode.prev, node.listNode.next = last, list.startEnd
    last.next, list.startEnd.prev = node.listNode, node.listNode
    list.count += 1
end

local function cursorTo(of, node)
    local wanted = types.FocusTarget.temp()
    wanted.page, wanted.control, wanted.player = of.page.view, node.control, of.player
    types.FocusTarget.set(wanted)
end

-- ---- a node that is there ------------------------------------------------------------------------------------------

local function resize(node)
    local width, height = node.width, node.height
    if node.kind == "panel" then
        local scale = plain(node.props.radius, PANEL_RADIUS) / PANEL_RADIUS
        scale = math.min(scale, math.min(width, height) / 2 / PANEL_RADIUS)
        node.visual:resize(scale)
        widen(node.visual, width / scale, height / scale)
    elseif node.kind == "text" then
        local scale = node.props.size * FONT
        node.visual:resize(scale)
        widen(node.visual, width / scale, height / scale)
    elseif node.kind == "button" then
        local scale = height / HIT_HEIGHT
        local across = math.min(scale, width / HIT_ENDS)
        node.visual.scale = vector.create(across, scale)
        node.visual.moved = true
        for _, name in { "W_BaseL_00", "W_BaseLoop_00", "B_Btn_02" } do
            widen(node.control:find(name), width / across, HIT_HEIGHT)
        end
    elseif node.visual and node.kind ~= "part" then
        widen(node.visual, width, height)
    end
    widen(node.pane, width, height)
end

local setters = {
    x = function(node, value)
        node.pane:moveTo(value, node.pane.translate.y)
    end,
    y = function(node, value)
        node.pane:moveTo(node.pane.translate.x, value)
    end,
    width = function(node, value)
        node.width = value
        resize(node)
    end,
    height = function(node, value)
        node.height = value
        resize(node)
    end,
    radius = resize,
    size = resize,
    scale = function(node, value)
        node.pane:resize(value)
    end,
    rotate = function(node, value)
        node.pane.rotate = vector.create(0, 0, value)
        node.pane.moved = true
    end,
    alpha = function(node, value)
        node.pane.alpha = math.clamp(math.floor(value * 255 + 0.5), 0, 255)
    end,
    visible = function(node, value)
        node.pane.visible = value
        node.owner.relinks = true
    end,
    color = function(node, value)
        if node.kind == "button" then
            if node.props.pill then
                local base, stripes = node.control:find("W_BaseL_00"), node.control:find("W_BaseLoop_00"):material(1)
                paint(base, if node.isEnabled == false then OFF else value)
                fill(stripes.white, value, STRIPES)
                fill(stripes.black, value, STRIPES_DARK)
            end
        elseif node.visual and node.kind ~= "part" then
            paint(node.visual, value)
        end
    end,
    text = function(node, value)
        if node.owner.isReady then
            say(node, tostring(value or ""))
        end
    end,
    texture = function(node, value)
        node.visual.visible = false
        if node.textureName ~= value or not node.borrowed then
            if node.borrowed then
                node.borrowed:drop()
            end
            node.textureName, node.borrowed = value, value and ui.borrow(value)
        end
        node.wants = node.borrowed
    end,
}

local function apply(node, key, value)
    local setter = setters[key]
    if setter and value ~= nil then
        setter(node, value)
    end
end

-- Changes it: node:set({ x = 10, color = { 255, 0, 0 } })
function Node.set(node, props)
    for key, value in props do
        node.props[key] = value
        node.asked[key] = nil
        if node.page and node.page == node.owner.page then -- not of what was before
            apply(node, key, valueOf(value))
        end
    end
    return node
end

local EASE = {
    linear = function(t) return t end,
    out = function(t) return 1 - (1 - t) ^ 3 end,
    ["in"] = function(t) return t ^ 3 end,
    inOut = function(t) return if t < 0.5 then 4 * t ^ 3 else 1 - (2 - 2 * t) ^ 3 / 2 end,
    back = function(t) return 1 + 2.7 * (t - 1) ^ 3 + 1.7 * (t - 1) ^ 2 end,
}

local function between(from, to, t)
    if type(to) ~= "table" then
        return from + (to - from) * t
    end
    local made = {}
    for i, value in to do
        made[i] = from[i] + (value - from[i]) * t
    end
    return made
end

local FIRST = { x = 0, y = 0, scale = 1, alpha = 1, rotate = 0 }

-- To other numbers or colors in some seconds. `ease`: "linear", "out", "in", "inOut", "back"; done() at the end
function Node.tween(node, props, seconds, ease, done)
    for key, to in props do
        local from = valueOf(node.props[key])
        if from == nil then
            from = FIRST[key] or node[key] or to
        end
        node.tweens[key] = {
            from = from, to = to, time = 0, seconds = math.max(seconds, 0.001), ease = EASE[ease or "out"] or EASE.out, done = done,
        }
        done = nil
    end
    return node
end

local function advance(node, passed)
    for key, tween in node.tweens do
        tween.time += passed
        local t = math.min(tween.time / tween.seconds, 1)
        local value = between(tween.from, tween.to, tween.ease(t))
        node.props[key] = value
        apply(node, key, value)
        if t == 1 then
            node.tweens[key] = nil
            if tween.done then
                run(tween.done)
            end
        end
    end
end

-- What of its is a function
local function ask(node)
    if node.cell and node.cell.isEmpty then
        return
    end
    for key, value in node.props do
        if setters[key] and type(value) == "function" then
            local now = run(value)
            local was = node.asked[key]
            if now ~= was or type(now) == "table" then
                node.asked[key] = now
                apply(node, key, now)
                if now == nil and key == "texture" then
                    setters.texture(node, nil)
                end
            end
        end
    end
    if node.wants then
        local texture = node.wants:info()
        if texture then
            node.wants = nil
            node.visual.visible = node.visual:show(texture)
        end
    end
    if node.kind == "button" then
        local enabled = node.props.enabled
        enabled = if type(enabled) == "function" then run(enabled) == true else enabled ~= false
        if enabled ~= node.isEnabled then
            node.isEnabled = enabled
            apply(node, "color", valueOf(node.props.color))
        end
    end
end

local DEFAULT_COLOR = { text = INK, image = WHITE, rect = WHITE, panel = WHITE, button = COLOR }

local function start(node)
    local of = node.owner
    node.page = of.page
    local root = of.page:root()
    node.pane = root:find(wrapperName(node))
    node.visual = DEFAULT_COLOR[node.kind] and root:find(paneName(node))
    if node.kind == "text" then
        local parts = root.parts
        for i = 0, parts.textCount - 1 do
            local text = parts.texts[i]
            if text.pane and text.pane.pane.name == paneName(node) then
                node.control = text
            end
        end
    elseif node.kind == "button" or node.kind == "part" then
        node.control = of.page:pane("/" .. paneName(node))
        node.visual = node.control.rootPane and node.control.rootPane.pane
    end
    if node.kind == "image" then
        node.visual.visible = false -- until its texture is there
    end
    if node.kind == "button" then
        local pill = node.props.pill
        node.control:find("W_BaseL_00").visible = pill
        node.control:find("W_BaseLoop_00").visible = pill
        if not of.options.passive then
            makeFocusable(of.page, node.control)
            node.control:setFocusable(of.player, true)
        end
        node.isEnabled = true
    end
    if node.kind ~= "part" then
        resize(node)
    end
    node.props.color = node.props.color or (node.kind == "button" and of.options.color) or DEFAULT_COLOR[node.kind]
    for key, value in node.props do
        if key ~= "x" and key ~= "y" and key ~= "width" and key ~= "height" and type(value) ~= "function" then
            apply(node, key, value)
        end
    end
    ask(node)
end

-- ---- the D-pad -----------------------------------------------------------------------------------------------------

local function place(node, x, y)
    node.atX, node.atY = x + plain(valueOf(node.props.x), 0), y + plain(valueOf(node.props.y), 0)
    for _, child in node.children do
        place(child, node.atX, node.atY)
    end
end

local TURNS = { left = "onLeft", right = "onRight" }
local WAYS = { up = { 0, 1 }, down = { 0, -1 }, left = { -1, 0 }, right = { 1, 0 } }

local function isShown(node)
    while node do
        if valueOf(node.props.visible) == false then
            return false
        end
        node = node.parent
    end
    return true
end

-- Not one that is cut off by a scroll the other is not in
local function isSeen(from, to)
    local at = to.parent
    while at do
        if at.kind == "scroll" and math.abs(to.atY - at.atY) > (at.height + to.height) / 2 then
            local inside = from.parent
            while inside and inside ~= at do
                inside = inside.parent
            end
            return inside == at
        end
        at = at.parent
    end
    return true
end

-- The nearest of the others that way, first of those it is in front of
local function link(of)
    place(of.root, 0, 0)
    local buttons = {}
    for _, node in of.nodes do
        if node.kind == "button" and not of.options.passive then
            node.control:setFocusable(of.player, isShown(node))
            if isShown(node) then
                table.insert(buttons, node)
            end
        end
    end
    of.buttons = buttons
    for _, from in buttons do
        for direction, way in WAYS do
            local best, least = nil, math.huge
            for _, to in buttons do
                local x, y = to.atX - from.atX, to.atY - from.atY
                local along = x * way[1] + y * way[2]
                local half = if way[1] ~= 0 then { from.width, to.width, from.height, to.height }
                    else { from.height, to.height, from.width, to.width }
                local apart = math.abs(if way[1] ~= 0 then y else x)
                local gap = along - (half[1] + half[2]) / 2
                local beside = math.max(apart - (half[3] + half[4]) / 2, 0)
                if along > 1 and isSeen(from, to) and gap > -math.min(half[1], half[2]) / 2 then
                    local score = math.max(gap, 0) + beside * 2 + apart * 0.01 + along * 0.001
                    if score < least - 0.01 then
                        best, least = to, score
                    end
                end
            end
            local chosen = from.props[direction]
            local turns = from.props[TURNS[direction]]
            if chosen == nil and (not turns or from.props.isPolite) then
                chosen = best
            end
            from.turns = from.turns or {}
            from.turns[direction] = if chosen then nil else turns
            from.control:link(direction, (chosen or from).control) -- without one, the game looks for the nearest
        end
    end
end

-- ---- a screen ------------------------------------------------------------------------------------------------------

local Screen = {}
Screen.__index = Screen

local open = {} -- those that are, the last one over the others
local closed = {} -- pages that are not drawn any more soon

-- `build(root)` says what it has, each time it opens: root is a group, the 1920 by 1080 of the screen. `onOpen`, `onClose`,
-- `onUpdate(seconds)`, `onBack` (B, when there is nothing to go back to; it closes without), `keys` ({ x = { "Sort", f } }),
-- `frame(root)`: the node `build` gets instead, with what is around it each time, `color`: of its buttons, `title`: what
-- screen.title is, until go() says another, `guides` (false: nothing in the bar at the bottom), `hold` (false: the player can
-- move meanwhile), `fade` (seconds), `passive`: only there to see, over the game, until it is closed
function screen.new(options)
    if type(options.build) ~= "function" then
        error("a screen has a build function", 2)
    end
    return setmetatable({
        options = options, player = 0, isOpen = false, stack = {}, nodes = {}, lists = {}, keys = {}, pulses = {}, pad = {},
    }, Screen)
end

-- The one with the cursor
local function top()
    for i = #open, 1, -1 do
        if not open[i].options.passive then
            return open[i]
        end
    end
    return nil
end

local hints = {} -- by key and text

local function hint(key, text, player)
    local name = `{key} {text}`
    local entry = hints[name]
    if not entry then
        entry = types.KeyGuideEntry.new()
        hints[name] = entry
        entry.key = key
        entry.keyAlt, entry.key2, entry.key2Alt = -1, -1, -1
        entry.overrideKey, entry.overrideKeyAlt, entry.iconIndex = -1, -1, -1
        entry.label:set(`modkit:{(acnh.utf16(text))}`)
    end
    entry.player = player
    return entry
end

local function hideCursor()
    local menus = types.MenuSequences.instance()
    if menus then
        menus.cursor.hides = true
    end
end

local function fillBar(of)
    local menus = types.MenuSequences.instance()
    local bar = menus and menus.keyGuide
    if not bar then
        return
    end
    if not of then -- as the phone does, put away
        bar.empties, bar.hides = true, true
        return hideCursor()
    end
    bar.replaces = true
    local keys = {}
    for key, what in of.keys do
        if what[1] then
            table.insert(keys, key)
        end
    end
    table.sort(keys)
    for _, key in keys do
        bar:addGuide(hint(key, of.keys[key][1], of.player), true)
    end
    if of.options.guides ~= false then
        bar:addGuide(hint("b", "Back", of.player), true)
        bar:addGuide(hint("a", "Select", of.player), true)
    end
end

local function dispose(page)
    if page.sequence then
        page.sequences:deactivate(page.sequence)
        page.frames = 0
        table.insert(closed, page)
    end
end

-- The files of the layouts our screens have (BASE and the parts'), loaded once and kept: by the manager of a holder of
-- pages that has no page, in heaps of its own. Each is our own, though a page of the game's has one of the name: that one
-- goes when the page does, and what shares it is cut from it (0x3ba4040). Ours are the latest in the game's group, so a
-- page's manager finds them first there and shares them, counted (0x3ba21a0). Their textures and shaders are made here,
-- while no page shares them: else the first page that needs one makes it, and the next ones use that page's
local files = { held = {} } -- and holder, parent: the heap it is in, heap and heapName: its first heap's, in the parent
local heapScope = types.EuiHeapScope.new()

-- What the game and ui2d make without a heap goes in this one while f runs
local function inHeap(heap, f)
    local thread = types.ThreadMgr.threadOf(types.ThreadMgr.instance().threadSlot)
    local was = thread.currentHeap
    local scopes = types.EuiHeaps(acnh.address("Eui::heapScopes"))
    thread.currentHeap = heap
    scopes.mutex:lock()
    heapScope.heap, heapScope.previous = heap, scopes.top
    scopes.top = heapScope
    local good, problem = pcall(f)
    scopes.top = heapScope.previous
    scopes.mutex:unlock()
    thread.currentHeap = was
    if not good then
        error(problem, 0)
    end
end

-- A layout's textures (its txl1's), and the layouts of its parts (its prt1s'), wanted: each in an archive of its own,
-- as all the game's are
local function holdLayout(archive, name, wanted)
    local accessor = archive:files()
    local at = accessor:find("blyt", `{name}.bflyt`)
    if at == 0 then
        return
    end
    local file = types.LayoutFile(at)
    local device = types.Graphics.instance().device
    at += file.headerSize
    for _ = 1, file.blockCount do
        local block = types.LayoutBlock(at)
        if block.kind == "txl1" then
            local textures = types.LayoutTextures(at)
            local offsets = textures.offsets -- from where they are
            for t = 0, textures.count - 1 do
                accessor:acquireTexture(device, types.LayoutName(offsets._address + offsets[t]).name)
            end
        elseif block.kind == "prt1" then
            local properties = types.LayoutParts(at).propertyCount
            local part = types.LayoutName(at + types.LayoutParts.size + properties * types.LayoutPartsProperty.size).name
            if not files.held[part] and not table.find(wanted, part) then
                table.insert(wanted, part)
            end
        end
        at += block.blockSize
    end
end

-- The archive's shader, as its first material makes it: with a CBUS variation when there is one, whose 4 textures are
-- enough for a NORM one too (the first decides, 0x3a27800)
local function holdShader(archive)
    local accessor = archive:files()
    local at = accessor:find("bgsh", "__ArchiveShader.bushvt")
    if at == 0 then
        return
    end
    local chosen
    local variation = at + types.ShaderVariations.size
    for _ = 1, types.ShaderVariations(at).count do
        local it = types.ShaderVariation(variation)
        if not chosen or it.kind == "CBUS" and chosen.kind ~= "CBUS" then
            chosen = it
        end
        variation += types.ShaderVariation.size + it.count * 4 -- its words
    end
    if chosen then
        accessor:acquireArchiveShader(types.Graphics.instance().device, chosen.kind, chosen.count,
            chosen._address + types.ShaderVariation.size)
    end
end

-- Used by us, as a page's layout uses it (0x3b9b390 adds it to the users)
local function use(archive, heap)
    local users = archive.users
    local room = heap:tryAlloc(users.offset + types.ListNode.size, 8)
    if not room then
        error("no room for a screen now")
    end
    local node, ends = types.ListNode(room._address + users.offset), users.startEnd
    local last = ends.prev
    ends.prev, node.prev, node.next = node, last, ends
    if last then
        last.next = node
    end
    users.count += 1
end

-- Whether our holder is still in the parent: one made again where it was has none of ours
local function isKept(parent)
    if files.parent ~= parent or not files.heap then
        return false
    end
    for _, child in parent.children:items() do
        if child._address == files.heap and child.name:text() == files.heapName then
            return true
        end
    end
    return false
end

local function holdFiles(sequences, layouts)
    local parent = roomOf(sequences)
    if not parent then
        error("no room for a screen now")
    end
    if not isKept(parent) then
        local room = parent:tryAlloc(types.PageHolder.size, 8)
        if not room then
            error("no room for a screen now")
        end
        local holder = types.PageHolder(room._address)
        holder:construct("ModLayouts")
        holder:setUp(parent, false, false)
        files.holder, files.parent, files.held, files.heap = holder, parent, {}, nil
    end
    local wanted = {}
    for _, name in layouts do
        if not files.held[name] and not table.find(wanted, name) then
            table.insert(wanted, name)
        end
    end
    if #wanted == 0 then
        return
    end
    files.holder:addSlot("ModLayouts")
    local slot = files.holder.slot
    if not files.heap then
        files.heap, files.heapName = slot.heap._address, slot.heap.name:text()
    end
    inHeap(slot.heap, function()
        local group = slot.files.group
        group.mutex:lock()
        local good, problem = pcall(function()
            local i = 1
            while wanted[i] do -- what is in them is wanted too
                local name = wanted[i]
                files.held[name] = true
                local room = slot.heap:tryAlloc(types.LayoutArchive.size, 8) or error("no room for a screen now")
                local archive = types.LayoutArchive(room._address)
                archive:construct(slot.files)
                archive:load(name, false, group.loadFlag)
                use(archive, slot.heap)
                if archive.hasLayout then
                    holdShader(archive)
                    holdLayout(archive, name, wanted)
                end
                i += 1
            end
        end)
        group.mutex:unlock()
        if not good then
            error(problem, 0)
        end
    end)
    slot.heap:adjust()
end

-- Its nodes, in the order they are drawn
local function collect(of)
    of.nodes, of.lists = {}, {}
    local function visit(node)
        table.insert(of.nodes, node)
        node.id = #of.nodes
        node.width, node.height, node.said, node.textAt, node.isEnabled = nil, nil, nil, nil, nil
        node.asked = {}
        if node.ring then
            table.insert(of.lists, node)
        end
        for _, child in node.children do
            visit(child)
        end
    end
    visit(of.root)
end

-- The game's page, of what `build` says, or of the nodes there are
local function makePage(of, build)
    local sequences = manager()
    if not sequences then
        error("no room for a screen now")
    end
    of.page, of.buttons, of.decided, of.focused, of.isReady = nil, {}, nil, nil, false
    of.written, of.named, of.sequences = false, false, sequences
    if build then
        of.keys = table.clone(of.options.keys or {})
        of.root = newNode(of, nil, "group", { width = 1920, height = 1080 })
        run(build, if of.options.frame then run(of.options.frame, of.root) else of.root, of)
    end
    of.changed = false
    collect(of)
    measure(of.root)
    local layouts = { BASE }
    for _, node in of.nodes do
        if node.kind == "button" or node.kind == "part" then
            table.insert(layouts, node.props.layout or HIT)
        end
    end
    holdFiles(sequences, layouts)

    local heap = makeHeap(sequences)
    if not heap then
        error("no room for a screen now")
    end
    local good, problem = pcall(function()
        local own = heap:tryAlloc(OWN, 8) or error("no room for a screen now")
        of.taken, of.ownEnd = own._address, own._address + OWN
        for at = of.taken, of.ownEnd - 1, ZEROS * 2 do
            mem.setutf16(at, ZEROS, "")
        end
        -- A manager only for it: the game's can be in use on other threads
        local its = types.SequenceMgr(alloc(of, types.SequenceMgr.size))
        mem.copy(its._address, sequences._address, types.SequenceMgr.size)
        its.heap, its.count = heap, 0
        its.sequences.next, its.sequences.previous = its.sequences, its.sequences
        its.mutex.locks, its.mutex.owner, its.mutex.state = 0, 0, 0
        local made = makings:with(of, types.ScreenMaker.make, its, "ModScreenSeq", nil)
        of.sequence = made or error("the game made no page")
    end)
    if not good then
        heap:destroy() -- nothing of the game's has it yet: the sequence is only enlisted after
        error(problem, 0)
    end
    of.heap = heap
    enlist(sequences, of.sequence)
end

local function firstLine(node)
    local list = node.ring
    local above = (plain(node.content.props.y, 0) - node.start) // list.pitch
    return math.clamp(above - list.around, 0, math.max(linesOf(node) - list.lines, 0))
end

local function moveContent(node, above)
    node.content:set({ y = node.start + math.clamp(above, 0, math.max(node.content.height - node.height, 0)) })
end

-- The cell of what is at an index of a list, which shows it
local function showIndex(node, index)
    local list = node.ring
    index = math.clamp(index, 1, math.max(list.count, 1))
    local line = (index - 1) // list.columns
    moveContent(node, line * list.pitch - (node.height - list.rowHeight) / 2)
    fillList(node, firstLine(node))
    return list.cells[line % list.lines * list.columns + (index - 1) % list.columns + 1]
end

local function show(of, build)
    local focused = of.focused
    local index = focused and table.find(of.buttons, focused)
    makePage(of, build)
    of.sequence.player = of.player
    for _, node in of.nodes do
        start(node)
    end
    link(of)
    of.root.pane.visible = false
    of.sequences:activate(of.sequence)
    of.sequence:requestAppear()
    local wanted = of.focusNumber
    of.focusNumber = nil
    if not build and not wanted then
        local stays = focused and not focused.isRemoved
        wanted, of.focused = if stays then focused else index, if stays then focused else nil
    end
    wanted = wanted or 1
    if type(wanted) == "table" and getmetatable(wanted) ~= Node then -- of a list
        local list = of.lists[wanted.list]
        wanted = if list then showIndex(list, wanted.index) else 1
    end
    of.focusWanted = wanted
    if top() == of and not of.waits then
        fillBar(of)
    end
end

local function pageNow(of)
    return { sequence = of.sequence, heap = of.heap, sequences = of.sequences, view = of.page and of.page.view, root = of.root }
end

local function setCovered(of, isCovered)
    local over = of.over
    local view = over and (over.page or over).view
    if view then
        view.inputRoot.disabled = isCovered
        if not isCovered and over.page then
            over.focusWanted = over.focused
        end
    end
end

-- Whether the player waits now, as for a menu of the game's: not when they do something else
local function hold(player)
    local locks = types.PlayerControlLockMgr.instance()
    local at = mem.temp(1)
    mem.write("u8", at, player)
    return locks ~= nil
        and not types.PlayerControlLockMgr.isPlayerLocked(at, 0)
        and types.PlayerAction.beginCategory(MENU, at, 0)
        and types.PlayerControlLockMgr.acquire(locks, at, NOBODY, MENU_LOCK)
end

local function release(player)
    local at = mem.temp(1)
    mem.write("u8", at, player)
    types.PlayerControlLockMgr.releaseMenuLock(at)
end

local shut

function shut(of)
    for _, other in table.clone(open) do
        if other.over == of then
            shut(other)
        end
    end
    of.isOpen, of.leaving, of.cameOut = false, nil, nil
    if of.holds then
        of.holds = false
        release(of.player)
    end
    table.remove(open, table.find(open, of))
    dispose(pageNow(of))
    dispose(of.before or {})
    of.before = nil
    of.sequence, of.page, of.nodes = nil, nil, {}
    if not of.options.passive then
        setCovered(of, false)
        if not of.over or of.over.page then
            fillBar(of.over)
        end
    end
    if of.options.onClose then
        run(of.options.onClose)
    end
end

-- What it was shows until the new one does. Without `build`, the same nodes
local function replace(of, build)
    local before = pageNow(of)
    of.sequence, of.build = nil, build or of.build
    if not build then
        before.root = nil
    end
    local good, problem = pcall(show, of, build)
    if of.before or not good then
        dispose(before)
    elseif before.sequence then
        if not of.options.passive then
            before.view.inputRoot.disabled = true
        end
        of.before = before
    end
    if not good then
        print(`a screen: {problem}`)
        shut(of)
    end
    return good
end

-- The game's page shows: its texts can be said
-- As the game's apps open from the phone and close back to it, the Critterpedia's (MenuBook_In's and _Out's N_InOut_00):
-- their keys, { frame, value, slope }, at 30 frames a second
local FROM_PHONE = {
    x = { { 0, 0, 0 } },
    y = { { 0, 0, 0 } },
    scale = { { 0, 1, 0 } },
    alpha = { { 0, 0, 0 }, { 5, 255, 0 } },
}
local FROM_PHONE_FRAMES, ANIMATION_FPS = 8, 30
local TO_PHONE = {
    x = { { 0, 0, 0 } },
    y = { { 0, 0, 0 } },
    scale = { { 0, 1, 0 }, { 1, 1, 0 }, { 1, 1, -0.02 }, { 8, 0.8, 0 } },
    alpha = { { 1, 255, 0 }, { 8, 0, 0 } },
}
local TO_PHONE_FRAMES = 8

-- A layout animation's curve at a frame: Hermite between its keys, a step where two are at one frame
local function curveAt(keys, frame)
    local at = 1
    for i, key in keys do
        if key[1] <= frame then
            at = i
        end
    end
    local a, b = keys[at], keys[at + 1]
    if frame <= a[1] or not b or b[1] == a[1] then
        return a[2]
    end
    local long = b[1] - a[1]
    local t = (frame - a[1]) / long
    local t2, t3 = t * t, t * t * t
    return (2 * t3 - 3 * t2 + 1) * a[2] + (t3 - 2 * t2 + t) * a[3] * long + (3 * t2 - 2 * t3) * b[2] + (t3 - t2) * b[3] * long
end

-- Its root as the curves are at a time, in frames: the next time, nil when it is at the end
local function animate(of, curves, frames, at, passed)
    local frame = math.min(at, frames)
    local pane = of.root.pane
    pane:moveTo(curveAt(curves.x, frame), curveAt(curves.y, frame))
    pane:resize(curveAt(curves.scale, frame))
    pane.alpha = math.clamp(math.floor(curveAt(curves.alpha, frame) + 0.5), 0, 255)
    return if frame < frames then at + passed * ANIMATION_FPS else nil
end

local function becomeReady(of)
    of.isReady = true
    if of.fromPhone then
        of.fromPhone, of.appearing, of.cameOut = nil, 0, true
    end
    for _, node in of.nodes do
        if node.kind == "text" then
            apply(node, "text", valueOf(node.props.text))
        end
    end
    of.root.pane.visible = true
    dispose(of.before or {})
    of.before = nil
end

-- From the next frame: over the screen that is, over a page of the game's (ui's), whose buttons wait, or over the game, whose
-- player does: it does not open when they can't for a while, as a menu of the game's. Over the phone's apps, it opens and
-- closes as the game's apps do there
function Screen.open(of, over, player)
    if of.isOpen then
        return
    end
    of.over = if of.options.passive then nil else over or top()
    of.player = player or (of.over and of.over.sequence and of.over.sequence.player) or 0
    of.isOpen, of.build, of.stack, of.title, of.wanted = true, nil, {}, of.options.title, { opens = true, tries = TRIES }
    local menus = types.MenuSequences.instance()
    local phone = menus and menus.device
    of.fromPhone = of.options.comesOut ~= false and phone ~= nil and over ~= nil and over.sequence ~= nil
        and over.sequence._address == phone._address
    table.insert(open, of)
end

function Screen.close(of)
    of.wanted = { closes = true }
end

-- Built again, with what it has now
function Screen.rebuild(of)
    of.wanted = of.wanted or { rebuilds = true }
end

-- Something else in it, which back() and B come back from
function Screen.go(of, build, title)
    of.wanted = { build = build, title = title }
end

function Screen.back(of)
    of.wanted = { backs = true }
end

-- Whether a screen is over a page
function screen.isOver(page)
    for _, of in open do
        if of.over == page then
            return true
        end
    end
    return false
end

-- Whether one over a page shows: it is built
function screen.isShownOver(page)
    for _, of in open do
        if of.over == page and of.isReady then
            return true
        end
    end
    return false
end

function screen.closeOver(page)
    for _, of in table.clone(open) do
        if of.over == page and of.isOpen then
            shut(of)
        end
    end
end

-- The cursor to a button, or to what is at an index of a list
function Screen.focus(of, node, index)
    of.focusWanted = if index and node.page then showIndex(node, index) else node
end

-- What a button of the pad does ("x"), as `keys`, or nothing without `text`; with `text` false, not in the bar.
-- { repeats = true }: again while held; { sound = "TabCtrl_SelectNext" }: the event of the screen's sounds it plays, the
-- button's ("KEY_X") without, as the game's pages have for theirs
function Screen.key(of, key, text, f, options)
    options = options or {}
    of.keys[key] = if text == nil
        then nil
        else { text, f, repeats = options.repeats, sound = options.sound or ui.keyEvent(key) }
end

-- Plays what the screen's sounds (`sounds`) have for one of its events: false when they have nothing for it
function Screen.sound(of, name)
    return of.page ~= nil and of.page:sound(name)
end

-- Whether a button of the pad is
function Screen.held(of, key)
    return of.pad.held ~= nil and of.pad.held[key] == true
end

-- How far right and up the "left" or "right" one is, -1 to 1
function Screen.stick(of, name)
    local at = of.pad[name]
    return if at then at.x else 0, if at then at.y else 0
end

local function indexOfFocused(of)
    local node = of.focused
    if node and node.of then
        return { list = table.find(of.lists, node.of), index = node.index }
    end
    return node and table.find(of.buttons, node)
end

-- Into the phone first, when it came out of it
local function leave(of)
    of:sound("Out")
    if of.cameOut and of.isReady and of.sequence then
        of.leaving, of.appearing = 0, nil
        hideCursor()
    else
        shut(of)
    end
end

local function change(of)
    local wanted = of.wanted
    of.wanted = nil
    if wanted.closes then
        leave(of)
    elseif wanted.opens then
        if of.options.passive and not (manager() and acnh.player()) then
            of.wanted = wanted
            return
        end
        local holds = not of.over and not of.options.passive and of.options.hold ~= false
        of.holds = holds and hold(of.player)
        if holds and not of.holds then
            if wanted.tries > 1 then
                of.wanted = { opens = true, tries = wanted.tries - 1 }
                return
            end
            of.isOpen = false
            table.remove(open, table.find(open, of))
            if of.options.onClose then
                run(of.options.onClose)
            end
        elseif replace(of, of.options.build) then
            setCovered(of, true)
            local fade = if of.fromPhone then 0 else of.options.fade or 0.15 -- coming out of the phone fades it
            if fade > 0 then
                of.root:set({ alpha = 0 }):tween({ alpha = 1 }, fade)
            end
            if of.options.onOpen then
                run(of.options.onOpen)
            end
        end
    elseif wanted.rebuilds then
        of.focusNumber = indexOfFocused(of)
        replace(of, of.build)
    elseif wanted.build then
        table.insert(of.stack, { build = of.build, title = of.title, focus = indexOfFocused(of) })
        of.title = wanted.title or of.title
        replace(of, wanted.build)
    else
        local before = table.remove(of.stack)
        if before then
            of.focusNumber, of.title = before.focus, before.title
            replace(of, before.build)
        elseif of.options.onBack then
            run(of.options.onBack)
        else
            leave(of)
        end
    end
end

-- Moves to what has the cursor
local function scroll(node, passed)
    local of, focused = node.owner, node.owner.focused
    local content, at, offset = node.content, focused, 0
    local _, up = of:stick("right")
    if not node.ring and top() == of and math.abs(up) > STICK_STILL then
        node.free = focused or true -- until the cursor goes to another
        return moveContent(node, plain(content.props.y, 0) - node.start - up * STICK_SCROLL * passed)
    elseif node.free == (focused or true) then
        return
    end
    node.free = nil
    while at and at ~= content do
        offset += plain(valueOf(at.props.y), 0)
        at = at.parent
    end
    if not at then
        return
    end
    local y, half = plain(content.props.y, 0), node.height / 2
    local top, bottom = offset + focused.height / 2 + MARGIN, offset - focused.height / 2 - MARGIN
    local wanted
    if content.height / 2 - bottom <= node.height then
        wanted = node.start -- the first texts with the first buttons
    else
        wanted = math.clamp(y, math.min(-half - bottom, half - top), math.max(-half - bottom, half - top))
    end
    wanted = math.clamp(wanted, node.start, node.start + math.max(content.height - node.height, 0))
    if wanted ~= y then
        y = if math.abs(wanted - y) < 1 then wanted else y + (wanted - y) * SCROLL
        content.props.y = y
        apply(content, "y", y)
        of.relinks = of.relinks or y == wanted
    end
end

-- Cells for what is seen now
local function updateList(node)
    local list = node.ring
    local count = valueOf(node.props.count)
    local isOther = count ~= list.count
    if isOther then
        local above = plain(node.content.props.y, 0) - node.start
        list.count = count
        node.content.height = linesOf(node) * list.pitch - list.gap
        node.start = (node.height - node.content.height) / 2
        moveContent(node, above)
    end
    local first = firstLine(node)
    if isOther or first ~= list.first then
        fillList(node, first)
    end
end

-- Whether a button that is held counts now: at first, and again as the game's do
local function pulse(of, name, isHeld)
    local frames = if isHeld then of.pulses[name] else 0
    of.pulses[name] = if isHeld then frames and frames + 1 else 0
    if not isHeld or not frames then -- it was before
        return false
    end
    local input = of.page.view.inputRoot
    local past = frames - input.repeatDelay
    return frames == 0 or past >= 0 and past % math.max(input.repeatInterval, 1) == 0
end

local function press(of)
    local x, y = of:stick("left")
    local isSide = math.abs(x) > STICK and math.abs(x) > math.abs(y)
    local node = of.focused
    if of.turned ~= node then
        of.turned, of.pulses.left, of.pulses.right = node, nil, nil
    end
    for _, way in { "left", "right" } do
        local isHeld = of:held(way) or isSide and (x < 0) == (way == "left")
        local f = node and node.isEnabled and node.turns and node.turns[way]
        if pulse(of, way, isHeld) and f then
            run(f)
        end
    end
    for key, what in of.keys do
        if what.repeats and pulse(of, `key {key}`, of:held(key)) then
            of:sound(what.sound)
            run(what[2])
        end
    end
end

local function update(of, passed)
    if not game.isLoaded(of.build or of.options.build) then
        return shut(of) -- its mod is loaded again
    end
    if of.leaving then
        if of.sequence then
            of.page.view.inputRoot.disabled = true
            of.leaving = animate(of, TO_PHONE, TO_PHONE_FRAMES, of.leaving, passed)
        end
        if not of.leaving or not of.sequence then
            shut(of)
        end
        return
    end
    local isOver = of.options.passive or top() == of and not of.waits -- a page that is made now is over the others
    if of.wanted and not of.decided and (isOver or of.wanted.closes or of.wanted.opens) then
        change(of)
    end
    if of.changed and of.sequence and isOver and not of.decided and not of.before then
        replace(of, nil)
    end
    if not of.sequence then
        return
    end
    if not of.options.passive then
        of.page.view.inputRoot.disabled = top() ~= of or of.waits == true
    end
    if not of.isReady and of.sequence:state() == "play" then
        becomeReady(of)
    end
    if of.appearing then
        of.appearing = animate(of, FROM_PHONE, FROM_PHONE_FRAMES, of.appearing, passed)
    end
    local wanted = of.focusWanted
    if wanted and of.sequence:state() == "play" and top() == of and not of.waits and not of.appearing then
        of.focusWanted = nil
        local node = if type(wanted) == "number" then of.buttons[math.min(wanted, #of.buttons)] else wanted
        if node then
            cursorTo(of, node)
        else
            hideCursor()
        end
    end
    local decided = of.decided -- stays so, and can be no more, until the page says otherwise
    if decided and decided.control:isEndDecide(0) then
        of.decided = nil
        decided.control:cancelDecide()
        if of.focused == decided and top() == of and not of.waits then
            cursorTo(of, decided) -- where the cursor is seen again
        end
    end
    if of.options.onUpdate then
        run(of.options.onUpdate, passed)
    end
    if top() == of and of.isReady and not of.decided and not of.waits then
        press(of)
    end
    for _, node in of.nodes do
        if node.isRemoved then
            continue
        end
        ask(node)
        local tick = node.props.onFrame
        if tick and node.control and not (node.cell and node.cell.isEmpty) then
            run(tick, node.control, node)
        end
        if next(node.tweens) then
            advance(node, passed)
        end
        if node.kind == "scroll" then
            scroll(node, passed)
            if node.ring then
                updateList(node)
            end
        end
    end
    if of.relinks then
        of.relinks = false
        link(of)
    end
end

-- What the game does not have any more: it destroyed what was in it
local function forget(sequences)
    local function isThere(page)
        return not page.sequence or sequences and sequences == page.sequences and isListed(sequences, page.sequence)
    end
    for i = #open, 1, -1 do
        if not isThere(open[i]) then
            local of = open[i]
            discard(of.root)
            of.sequence, of.page, of.nodes, of.before, of.waits = nil, nil, {}, nil, nil
            if of.options.passive then
                of.build, of.wanted = nil, { opens = true } -- again, when there is room
            else
                of.isOpen = false
                table.remove(open, i)
                if of.options.onClose then
                    run(of.options.onClose)
                end
            end
        end
    end
    for i = #closed, 1, -1 do
        if closed[i].frames < GONE * 2 and not isThere(closed[i]) then
            local page = table.remove(closed, i)
            if page.root then
                discard(page.root)
            end
        end
    end
end

-- Its page goes as the game's do: not active, finished, deleted; then what it was in
local function destroy(page)
    page.frames += 1
    local sequence = page.sequence
    if page.frames == GONE then
        sequence:finish()
    elseif page.frames == GONE * 2 then
        delist(page.sequences, sequence)
        sequence:delete()
    elseif page.frames == GONE * 3 then
        page.heap:destroy()
        if page.root then
            discard(page.root)
        end
    end
    return page.frames >= GONE * 3
end

local last

game.onFrame(function()
    local now = os.clock()
    local passed = math.min(now - (last or now), 0.1)
    last = now
    if #open == 0 and #closed == 0 then
        return
    end
    forget(manager())
    for _, of in table.clone(open) do
        run(update, of, passed)
    end
    for i = #closed, 1, -1 do
        if destroy(closed[i]) then
            table.remove(closed, i)
        end
    end
end)

ui.pages.AmiiboStationBGPage.onBuilt(function(page)
    local of = makings:get()
    if not of then
        return
    end
    of.page = page
    if of.options.passive then
        return
    end
    page:onFocus(function(control)
        for _, node in of.buttons do
            if node.control == control and of.focused ~= node and not node.isRemoved then
                local before = of.focused
                of.focused = node
                if before and before.props.onBlur and not before.isRemoved then
                    run(before.props.onBlur)
                end
                if node.props.onFocus then
                    run(node.props.onFocus)
                end
            end
        end
    end)
    page:onDecide(function(control)
        for _, node in of.buttons do
            if node.control == control and not node.isRemoved then
                of.decided = node
                if node.isEnabled and node.props.onPress then
                    run(node.props.onPress)
                end
            end
        end
    end)
    page:key("b", nil, function()
        if not of.decided then
            of:sound(ui.keyEvent("b"))
            of:back()
        end
    end)
    for key, what in of.keys do
        if not what.repeats then
            page:key(key, nil, function()
                of:sound(what.sound)
                run(what[2])
            end)
        end
    end
end)

types.AmiiboStationBGPage.manipulateImpl:before(function(page, frame)
    for _, of in open do
        if frame and of.page and of.page.view == page and of.player < frame.playerCount then
            local input, pad = frame.players[of.player], of.pad
            pad.held = pad.held or {}
            for _, key in KEYS do
                pad.held[key] = input.heldKeys[key]
            end
            for i, name in { "left", "right" } do
                pad[name] = { x = input.sticks[i - 1][0], y = input.sticks[i - 1][1] }
            end
        end
    end
end)

-- ---- screens that are often needed ---------------------------------------------------------------------------------

-- What the number pad types, as the Gyroid's (SwkbdTextAreaHaniwa): its header, and the number in its window with the unit
-- under it, over the pad. Our base is as screen.choose's
local NUMBER_BASE, NUMBER_TITLE, NUMBER_INK, NUMBER_PAPER = { 227, 225, 168 }, { 65, 50, 34 }, { 130, 97, 16 }, { 252, 255, 225 }
local function numberField(options)
    local made = screen.new({
        passive = true,
        build = function(root)
            root:panel({ y = 252, width = 1700, height = 580, radius = 56, color = NUMBER_BASE }) -- N_Dialog_00
            if options.title then
                root:text(options.title, { y = 383, width = 1200, size = 0.95 / FONT, color = NUMBER_TITLE })
            end
            root:panel({ y = 147, width = 580, height = 180, radius = 90, color = NUMBER_INK }) -- W_BaseStripe_01: corners as high
            root:text(function()
                local typed = keyboard.typed()
                return if typed then grouped(typed) else ""
            end, { x = 33, y = 149, width = 340, size = 1.3 / FONT, align = "right", color = NUMBER_PAPER, room = 11 })
            if options.unit then
                root:panel({ x = 267, y = 91, width = 164, height = 64, radius = 32, color = NUMBER_PAPER }) -- W_BellBase_01
                root:text(options.unit, { x = 267, y = 93, size = 0.75 / FONT, color = NUMBER_INK })
            end
        end,
    })
    made:open()
    return made
end

-- The game's keyboard, over the screen that is or the game: `text`, what it has at first, `letters`, how many at most (32).
-- done(text), or done(nil) when the player does not say one. With `max`, a number on the number pad instead, up to it
-- (999,999,999), with a `title` and a `unit` over the pad: done(number)
function screen.prompt(options, done)
    local of = top()
    if not of then
        local blank
        blank = screen.new({
            build = function() end,
            guides = false,
            onOpen = function()
                screen.prompt(options, function(text)
                    local f = done
                    done = nil
                    blank:close()
                    run(f, text)
                end)
            end,
            onClose = function()
                if done then
                    run(done, nil)
                end
            end,
        })
        return blank:open()
    end
    local field = options.max and numberField(options)
    local function finish(text)
        if field then
            field:close()
        end
        of.waits = nil
        if of.page then
            of.focusWanted = of.focused
            of.root:tween({ alpha = 1 }, 0.15)
            fillBar(of)
        end
        run(done, text)
    end
    if not keyboard.ask(options, of.player, finish) then
        if field then
            field:close()
        end
        return run(done, nil)
    end
    of.waits = true
    if of.page then
        of.root:tween({ alpha = 0.35 }, 0.15)
    end
    types.MenuSequences.instance().keyGuide.hides = true
    hideCursor()
end

local DIALOG, DIALOG_SIZE, DIALOG_GAP, DIALOG_BUTTON = 860, 40, 48, 88

-- A question, over the screen that is or the game: `text`, `choices`, what its buttons say, `color`, of them. done(index), or
-- done(nil) for B
function screen.choose(options, done)
    local choices, answer, made = options.choices, nil, nil
    local text = wrap(options.text, DIALOG // (DIALOG_SIZE * LETTER))
    local _, breaks = string.gsub(text, "\n", "")
    local isRow = #choices <= 2
    local buttons = if isRow then DIALOG_BUTTON else #choices * (DIALOG_BUTTON + 16) - 16
    made = screen.new({
        color = options.color, fade = 0.12,
        build = function(root)
            root:rect({ width = 1920, height = 1080, color = BLACK, alpha = 0.45 })
            local panel = root:panel({
                width = DIALOG + 140, height = (breaks + 1) * DIALOG_SIZE * LINE + buttons + DIALOG_GAP + 120, radius = 56,
                color = PAPER, scale = 0.9,
            })
            panel:tween({ scale = 1 }, 0.2, "back")
            local column = panel:column({ width = DIALOG, gap = DIALOG_GAP })
            column:text(text, { size = DIALOG_SIZE })
            local all = if isRow then column:row({ gap = 32 }) else column:column()
            for i, choice in choices do
                all:button({
                    text = choice, height = DIALOG_BUTTON,
                    onPress = function()
                        answer = i
                        made:close()
                    end,
                })
            end
        end,
        onClose = function()
            run(done, answer)
        end,
    })
    made:open()
end

-- A question of `text`: done(true) for "Yes", or what `yes` says; `no` and `color` as screen.choose's
function screen.confirm(options, done)
    local choices = { options.yes or "Yes", options.no or "No" }
    screen.choose({ text = options.text, choices = choices, color = options.color }, function(index)
        run(done, index == 1)
    end)
end

local toast

-- Says something for a while (3 seconds) at the top, whatever the player does
function screen.toast(text, seconds)
    if toast then
        toast:close()
    end
    local made, time = nil, 0
    local width = math.clamp((utf8.len(text) or #text) * 36 * LETTER + 120, 320, 1600)
    made = screen.new({
        passive = true,
        build = function(root)
            local panel = root:panel({ y = 620, width = width, height = 88, radius = 44, color = INK })
            panel:text(text, { size = 36, width = width - 80, color = WHITE })
            panel:tween({ y = 440 }, 0.3, "out")
        end,
        onUpdate = function(passed)
            time += passed
            if time > (seconds or 3) then
                made:close()
            end
        end,
        onClose = function()
            toast = if toast == made then nil else toast
        end,
    })
    toast = made
    made:open()
end

return screen
