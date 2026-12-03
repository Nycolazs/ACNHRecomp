-- games/acnh/phone.luau, for editors
local screen = require("./screen")

export type App = {
    name: string, icon: string?, color: screen.Color?, page: screen.Build?, open: ((page: any) -> ())?,
}

return (nil :: any) :: {
    app: (app: App) -> (),
    close: () -> (),
}
