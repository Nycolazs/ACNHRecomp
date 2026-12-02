-- games/acnh/ui.luau's pages and lists, for editors
local types = require("./types")

type Control = types.Control
type Button = types.AppUniteBtnCtrl

export type List = {
    view: types.ScrollBtnListCtrl,
    slots: (self: List) -> number,
    button: (self: List, slot: number) -> Button?,
    buttons: (self: List) -> { [number]: Button },
    setItems: (self: List, count: number, selected: number) -> (),
    setEnabled: (self: List, on: boolean, mode: number) -> (),
    relink: (self: List) -> (),
    onItem: (self: List, f: (op: "render" | "move" | "clear", slot: number, item: number?, from: number?) -> ()) -> (),
    onFocus: (self: List, f: (item: number) -> ()) -> (),
    onDecide: (self: List, f: (item: number) -> ()) -> (),
    onLeave: (self: List, f: (direction: "up" | "down", line: number?) -> any) -> (),
}

export type Page = {
    class: string,
    sequence: any,
    root: (self: any) -> any,
    pane: (self: any, path: string) -> any,
    list: (self: any, path: string) -> List,
    key: (self: any, button: string, hint: string | ((sequence: any) -> string?), f: (sequence: any, player: number) -> ()) -> (),
    takeKey: (self: any, button: string, hint: string | ((sequence: any) -> string?), f: (sequence: any, player: number) -> ()) -> (),
    sound: (self: any, event: string) -> boolean,
    onFocus: (self: any, f: (control: any) -> ()) -> (),
    onDecide: (self: any, f: (control: any) -> ()) -> (),
    onReady: (self: any, f: (sequence: any) -> ()) -> (),
    onUpdate: (self: any, f: (sequence: any) -> ()) -> (),
}

return nil
