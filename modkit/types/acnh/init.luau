-- games/acnh/acnh.luau, for editors
local classes = require("@self/classes")
local events = require("@self/events")
local types = require("@self/types")
local struct = require("@struct")

export type Player = {
    index: number,
    name: string,
    save: types.SavePlayer,
    other: types.SavePlayerOther,
    give: (self: any, item: types.SaveItemName | string | number, count: number?) -> number,
    pockets: (self: any) -> { types.SaveItemName },
    bells: (self: any) -> number,
    addBells: (self: any, count: number) -> number,
    savings: (self: any) -> number,
    addSavings: (self: any, count: number) -> number,
    miles: (self: any) -> number,
    addMiles: (self: any, count: number) -> number,
    tickets: (self: any) -> number,
    addTickets: (self: any, count: number) -> number,
    store: (self: any, item: types.SaveItemName | string | number, count: number?) -> number,
    flag: (self: any, key: string) -> number,
    setFlag: (self: any, key: string, value: number) -> (),
}

type HasIndex = { read index: number }

export type Villager = {
    index: number,
    id: string,
    name: string?,
    save: types.SaveAnimal,
    actor: (self: any) -> types.NpcActor?,
    friendship: (self: any, player: HasIndex) -> number,
    addFriendship: (self: any, player: HasIndex, change: number) -> number,
    flag: (self: any, key: string) -> number,
    setFlag: (self: any, key: string, value: number) -> (),
    memory: (self: any, player: HasIndex, key: string) -> number,
    setMemory: (self: any, player: HasIndex, key: string, value: number) -> (),
}

return (nil :: any) :: {
    types: classes.Types,
    define: (classes: struct.Defs) -> any,
    address: (name: string) -> number,
    hash: (text: string) -> number,
    actions: events.Actions,
    queries: events.Queries,
    stage: () -> string,
    setTime: (time: { year: number, month: number, day: number, hour: number?, minute: number?, second: number? }) -> (),
    playSound: (name: string, position: vector?) -> boolean,
    dropItem: (item: types.SaveItemName | string | number, position: vector) -> boolean,
    placeFurniture: (item: types.SaveItemName | string | number, position: vector) -> boolean,
    itemAt: (position: vector) -> (types.SaveItemName?, types.SaveItemName?),
    pickupItem: (position: vector) -> types.SaveItemName?,
    removeFurniture: (position: vector) -> types.SaveItemName?,
    hangItem: (item: types.SaveItemName | string | number, wall: "back" | "left" | "right", along: number, row: number) -> boolean,
    wallItemAt: (wall: "back" | "left" | "right", along: number, row: number) -> types.SaveItemName?,
    removeWallItem: (wall: "back" | "left" | "right", along: number, row: number) -> types.SaveItemName?,
    utf16: (text: string) -> (number, number),
    is: (object: any, class: string) -> boolean,
    cast: (object: any) -> any,
    land: () -> types.SaveLand?,
    actors: (class: string?) -> { any },
    watch: (class: string?, make: ((actor: any) -> any)?) -> () -> { any },
    player: () -> types.PlayerActor?,
    players: () -> { Player },
    resident: (index: number) -> Player?,
    me: () -> Player?,
    villagers: () -> { Villager },
    poki: () -> number,
    addPoki: (count: number) -> number,
    flag: (key: string) -> number,
    setFlag: (key: string, value: number) -> (),
    item: (id: string | number, quantity: number?) -> types.SaveItemName?,
    recipe: (id: string | number) -> types.SaveItemName?,
    store: (make: ((object: any) -> any)?) -> any,
    message: (file: string, label: string) -> string?,
}
