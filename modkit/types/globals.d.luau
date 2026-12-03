-- The globals a mod has, for editors (luau-lsp: types.definitionFiles)
type Pointer = any -- a number, "0x..." past 2^53 or a view
type Kind = "u8" | "s8" | "u16" | "s16" | "u32" | "s32" | "u64" | "s64" | "f32" | "f64" | "bool"

-- A heading, or { id, value, name=, info=, min=, max=, step=, options= }
type Setting = string | { [any]: any }

type Scope = { get: (self: any) -> any, with: (self: any, value: any, f: (...any) -> ...any, ...any) -> ...any }

declare game: {
    base: number,
    version: string,
    api: number,
    onFrame: (f: () -> ()) -> (),
    onUnload: (f: () -> ()) -> (),
    keep: <T>(name: string, value: T) -> T,
    isLoaded: (f: (...any) -> ...any) -> boolean,
    run: (f: (...any) -> ...any, ...any) -> ...any,
    scope: () -> Scope,
    settings: (list: { Setting }) -> { [string]: any },
    data: { [any]: any },
    call: (address: Pointer, signature: string, ...any) -> any,
    hook: (address: Pointer, signature: string, f: (original: (...any) -> any, ...any) -> any) -> (),
    callback: (signature: string, f: (...any) -> any) -> number,
}

declare mem: {
    read: (kind: Kind, address: Pointer) -> any,
    write: (kind: Kind, address: Pointer, value: any) -> (),
    copy: (to: Pointer, from: Pointer, size: number) -> (),
    string: (address: Pointer, max: number?) -> string,
    utf16: (address: Pointer, units: number) -> string,
    setutf16: (address: Pointer, units: number, text: string) -> (),
    alloc: (size: number) -> number,
    temp: (size: number) -> number,
}

declare overlay: {
    window: (title: string, f: () -> ()) -> (),
    text: (text: string) -> (),
    button: (label: string) -> boolean,
    checkbox: (label: string, on: boolean) -> boolean,
    section: (label: string, f: () -> ()) -> (),
    number: (label: string, value: number, step: number?) -> number,
    integer: (label: string, value: number) -> number,
    input: (label: string, text: string) -> string,
    color: (label: string, red: number, green: number, blue: number, alpha: number) -> (number, number, number, number),
}
