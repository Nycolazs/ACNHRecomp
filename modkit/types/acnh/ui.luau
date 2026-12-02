-- games/acnh/ui.luau, for editors
local pages = require("./pages")
local types = require("./types")

export type Layout = {
    name: string,
    copy: (self: Layout, name: string, newName: string, part: string?, before: string?) -> types.LayoutParts & types.LayoutText,
    pane: (self: Layout, name: string) -> types.LayoutPane & types.LayoutText,
    plain: (self: Layout, name: string) -> (),
    material: (self: Layout, name: string) -> types.LayoutMaterial,
}

export type Mark = { position: vector, texture: types.TextureInfo?, size: number?, color: { number }? }

export type Commands = { types.Command } & {
    find: (self: any, ...string) -> (types.Command?, number?),
    remove: (self: any, ...string) -> (),
}

type OnCommands = (menu: any, commands: Commands) -> types.Command | false | nil

return (nil :: any) :: {
    onMap: (f: (corner: boolean) -> { Mark }) -> (),
    texture: (name: string) -> types.TextureInfo?,
    borrow: (name: string) -> { info: (self: any) -> types.TextureInfo?, drop: (self: any) -> () },
    onLayout: (name: string, f: (layout: Layout) -> (), within: string?) -> (),
    pages: pages.Pages,
    pageOf: (sequence: any) -> any,
    keyEvent: (button: string) -> string,
    onSequence: (f: (sequence: types.SequenceBase, name: string) -> ()) -> (),
    onCommands: (class: string | OnCommands, f: OnCommands?) -> (),
    command: (like: types.Command, text: string) -> types.Command,
    chosenCommand: (popup: types.CommandSelectSeq) -> types.Command?,
    bubble: (player: number, text: string, frames: number?) -> boolean,
    openPockets: (page: any, f: (sequence: any) -> ()) -> boolean,
    useItem: (pocket: types.PocketMenuSeq, slot: number, choose: (commands: Commands) -> types.Command?) -> boolean,
}
