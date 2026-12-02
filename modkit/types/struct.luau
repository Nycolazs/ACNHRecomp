-- lib/struct.luau, for editors
export type Address = { _address: number }
export type Pointer = Address | number | string | nil

type Def = {
    base: string?,
    size: number?,
    fields: { [string]: string }?,
    methods: { [string]: string }?,
    functions: { [string]: string }?,
    own: { [string]: string }?,
    virtuals: { [string]: string }?,
    vtable: number?,
    lua: { [string]: (...any) -> ...any }?,
    enum: string?,
    values: { [string]: number }?,
}
export type Defs = { [string]: Def }

return (nil :: any) :: (classes: Defs, parent: any?) -> any
