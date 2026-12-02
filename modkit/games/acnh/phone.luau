-- The NookPhone's own apps (3.0.3): an icon in its grid, and what they open: a page in its screen, or any of a mod's own.
--
-- The grid (MenuDeviceSeq) has a list of its apps, of ids up to 17: ours follow them. When one is chosen the phone stays,
-- and waits for the screens (screen.luau) that are over it.
local acnh = require("@acnh")
local screen = require("@acnh/screen")
local ui = require("@acnh/ui")

local phone = {}

local FIRST_ID, PER_PAGE = 100, 9
local LAST_ID = 17 -- of the game's
local ICON, ICON_SIZE, ICON_FOCUSED = "P_ModIcon_00", 135, 1.15

local SCREEN, SCREEN_Y, SCREEN_HEIGHT = "N_Scissor_00", -54, 520 -- what is drawn of a page: from under the title
local WIDTH, PADDING, GAP = 480, 14, 12
local TITLE_UNITS = 128

local EVENT_NONE, EVENT_BACK, EVENT_DECIDE = -1, 0, 1 -- MenuDeviceSeq.event

-- What covers the screen as an app of the game's opens (WipeDevice, of DeviceContentBootWipeSeq, ready while the phone is):
-- its In, then the app's screen opens, and its Out as that shows (State_7102DFE844's cExecDevice and cExecContent). Its
-- Type animation's frame is the base's color and the icon's, by the app (0x40812a0): 4 is none of the phone's
local WIPE_FRAME, WIPE_PHONE = 4, 1 -- WIPE_PHONE: the wipe's 0x240 while the phone has it

local types = acnh.define({
    MenuSequences = { fields = { wipe = "0x98 BootWipeSeq*" } },
    BootWipeSeq = {
        fields = { page = "0x210 BootWipePage*", shows = "0x240 s32" },
        methods = { playIn = "0x2cb58f0 void()", playOut = "0x2cb59d8 void()", isPlaying = "0x2cb5ff0 bool()" },
    },
    BootWipePage = { fields = { roots = "0x3f8 BootWipeRoot**" } }, -- ViewPage's rootControls
    BootWipeRoot = { fields = { animations = "0x228 LayoutAnimation**" } },
    LayoutAnimation = { fields = { transform = "0x8 AnimTransform*" } },
    AnimTransform = { methods = { setFrame = "0x3ba7074 void(f32 frame)" } }, -- clamped to its frames
})

local run = game.run

