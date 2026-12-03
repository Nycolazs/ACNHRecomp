# modkit

Luau mods for a running Switch game. `include/modkit.h` is a C interface: the host (this recomp, an emulator) gives
modkit the guest's memory, calls and hooks; modkit runs the mods. What is known about a game is Luau, in `games/`.

A mod is `mods/<name>/main.luau` in the data folder, enabled in `config.ini` (`game.mods = <name>`).
The launcher's Mods window shows the comment `main.luau` starts with and, once the mod has run, its settings.
A `metadata.json` beside it, as Heaven Tool's mod manager writes, gives it a `Name`, `Author`, `Version`, `Category`,
`Subcategory`, `Tags` and `ProfileUrl` there.
In [luau-mods](https://github.com/acnhmodding/luau-mods), `hello` uses the save, sequences and windows, `acnh_mouth`
the game's own pages and lists, `graphics` the game's graphics settings:

| | |
|---|---|
| `game.onFrame(f)` | `f()` once per frame, on the game's main thread. A function that fails is turned off |
| `game.onUnload(f)`, `game.keep(name, value)`, `game.isLoaded(f)` | For when a mod is loaded again, see below |
| `game.call(address, signature, ...)` | Runs a game function |
| `game.hook(address, signature, f)` | `f(original, ...)` instead of a game function, while the mod loads. When it fails the original runs |
| `game.callback(signature, f)` | An address the game can call (a delegate, a vtable entry), while the mod loads |
| `game.base`, `game.version` | Where main is, the game's version |
| `game.api` | The version of what mods can use, this and the game's libraries (1). It goes up when one of them changes in a way a mod could notice |
| `mem.read(type, address)`, `mem.write(type, address, value)` | `u8` `s8` `u16` `s16` `u32` `s32` `u64` `s64` `f32` `f64` `bool` |
| `mem.copy(to, from, size)` | |
| `mem.string(address, max)`, `mem.utf16(address, units)`, `mem.setutf16(address, units, text)` | Text |
| `mem.alloc(size)`, `mem.temp(size)` | Guest memory for arguments passed by pointer, zeroed: for as long as the game runs, or until the hook, callback or `onFrame` function that runs is done |
| `game.run(f, ...)` | Runs a function as the mod's it is of: its errors are logged, its time is that mod's |
| `game.scope()` | What holds while something runs, see below |
| `game.settings(list)` | What the player can change while it plays, see below |
| `game.data` | The mod's own table, kept with the game's save, see below |
| `overlay.window(title, f)`, `overlay.text(s)`, `overlay.button(label)`, `overlay.checkbox(label, on)`, `overlay.number(label, value, step)`, `overlay.integer(label, value)`, `overlay.input(label, text)`, `overlay.color(label, r, g, b, a)`, `overlay.section(label, f)` | A window, shown as long as it is called each frame; those with a value return what the user made it, and `f` runs while its section is open |
| `require("@struct")` | Typed memory and functions, see below. A library with a part of its name that starts with `_` (`@acnh/_keyboard`) is only for the others |
| `require("@acnh")` | `land()`, `players()`, `resident(index)`, `me()` (the save), `villagers()`, `player()`, `actors(class)`, `watch(class, make)`, `stage()` (the world), `types`, `define(classes)`, `is(object, class)`, `cast(object)`, `store(make)`, `item(id, count)`, `message(file, label)` (a text of the game's, in its language), `setTime(time)`, `playSound(name, position)`, `dropItem(item, position)`, `placeFurniture(item, position)`, `itemAt(position)`, `pickupItem(position)`, `removeFurniture(position)`, `hangItem(item, wall, along, row)`, `wallItemAt(wall, along, row)`, `removeWallItem(wall, along, row)` (3.0.3) |
| `acnh.actions.ShopBuyDone`, `acnh.queries.ShopHasBellCount` | What the game's events do and ask, by its names: `run`, `start`, `ask` take hooks, `get(name)` and `set(name, value)` are their parameters |
| `require("@acnh/tables")` | The parameter tables: `tables.ItemParam:find("UniqueID", 123).Price = 1`, `acnh.hash(text)` for `.hshCstringRef` |
| `require("@acnh/ui")` | `pages`, `pageOf(sequence)`, `onSequence(f(sequence, name))`, `onCommands(class, f)`, `useItem(...)`, `bubble(player, text)`, `onMap(f)`, `texture(name)`, see below |
| `require("@acnh/screen")` | `new({ build })`: screens of a mod's own, of any parts; `prompt`, `choose`, `confirm`, `toast`, see below |
| `require("@acnh/phone")` | `app({ name, icon, page or open })`, `close()`: the NookPhone's own apps, see below |
| `require("./file")` | A file of the mod, from the folder of the one that asks (also `../`): what it returns, or `true` |

```lua
local settings = game.settings({
    "Swimming", -- a heading
    { "swim", true, name = "Swim without A", info = "The stick is enough" },
    { "speed", 2, min = 1, max = 5, step = 0.5 },
    { "mode", "calm", options = { "calm", "wild" } },
})
```

`settings.speed` always is what is chosen in the settings screen's Mods page (F1), kept in `config.ini`: read it when it
is needed. A hook stays, so it asks its setting whether to do something.

`game.data` is what a mod keeps of an island: as it was when the game last saved, written again each time the game
saves (and only then, so it never runs ahead of the island). Its values are strings, numbers, booleans and tables of
them, with keys that are strings or 1 to n; one with something else is not saved, and says so. Loaded again, a mod
has the same table. The game saves on its own thread: while a mod's function waits on the game (`game.call`, a hook's
`original`), what it set so far may be what is saved. This recomp keeps it in `user/mod_data/<mod>.json`, beside the island's save.

```lua
game.data.visits = (game.data.visits or 0) + 1
```

A signature is `result(arguments)`, a letter each: `p` address, `l` s64, `i` s32, `u` u32, `b` bool, `f` f32, `d` f64,
`v` nothing, `V` (a result) a vector of three f32. A 64-bit value past 2^53 is a `"0x..."` string.

Errors are in the log (`nx.log`) with where they were, each once. A mod that fails while it loads is off: none of its
hooks and functions run. An item the game does not have is an error.

A mod is not isolated: run only those whose author you trust. The API itself has no files, network or processes, but a mod
can write any of the game's memory and call any of its functions, with any arguments. So it can do what the game can
(saves, files, the internet) and, through the game's own code, reach the memory of the whole program. The launcher
imports mods turned off and asks before one is turned on.

The limits are against mistakes: a run of more than 2 seconds is stopped, and a mod can have 128 MB of Luau's memory,
128 MB of the game's (`mem.alloc`), 1000 hooks and callbacks, and 10000 things in a frame's windows, shared by all mods.

Hooks and callbacks run on the thread that called the function: ACNH builds its pages on loader threads. One thread
runs Luau at a time, and another can come in while a mod is in the game (`game.call`, `original`), so a mod's variables
may have changed after either. What one hook tells another that runs inside it goes in a scope: only that thread sees it,
and it is as before when `f` is done, also after an error.

```lua
local paying = game.scope()

types.ShopBuyTailorSeq.checkOut:during(paying, function(shop)
    return true -- what paying:get() is until checkOut is done; paying:with(value, f, ...) is so for a function
end)
types.Wallet.total:after(function(player, bells)
    return if paying:get() then bells + types.Savings.total(player) else nil
end)
```

`acnh.me()` is who plays here, `acnh.resident(0)` the first player: `give(item, count)` puts items in the pockets,
`store(item, count)` in the home's storage; `addBells(count)`, `addSavings(count)`, `addMiles(count)` and `addTickets(count)`
(the hotel's) add or, when negative, take. Each returns how many it really was, for when there is no room (or no more to
take). `bells()`, `savings()`, `miles()` and `tickets()` are what there is; `acnh.poki()` and `acnh.addPoki(count)` are of
who plays here. An item is its `UniqueID` or `Label` in
`tables.ItemParam`, `acnh.item(id, quantity)`, or `acnh.recipe(id)`, the card of its DIY recipe. Call them from a hook, not while the game starts.

```lua
local me = acnh.me()
me:give("DreamGlold", 30) -- in stacks
me:addBells(-500)
```

`acnh.villagers()` are those who live here: `id` ("cat23"), `name`, `save`, `actor()`, `friendship(player)` and
`addFriendship(player, change)`, as a gift does. What the game remembers are numbers by name, the `Key` of a table:
`me:flag(key)` (`EventFlagsPlayerParam`), `acnh.flag(key)`, the island's (`EventFlagsLandParam`), `villager:flag(key)`
(`EventFlagsNpcSaveParam`) and, of a villager and a player, `villager:memory(player, key)` (`EventFlagsNpcMemoryParam`);
`setFlag` and `setMemory` set them, up to the `MaxValue` there.

```lua
for _, villager in acnh.villagers() do
    if villager:memory(me, "TalkCountToday") == 0 then
        print(`{villager.name} is at {villager:friendship(me)}`)
    end
end
```

`acnh.setTime{ year = 2027, month = 7, day = 20, hour = 9 }` sets the clock: a later day loads the island again, from
5 AM for a new one, and an earlier one keeps the island's day until it loads. A day's work is `types.DayChange.apply`,
as the island loads (it can run more than once then), with `days` since the save's last; a save is
`types.SaveWriter.write`, on the thread that asks for it, with `:before` and `:after` around its files.
`types.Env.instance()` is the island's weather and calendar: `pattern`, `weather()`, `days` (yesterday's, today's
and tomorrow's) and `calendar(month, day, kind)`, the `SeasonCalendar`'s value of the day for the island's hemisphere
(`"snow"` is 1 or 2 from late November in the north). `acnh.playSound(name, position)` plays a sound trigger of the
game's, as its events do, next frame: at `position` (a vector) or everywhere; call it on the main thread (`game.onFrame`, a
hook of the frame's). Where the player is, the island or a room of a house, `acnh.dropItem(item, position)` drops an
item that is not furniture on the ground, as a drop that lands does: on the cells that (p - 2.5) / 5, made even, starts,
where its whole space is free. `acnh.placeFurniture(item, position)` puts furniture (`item:accessor():isFurniture()`)
there the same way, else on top of what is there (a table's, a box's) when it is of those that go on one and fits
there, as the game keeps them. Both show at once; false when it does not fit (in a house, within the room's walls) or
the player is elsewhere, an error for the other kind. A cell is 5 a side: `acnh.itemAt(position)` is what is on the
ground at a position and what is on top of it (nil for none), views of the field's cells. `acnh.pickupItem(position)`
takes what is on the ground there and is not furniture (a drop, but also what grows or is built there), `acnh.removeFurniture(position)` the furniture, what is on top
first, and not one with something on it, as the game's own taking away does; each returns a copy of it, nil for none. `acnh.hangItem(item, wall, along, row)` hangs
one on a wall of the room of a house the player is in: `"back"`, `"left"` or `"right"`, `along` the cell along it (0
to 19, as the room's floor cells: x on the back, z on the right, z from the front on the left) and `row` from the top
(0, 40 high) to the floor (7) where its space starts. It faces the room; false when its space is taken or past the
room's walls. Windows and doorways are
not looked at: a mod keeps clear of them itself. `acnh.wallItemAt(wall, along, row)` is what hangs there (a view of
the field's cell, nil for none) and `acnh.removeWallItem(wall, along, row)` takes it down, as the game's own taking away
does: a copy of it, nil for none.

```lua
types.DayChange.apply:after(function(change)
    if change.days > 0 then
        print(`{change.days} days since the last time`)
    end
end)
types.SaveWriter.write:after(function()
    print("saved")
end)
```

Views are equal (`==`) when they are of the same object, but are not the same key of a table: `acnh.store()` is a table by
the game's objects, `state[player] = {}`. An actor that takes another's place has nothing there. `types.Class.new()` is
kept for as long as the game runs; in a hook, `types.Class.temp()` is gone with it.

## While you write a mod

Turn on "Load mods again when their files change" in the settings screen's Mods page (F1; `mods.reload = 1`). Saving a
`.luau` file of a mod that is on then replaces what it was, in the game as it is, and the screen says so or what is wrong
with it. A file that is not Luau changes nothing: the mod goes on as it was. One that fails as it loads is off until the next.

Nothing is needed for what a mod only asks for: hooks, `onFrame`, windows, settings, `ui.onMap`, `ui.onCommands`,
`ui.onSequence` and `ui.pages`, also of a page that is there, whose `onBuilt` and `onReady` run when it updates next. What it wrote in the game's memory stays, for the mod to put back; and what
it only could get before, it keeps:

```lua
local files = game.keep("files", {}) -- what it was then; the game only loads them once

types.AglList.load:after(function(file)
    table.insert(files, file)
end)

game.onUnload(putBack) -- luau-mods' graphics does both
```

The game has to start again for another `romfs/`, a layout that was made (`ui.onLayout`, the first `ui.onMap` or `phone.app`), a list the
page did not have when it was built, and another mod. `mem.alloc` and `types.Class.new()` are not given back.

## Types

`acnh.types` has the save, the UI's and sead's classes and every page, control, sequence and actor of main (over 1500 classes). A mod adds what
it found, also to one of them:

```lua
local types = require("@acnh").define({
    CharaMakeSeq = { fields = { flags320 = "0x320 u8" } }, -- bit 0 is from MenuSequences' state
})

types.CharaMakeSeq.enterAppear:after(function(seq)
    print(seq.name:text(), seq.player, seq.face.mouth, seq.flags320)
end)
```

A view's fields read and write the game's memory and its functions call the game. While the mod loads,
`types.Class.f:before(f)`, `:after(f)` and `:replace(f(original, ...))` hook a function; a virtual of a class with a known
vtable (every page, control and sequence) only for objects of exactly that class. `lib/struct.luau` starts with the whole grammar.
A field or virtual named by its offset (`ptr10` at 0x10, `flag568`, `vf260Retnull`) is not known yet: it may be renamed, or
its type changed, once it is.
Arrays of the game count from 0, Luau tables from 1. A type is also for a single bit (`locked = "0x200 bit9"`), many (`had = "0x0 bit[15008]"`) and an
enum (`{ enum = "u32", values = { up = 0, down = 1 } }`, read and written as `"up"`): offsets, masks and addresses are
only in definitions.

What has a state machine, sequences, lists and players among them, has `seq:state()` (`"play"`), `seq:changeState("idle")` and
the functions of each state: `types.PocketMenuSeq.enterPlay`, `updatePlay` every frame and `exitPlay(seq, next)`. A sequence
is named after its page and has it in `seq.page`.

`acnh.actors("NpcActor")` are the villagers around (`npc.body.position[0]`; `acnh.cast(insect.states):state()`),
`types.PlayerActor` is a player of the world, `types.SaveMgr.instance()` a singleton, `player.other.ItemBaggage:items()` the
pockets, `player.other:hasCataloged(item)` and `:hasLearned(item:recipe())` what the player has had and can make,
`acnh.land().Museum:isDonated(item)`, `item:row().Price` what its row of the tables says, `acnh.cast(object)` a control, page or sequence as its own class.
`popup:commands()` is what a command popup (`CommandSelectSeq`) would show, `command:name()` its label in
the game's `ItemUIContextMenu` (`Wear`, `PutUnitIcon`: drop...),
`item:accessor()` knows how many stack. `list:items()` is a sead list as a Luau table; arrays of numbers have `values()`, `swap(values)` and `restore()`; parameter
tables `rowCount()`. `player:hold(slot, animated?)` takes a tool out of the pockets, `player:hold(nil)` puts it away. A string can be passed for a `SafeString*`, a player's number for a `PlayerIndex*`.

## Pages

`ui.pages.<Class>.onBuilt(f(page))`, while the mod loads; a class that does not exist is an error:

| | |
|---|---|
| `page.view`, `page.sequence` | Its view, its sequence after `onReady` |
| `page.panes.L_BtnOk_00`, `page:pane("/L_A/L_B")` | A control, as its own class |
| `page:onReady(f(sequence))`, `page:onUpdate(f(sequence))` | Its sequence is made; updates |
| `page:onFocus(f(control))`, `page:onDecide(f(control))` | Its buttons |
| `button:link(direction, target, line, last)` | A move from it focuses a button, or a line of a list |
| `page:key(button, hint, f(sequence, player))` | A button the page does not use (`"zr"`); `hint` is for the bar at the bottom, a text or a function of the sequence for it |
| `page:takeKey(button, hint, f)` | In place of what the page does with it, when it opens and there is a hint |
| `page:sound(event)`, `ui.keyEvent("b")` | Plays what the page's sounds have for one of its events (`"KEY_B"`, `"UB_Decide"`), as a control of the game's does; false when it has no such event |
| `page:list(path)` | A scroll list the layout has and the game does not use |
| `list:setItems(count, selected)`, `list:setEnabled(on, mode)`, `list:relink()` | After `onReady`. `mode`: the list's `pauseButtonMode`, as the game's own call gives it |
| `list:slots()`, `list:button(slot)` | Its buttons |
| `list:onItem(f(op, slot, item, from))` | `op` is `render`, `move` or `clear` |
| `list:onFocus(f(item))`, `list:onDecide(f(item))`, `list:onLeave(f(direction, line))` | `onLeave` returns a control |

`ui.onCommands(f(menu, commands))` is asked before a menu shows its commands for an item: it returns the one to do at once,
`false` for none or `nil` to show them, and what it leaves in `commands`, in that order, is what shows.
`ui.command(like, text)` is another that does what `like` does, `ui.chosenCommand(popup)` tells them apart. `ui.useItem(pocket, slot, choose(commands))` does one of those of an item in the
pockets, when it can be done now. `ui.openPockets(page, f(sequence))` opens the pockets over a page, `f` once they close. `sequence:requestState(name)` goes to a state as the game's do.

`ui.onLayout("LMapMini", f(layout))` edits a layout of the game as it is made: `layout:copy(name, newName, part?, before?)` is another
pane like one there, drawn just before it or the pane `before`, as another part's if given (`LMapIconPlayerS`);
`layout:pane(name)` is one there, `layout:material(name)` a material, and `layout:plain(name)` takes a pane's user data away
(what fits it to its text). With another layout's name after `f`, only those that are its parts change. What they return can be changed
(`visible`, `size`, `scale`, `translate`...). The pages that have it get a pane of that name.
`control:find(name)` is what is drawn in a control (a `PartsCtrl`), at any depth: a `Pane` with `visible`, `alpha`,
`translate`, `size`, `moveTo(x, y)`, `resize(scale)` and `tint(red, green, blue)`.

```lua
ui.onLayout("LMapMini", function(layout)
    local pin = layout:copy("L_MapIconPlayer_00", "L_MyPin_00")
    pin.visible = false
end)
```

A part that fades in (its `N_InOut_00` starts at alpha 0) is not seen until its control is in:
`page:pane("/L_MapMini_00/L_MyPin_00").inOutState:setIn(true)`.

`ui.texture("Layout_NpcIcon_cat23")` is the texture in that `Model/<name>.Nin_NX_NVN.zs` (the game's or a mod's), for
`pane:show(texture)`: nil while it loads, so ask again, or when there is none. It stays loaded. `ui.borrow(name)` is the
same until `:drop()`: `:info()` is the texture, and some time after no pane shows it, it is unloaded. Screens' images
borrow theirs.

`ui.onMap(f(corner))`: the marks to have on the island's map, the phone's or the one in the corner, while it shows.

```lua
local npcs = acnh.watch("NpcActor") -- acnh.actors looks at each actor there is: not for every frame

ui.onMap(function(corner)
    local marks = {}
    for _, npc in npcs() do
        table.insert(marks, { position = npc.body.position, color = { 58, 123, 213 } }) -- or texture = ui.texture(...), size = 44
    end
    return marks
end)
```

### Screens

`require("@acnh/screen")` makes a screen of nothing but what a mod puts in it, when it opens: over the game, over one of its
pages or over another screen.

```lua
local screen = require("@acnh/screen")

local count = 0

-- A component is a function that adds to a node
local function bar(parent, width, get)
    local back = parent:panel({ width = width, height = 30, radius = 15, color = { 220, 210, 190 } })
    back:panel({
        height = 30, radius = 15, color = { 120, 190, 90 },
        width = function() return 30 + (width - 30) * get() end, -- asked each frame
        x = function() return (30 - width) / 2 * (1 - get()) end,
    })
end

local mine
mine = screen.new({
    keys = { x = { "Reset", function() count = 0 end } }, -- in the bar at the bottom
    build = function(root) -- each time it opens: root is the 1920 by 1080, of 0, 0 in its middle
        root:rect({ width = 1920, height = 1080, color = { 0, 0, 0 }, alpha = 0.5 })
        local panel = root:panel({ width = 900, height = 600, radius = 48, color = { 255, 250, 230 } })
        local column = panel:column({ width = 800 })
        column:text(function() return `{count} of 10` end, { size = 64 })
        bar(column, 800, function() return count / 10 end)
        column:button({ text = "More", onPress = function() count = math.min(count + 1, 10) end })

        local card -- a button that is only what is put in it
        card = column:button({
            width = 160, height = 160,
            onFocus = function() card.face:tween({ scale = 1.1 }, 0.2, "back") end,
            onBlur = function() card.face:tween({ scale = 1 }, 0.2) end,
            onPress = function()
                mine:go(function(other) other:text("B comes back", { size = 64 }) end)
            end,
        })
        card.face = card:panel({ width = 160, height = 160, radius = 28 })
        card.face:image({ texture = "Layout_NpcIcon_cat23", width = 120 })
    end,
})
mine:open()
```

| A node has | |
| --- | --- |
| `group`, `rect`, `panel({ radius })` | nothing, a rectangle and one with round corners |
| `image({ texture })` | `ui.texture`'s name |
| `text(text, { size, align, wrap, room })` | a text, or a function for it. `room`: how many letters it can have (96 for one that changes) |
| `button({ text, value, onPress, onFocus, onBlur, enabled })` | with `text` as the game's; without, what is put in it. `up`, `down`, `left`, `right`: the button the D-pad goes to, or false, instead of the nearest |
| | `onLeft`, `onRight`: what the D-pad and the stick do there instead, again while held |
| `toggle(text, get, set)`, `choice(text, values, get, set, { name })`, `number(text, get, set, { min, max, step, name })` | buttons for a value: as the bank app's, the name at the left and a button at the right, each half the row (or the button `valueWidth` wide) |
| `slider(text, get, set, { min, max, step, name, icon })` | a number left and right change, as the music player's volume; `icon`: a texture before the name |
| `input(text, get, set, { letters })` | a text, typed on the game's keyboard, as `toggle`. With `{ max, unit }`, a number typed on its number pad (as the bank app's), up to `max`: `get()` and `set(number)` |
| `tabs(names, get, set)` | which page shows, that L and R change too: what `set` changes in the screen shows, otherwise it is built again. With `{ name, icon }` (`ui.texture`'s, at most 9), as the DIY app's |
| `progress(get, { width, height, color, back })` | a bar, of 0 to 1 |
| `list({ count, columns, rowHeight, gap, around, cell, text, value, onPress })` | a scroll of as many as it wants: only those that are seen are there (and `around` lines past them, 2), see below |
| `column`, `row`, `grid({ columns })`, `space(size)` | where what is in them is: `gap`, `padding`, `align` (`"start"`, `"center"`, `"end"`, across), `grow` in a row |
| `scroll({ width, height })` | a column that is cut, and moves to what has the cursor and with the right stick |
| `part(layout, { onFrame })` | a layout of the game's that its others have as a part; its `control` is the game's. `onFrame(control, node)`: what the mod changes in its panes (`control:find("P_Icon_00")`), each frame |
| `set(props)`, `tween(props, seconds, ease, done)` | changes it. `ease`: `"linear"`, `"in"`, `"out"`, `"inOut"`, `"back"` |
| `remove()`, `clear()` | not in the screen any more; nothing in it |

All have `x`, `y` (up is more), `width`, `height`, `scale`, `rotate`, `alpha`, `visible` and `color`, which can be functions. What
is drawn first is under the rest. Nodes added or removed while it is open show at once, with the cursor where it was.

| A screen has | |
| --- | --- |
| `open(over, player)`, `close()`, `isOpen` | over a page (of `ui`'s), whose buttons wait; without, the player does, and it does not open while they are busy. Over the phone's apps it opens and closes as the game's apps do there, the Critterpedia's (not with `comesOut = false`) |
| `go(build, title)`, `back()`, `rebuild()`, `focus(button)`, `focus(list, index)` | something else in it, which B comes back from |
| `key("x", text, f, { repeats, sound })` | what a button of the pad does, as `keys`; `text` false: not in the bar; `key("x", nil)`: nothing. It plays the screen's sound for the button (`"KEY_X"`), or for `sound` |
| `sound(event)` | plays what the screen's sounds have for one of its events (`"KEY_X"`, `"TabCtrl_SelectNext"`) |
| `held("zl")`, `stick("left")` | whether a button is held; how far right and up a stick is, -1 to 1 |
| `screen.new({ onOpen, onClose, onUpdate, onBack, frame, color, title, guides, hold, fade })` | `onUpdate(seconds)`; `onBack` in place of closing; `frame(root)`: what is around all it shows, the node `build` gets; `hold = false`: the player can move |
| `screen.new({ sounds = "MenuRecipe" })` | its sounds are those of a layout of the game's, as that layout's page has them: the cursor, A, B, L and R, the other buttons (`"KEY_X"`). The Critterpedia's (`"MenuBook"`) without; `false`: none |
| `screen.new({ passive = true, build })` | only there to see, over all of the game until `close()`, also in other places: it takes no input |

`screen.prompt({ text, letters }, done)` asks for a text (up to 32 letters); `screen.prompt({ max, title, unit }, done)` for a
number, on the number pad, up to `max` (999,999,999), with what is typed over it as the Gyroid's. `screen.confirm({ text, yes, no }, done)` and
`screen.choose({ text, choices }, done)` ask a question, over the screen that is or the game; `done(nil)` (or `false`) when
the player does not answer. `screen.toast(text, seconds)` says something at the top, whatever the player does.

The cells of a `list` are for another item as it moves, so what is in one is functions of `index()`:

```lua
column:list({
    width = 1240, height = 560, columns = 8, rowHeight = 130, count = function() return #found end,
    cell = function(cell, index)
        cell:panel({ width = 130, height = 130, radius = 24 }):image({
            width = 110, texture = function() return found[index()]:icon() end, -- an item's texture, as in the pockets
        })
    end,
    onPress = function(index) print(found[index]:name()) end,
})
```

`item:icon()` is one of some 600 textures, `item:picture()` the item's own, as in catalogs. `ui.texture` keeps all that were
shown: not the second for a list of all items.

`phone.app` adds an app to the NookPhone, after the game's. It opens what it wants, or has a page in the phone's own screen:

```lua
local phone = require("@acnh/phone")

phone.app({
    name = "Counter",
    icon = "Layout_Counter", -- Model/<icon>.Nin_NX_NVN.zs, the game's or the mod's: tools/icon.py makes one of a picture
    open = function(page) mine:open(page) end, -- B comes back to the phone; phone.close() puts it away
})

phone.app({
    name = "Small counter",
    color = { 120, 110, 220 }, -- of its buttons
    page = function(column, made) -- a scroll, as wide as the phone
        column:text(function() return tostring(count) end, { size = 64 })
        local row = column:row({ gap = 12 })
        row:button({ text = "Less", onPress = function() count -= 1 end })
        row:button({ text = "More", onPress = function() count += 1 end })
        column:button({ text = "About", onPress = function()
            made:go(function(other) other:text("Of a mod", { wrap = true }) end, "About")
        end })
    end,
})
```

`MapCtrl` is a map: `map:toMap(npc.body.position)` is where that is on it, for `moveTo`.

The fields a page or sequence has beyond its base class are only known when a mod defines them.

## Editors

[luau-mod-template](https://github.com/acnhmodding/luau-mod-template) is a mod with all of this: VS Code and
[luau-lsp](https://github.com/JohnnyMorganz/luau-lsp) know its pages, panes, fields, calls and hooks; what `define` returns
they do not. For another editor or folder, copy `.luaurc` and `types/` next to your mods, add `types/globals.d.luau` to the
definition files and turn the new type solver on (the old one gives up on `acnh.types`) and strict mode, as it finds most.

A mod can have a `romfs/` next to `main.luau`. Its files need no ResourceSizeTable (one in it is ignored): the
runtime answers for their sizes when the game loads them (`games/acnh/resource_sizes.cpp`). In a version of the game whose
lookup that does not know, the mod's table is used.

## Where the data is from

There is nothing of the game here but names, addresses and layouts. `tools/gen_types.py` makes
`games/acnh/types-3.0.3.luau` and the generated files in `types/acnh` from a player's own game and a clone of
[NookKit](https://github.com/acnhmodding/nookkit), which neither is in this repository.

| What | From |
|---|---|
| The save, the UI's and sead's classes, function addresses (`acnh.luau`), panes of pages | NookKit's `data/save`, `nookkit-types`, `offsets` and `data/layouts`, by crackheadakira and Rafacasari |
| Pages, sequences, lists (`ui.luau`) | Written here, the way NookKit's `pages.rs`, `seqs.rs` and `lists.rs` do them |
| Other classes, actors, states | The game's `main`: `tools/harvest_classes.py`, `tools/harvest_states.py` |
| Classes and functions in `gen_types.py` itself | Read in `main`'s code; the names are ours |
| `tools/events-3.0.3.txt`: the events' names and vtables | The names of functions in a Ghidra database of `main`, and the vtables that hold them |
| `tools/bcsv_names.txt`: the columns of the parameter tables | Names in the same database, only those whose CRC32 is in the game's own Bcsv files |

## Tests

Without a game: `cmake -S modkit -B build -G Ninja && ninja -C build && ctest --test-dir build`, or with the runtime's own
(`NX_TESTS`).
`-DMODKIT_SHARED=ON` makes a library for hosts that are not C++.
