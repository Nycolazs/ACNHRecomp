-- games/acnh/screen.luau, for editors
export type Color = { number }
export type Value<T> = T | () -> T
export type Ease = "linear" | "in" | "out" | "inOut" | "back"

export type Props = {
    x: Value<number>?, y: Value<number>?, width: Value<number>?, height: Value<number>?, scale: Value<number>?,
    rotate: Value<number>?, alpha: Value<number>?, visible: Value<boolean>?, color: Value<Color>?, grow: number?,
}
export type PanelProps = Props & { radius: number? }
export type ImageProps = Props & { texture: Value<string>? }
export type TextProps = Props & { size: number?, align: ("left" | "center" | "right")?, wrap: boolean?, room: number? }
export type ButtonProps = Props & {
    text: Value<string>?, value: Value<string>?, size: number?, enabled: Value<boolean>?,
    onPress: (() -> ())?, onFocus: (() -> ())?, onBlur: (() -> ())?,
    up: (Node | false)?, down: (Node | false)?, left: (Node | false)?, right: (Node | false)?,
    onLeft: (() -> ())?, onRight: (() -> ())?, valueWidth: number?,
}
export type ContainerProps = Props & { gap: number?, padding: number?, align: ("start" | "center" | "end")? }
export type GridProps = ContainerProps & { columns: number? }
export type ChoiceProps<T> = ButtonProps & { name: ((value: T) -> string)? }
export type InputProps = ButtonProps & { letters: number?, max: number?, unit: string? }
export type TabsProps = ButtonProps & { gap: number? }
export type ProgressProps = Props & { back: Color? }
export type ListProps = Props & {
    count: Value<number>, columns: number?, rowHeight: number?, gap: number?, padding: number?, around: number?, size: number?,
    cell: ((cell: Node, index: () -> number) -> ())?, text: ((index: number) -> string)?, value: ((index: number) -> string)?,
    onPress: ((index: number) -> ())?, onFocus: ((index: number) -> ())?,
}
export type NumberProps = ChoiceProps<number> & { min: number?, max: number?, step: number?, gap: number? }

export type Node = {
    owner: Screen, props: { [string]: any }, control: any,
    group: (self: Node, props: Props?) -> Node,
    rect: (self: Node, props: Props?) -> Node,
    panel: (self: Node, props: PanelProps?) -> Node,
    image: (self: Node, props: ImageProps?) -> Node,
    text: (self: Node, text: Value<string>, props: TextProps?) -> Node,
    part: (self: Node, layout: string, props: (Props & { onFrame: ((control: any, node: Node) -> ())? })?) -> Node,
    button: (self: Node, props: ButtonProps?) -> Node,
    toggle: (self: Node, text: Value<string>, get: () -> boolean, set: (on: boolean) -> (), props: ButtonProps?) -> Node,
    choice: <T>(self: Node, text: Value<string>, values: { T }, get: () -> T, set: (value: T) -> (), props: ChoiceProps<T>?) -> Node,
    number: (self: Node, text: Value<string>, get: () -> number, set: (value: number) -> (), props: NumberProps?) -> Node,
    slider: (self: Node, text: Value<string>, get: () -> number, set: (value: number) -> (), props: (NumberProps & { icon: string? })?) -> Node,
    input: (self: Node, text: Value<string>, get: () -> any, set: (value: any) -> (), props: InputProps?) -> Node, -- a number with `max`
    tabs: (self: Node, tabs: { string } | { { name: string, icon: string } }, get: () -> string, set: (name: string) -> (), props: TabsProps?) -> Node,
    progress: (self: Node, get: () -> number, props: ProgressProps?) -> Node,
    list: (self: Node, props: ListProps) -> Node,
    column: (self: Node, props: ContainerProps?) -> Node,
    row: (self: Node, props: ContainerProps?) -> Node,
    grid: (self: Node, props: GridProps?) -> Node,
    scroll: (self: Node, props: ContainerProps?) -> Node,
    space: (self: Node, size: number?) -> Node,
    set: (self: Node, props: { [string]: any }) -> Node,
    remove: (self: Node) -> (),
    clear: (self: Node) -> Node,
    tween: (self: Node, props: { [string]: number | Color }, seconds: number, ease: Ease?, done: (() -> ())?) -> Node,
    [string]: any,
}

export type Screen = {
    isOpen: boolean, title: string?,
    open: (self: Screen, over: any?, player: number?) -> (),
    close: (self: Screen) -> (),
    rebuild: (self: Screen) -> (),
    go: (self: Screen, build: Build, title: string?) -> (),
    back: (self: Screen) -> (),
    focus: (self: Screen, button: Node, index: number?) -> (),
    key: (self: Screen, key: string, text: (string | false)?, f: (() -> ())?, options: { repeats: boolean?, sound: string? }?) -> (),
    sound: (self: Screen, event: string) -> boolean,
    held: (self: Screen, key: string) -> boolean,
    stick: (self: Screen, name: "left" | "right") -> (number, number),
}

export type Build = (root: Node, screen: Screen) -> ()

export type Options = {
    build: Build, frame: ((root: Node) -> Node)?, color: Color?, title: string?,
    onOpen: (() -> ())?, onClose: (() -> ())?, onUpdate: ((seconds: number) -> ())?, onBack: (() -> ())?,
    keys: { [string]: { any } }?, guides: boolean?, hold: boolean?, fade: number?, passive: boolean?, comesOut: boolean?,
    sounds: (string | false)?,
}

return (nil :: any) :: {
    new: (options: Options) -> Screen,
    prompt: (
        options: { text: string?, letters: number?, max: number?, title: string?, unit: string? },
        done: (said: any) -> () -- a text, or a number with `max`; nil when not said
    ) -> (),
    choose: (options: { text: string, choices: { string }, color: Color? }, done: (index: number?) -> ()) -> (),
    confirm: (options: { text: string, yes: string?, no: string?, color: Color? }, done: (yes: boolean) -> ()) -> (),
    toast: (text: string, seconds: number?) -> (),
    isOver: (page: any) -> boolean,
    closeOver: (page: any) -> (),
}