local apps = {} -- in the order of the grid; their ids from FIRST_ID
local current -- what is open: { app, button (the grid's), screen (when it is a page in the phone), title }

local function appOf(id)
    return apps[id - FIRST_ID + 1]
end

local titleAt = mem.alloc(TITLE_UNITS * 2)

local function setTitle(page, text)
    local parts = page:root().parts
    for i = 0, parts.textCount - 1 do
        local title = parts.texts[i]
        if title.pane and title.pane.pane.name == "T_Title_00" then
            local target = types.TextTarget.temp()
            target.control = title
            mem.setutf16(titleAt, TITLE_UNITS, text)
            types.TextTarget.set(target, "MenuDevice", `modkit:{titleAt}`)
        end
    end
end

-- ---- the grid ------------------------------------------------------------------------------------------------------

ui.onLayout("LMenuDeviceBtn", function(layout)
    local icon = layout:copy("P_Profile_00", ICON, nil, "N_Unread_00")
    icon.visible, icon.size = false, vector.create(ICON_SIZE, ICON_SIZE)
    icon.translate, icon.scale = vector.zero, vector.one
end)

-- As many entries as the apps need: the game has room for its own
local function makeRoom(sequence)
    local capacity = sequence.capacity
    local needed = LAST_ID + 1 + #apps
    if capacity >= needed then
        return
    end
    local made = mem.alloc(needed * 8)
    mem.copy(made, sequence.entriesAt, sequence.count * 8)
    sequence.entriesAt = made
    sequence.capacity = needed
    for _ = capacity + 1, needed do
        local entry = types.PhoneEntry.new()
        entry.next = sequence.free
        sequence.free = entry
    end
end

local function append(sequence, id)
    local entry = sequence.free
    if entry and sequence.count < sequence.capacity then
        sequence.free = entry.next
        entry.all = 0
        entry.app = id
        sequence.entries[sequence.count] = entry
        sequence.count += 1
    end
end

local appearing

types.MenuDeviceSeq.enterAppear:before(function(sequence)
    if #apps > 0 then
        makeRoom(sequence)
        appearing = sequence
    end
end)

types.MenuDeviceSeq.enterAppear:after(function()
    appearing = nil
end)

-- Between what makes the list and what shows it
types.PhonePager.start:before(function(pager, config)
    local sequence = appearing
    if not sequence or sequence.pager ~= pager then
        return
    end
    for i, app in apps do
        if game.isLoaded(app.page or app.open) then -- of a mod that is not unloaded
            append(sequence, FIRST_ID + i - 1)
        end
    end
    config.pages = math.min((sequence.count - 1) // PER_PAGE + 1, pager.pageCapacity)
end)

local shownButtons = {} -- by the address of those of the grid that are ours now: { button, icon, app, index }

types.MenuDeviceSeq.showPage:after(function(sequence, at)
    local page = at[0]
    for i = 0, page.count - 1 do
        local button = page.buttons[i]
        local index = sequence.pager:indexOf(button)
        local entry = index >= 0 and index < sequence.count and sequence.entries[index]
        local app = entry and appOf(entry.app)
        local icon = button:find(ICON)
        if icon then
            icon.visible = false
            shownButtons[button._address] = if app then { button = button, icon = icon, app = app, index = index } else nil
        end
    end
end)

types.MenuDeviceSeq.showTitle:replace(function(original, sequence, index)
    local app = appOf(sequence.entries[index].app)
    local page = ui.pageOf(sequence)
    if app and page then
        setTitle(page, app.name)
    else
        original(sequence, index)
    end
end)

local function updateIcons(sequence)
    for _, shown in shownButtons do
        local texture = shown.app.icon and ui.texture(shown.app.icon)
        if texture and not shown.shows then
            shown.shows = shown.icon:show(texture)
            shown.icon.visible = true
        end
        local focused = sequence.focused == shown.index
        if shown.focused ~= focused then
            shown.focused = focused
            shown.icon:resize(if focused then ICON_FOCUSED else 1)
        end
    end
end

-- ---- what an app opens ----------------------------------------------------------------------------------------------

local made -- the screen of the pages in the phone

local function focus(page, control)
    local wanted = types.FocusTarget.temp()
    wanted.page, wanted.control, wanted.player = page.view, control, page.sequence.player
    types.FocusTarget.set(wanted)
end

-- Where the phone's screen is now: it moves as the phone does
local function placeOf(page)
    local pane = page:root():find(SCREEN)
    local x, y, scale = 0, 0, 1
    while pane do
        x, y, scale = pane.translate.x + x * pane.scale.x, pane.translate.y + y * pane.scale.y, scale * pane.scale.x
        pane = pane.parent
    end
    return x, y, scale
end

local grid -- { y, height } of the phone's screen, the game's

local function showGrid(page, shown)
    local root = page:root()
    local pane = root:find(SCREEN)
    grid = grid or { y = pane.translate.y, height = pane.size.y }
    pane:moveTo(pane.translate.x, if shown then grid.y else SCREEN_Y)
    pane.size = vector.create(pane.size.x, if shown then grid.height else SCREEN_HEIGHT)
    pane.moved = true
    for _, name in { "N_Page_00", "N_Page_01", "L_Indicator_00" } do
        root:find(name).visible = shown
    end
    local sequence = page.sequence
    sequence:enablePage(shown)
    sequence:enableOtherPage(shown and sequence.pages > 1)
end

local function guides(sequence)
    local found = types.MenuSequences.instance()
    if found then
        found.keyGuide.replaces = true
        sequence:addGuides()
    end
end

-- The grid again
local function leave(page, focuses)
    local app, button, hasPage = current.app, current.button, current.screen ~= nil
    current = nil
    if hasPage then
        showGrid(page, true)
    end
    if button:isDecide() then
        button:cancelDecide()
    end
    if focuses then
        setTitle(page, app.name)
        focus(page, button)
        guides(page.sequence)
    end
end

local wipePage -- the wipe's, ui's

ui.pages.DeviceContentBootWipePage.onBuilt(function(page)
    wipePage = page
end)

local function wipeOf()
    local menus = types.MenuSequences.instance()
    local wipe = menus and menus.wipe
    return if wipe and wipe.shows == WIPE_PHONE then wipe else nil
end

-- Each frame it covers the screen: the app's icon in it, nothing of the phone's over it
local function coverWith(app)
    local texture = app.icon and ui.texture(app.icon)
    if texture and wipePage then
        wipePage:root():find("P_Icon_00"):show(texture)
    end
    local menus = types.MenuSequences.instance()
    menus.cursor.hides, menus.keyGuide.hides = true, true
end

local function open(page, shown)
    local app = shown.app
    current = { app = app, button = shown.button }
    local wipe = app.open and wipeOf()
    if wipe then
        wipe.page.roots[0].animations[0].transform:setFrame(WIPE_FRAME)
        wipe:playIn()
        current.wipe, current.wiping = wipe, "in"
        coverWith(app)
        return
    end
    if app.page then
        showGrid(page, false)
        made = screen.new({
            color = app.color,
            title = app.name,
            build = app.page,
            comesOut = false, -- it is in the phone's screen
            frame = function(root)
                return root:scroll({ width = WIDTH, height = SCREEN_HEIGHT, padding = PADDING, gap = GAP })
            end,
        })
        current.screen = made
        made:open(page)
    else
        run(app.open, page)
    end
end

-- In, the app's screen under it, Out as that shows
local function wipe(page)
    local app, it = current.app, current.wipe
    if current.wiping == "in" then
        coverWith(app)
        if not it:isPlaying() then
            current.wiping = "opening"
            run(app.open, page)
        end
    elseif current.wiping == "opening" then
        coverWith(app)
        if screen.isShownOver(page) or not screen.isOver(page) then -- or it opened none
            current.wiping = "out"
            it:playOut()
        end
    elseif not it:isPlaying() then
        current.wipe, current.wiping = nil, nil
    else
        coverWith(app)
    end
    return current.wiping == "in" -- nothing is over the phone yet
end

local function update(page, sequence)
    if current.wipe and wipe(page) then
        return
    end
    if current.closes then
        leave(page, false)
        screen.closeOver(page)
        sequence.event = EVENT_BACK
    elseif not screen.isOver(page) then
        leave(page, true)
    elseif current.screen then
        local x, y, scale = placeOf(page)
        local root = current.screen.root
        if root and (root.props.x ~= x or root.props.y ~= y or root.props.scale ~= scale) then
            root:set({ x = x, y = y, scale = scale })
        end
        if current.title ~= current.screen.title then
            current.title = current.screen.title
            setTitle(page, current.title)
        end
    end
end

ui.pages.MenuDevicePage.onBuilt(function(page)
    shownButtons, current = {}, nil
    page:onUpdate(function(sequence)
        updateIcons(sequence)
    end)
end)

-- What was pressed is the game's to do, but what is ours
types.MenuDeviceSeq.updatePlay:before(function(sequence)
    local page = ui.pageOf(sequence)
    if not page then
        return
    end
    local event, index = sequence.event, sequence.eventIndex
    if current then
        sequence.event, sequence.eventIndex = EVENT_NONE, EVENT_NONE
        update(page, sequence)
    elseif event == EVENT_DECIDE then
        for _, shown in shownButtons do
            if shown.index == index then
                sequence.event, sequence.eventIndex = EVENT_NONE, EVENT_NONE
                open(page, shown)
                break
            end
        end
    end
end)

-- The game can put the phone away at any time
types.MenuDeviceSeq.exitPlay:before(function(sequence)
    local page = ui.pageOf(sequence)
    if current and page then
        if current.wipe and current.wiping ~= "out" then
            current.wipe:playOut()
        end
        leave(page, false)
        screen.closeOver(page)
    end
end)

types.MenuDeviceSeq.addGuides:replace(function(original, sequence)
    if not current then -- the screen's are there
        original(sequence)
    end
end)

-- ---- the API -------------------------------------------------------------------------------------------------------

-- An app of the phone's: its `name` and its `icon` ("Layout_AppIcon_x", what is in Model/<icon>.Nin_NX_NVN.zs). Then either
-- page(column, made), what it has in the phone's screen: the same nodes and screen as screen.new's, with buttons of its `color`
-- and a title that made:go(build, title) changes; or open(page), which does anything: some_screen:open(page) is over the phone,
-- and B comes back to it, after the game's wipe of its apps with the icon in it. One
-- of the same name takes its place: of a mod loaded again
function phone.app(app)
    if type(app.page) ~= "function" and type(app.open) ~= "function" then
        error("an app has a page or an open function", 2)
    end
    for i, known in apps do
        if known.name == app.name then
            apps[i] = app
            return
        end
    end
    table.insert(apps, app)
end

-- Puts the phone away, from an app
function phone.close()
    if current then
        current.closes = true
    end
end

return phone
