-- A game's types and functions, typed: require("@struct")(classes, parent) gives `types`, types.<Name> a class.
--
--   Name = {
--       base = "Other", size = 0x20,
--       fields = { hp = "0x8 s32", items = "0x10 Item[4]", next = "0x18 Name*" },
--       methods = { heal = "0x1234 bool(s32 amount, Name* from)" }, -- addresses from game.base; `this` is implied
--       functions = { count = "0x5678 u32()" },                    -- without a `this`
--       own = { enter = "0x9abc void()" },                         -- methods, to hook for this class alone
--       virtuals = { update = "0x40 void()" },                     -- offsets in the vtable at 0x0
--       vtable = 0xdef0,                                           -- the class's own: its virtuals can be hooked
--       lua = { isDead = function(self) return self.hp <= 0 end }, -- also __len, __iter, and __item for self[i]
--   }
--   Color = { enum = "u32", values = { red = 0, blue = 1 } },      -- read and written as "red"; unknown values as numbers
--
-- Types read left to right: u8 to s64, f32, f64, bool, char8, char16, ptr (a number), cstr (a char*, read as a string),
-- vec2 and vec3 (f32s, a vector; what takes a pointer to one takes a vector too), void (only its address), bit0, bit1...
-- (a boolean, the bit from there on), bit[n] (n of them), an enum, a class, T[n], T*, and classes with a parameter,
-- "List<T>" used as "List<u32>". `parent`: other `types` the names may be of; a class of the same name as one of its own,
-- without a base, adds to it.
--
-- types.Name(address) is a view: fields read and write the game's memory. A T* is nil or a view of what it points to
-- (an unbounded array when that is not a class), a char8[n] or char16[n] is a string; arrays, also those behind a T*, count from 0;
-- writing a class or array copies it. types.Name.new() is zeroed memory with the class's vtable, kept; .temp() is too, until the
-- hook, callback or onFrame function that runs is done. view._address is the number.
--
-- A function is called (view:heal(1, other)) or hooked while the mod loads: types.Name.heal:before(f), f(self, ...);
-- :after(f), f(self, ..., result), which may return another; :replace(f), f(original, self, ...); :during(scope, f), a
-- game.scope has what f(self, ...) returns while it runs. What returns nothing leaves the result; 0 is a null pointer.
-- The hooks of a virtual or `own` only see objects of exactly its class.
-- types.Name.heal:address() is where it is, but not for virtuals.
local PRIMITIVES = {
    u8 = { 1, "u", 0x100 }, s8 = { 1, "i", 0x100 }, u16 = { 2, "u", 0x10000 }, s16 = { 2, "i", 0x10000 },
    u32 = { 4, "u" }, s32 = { 4, "i" }, u64 = { 8, "p" }, s64 = { 8, "l" }, f32 = { 4, "f" }, f64 = { 8, "d" },
    bool = { 1, "b" }, char8 = { 1, "u", 0x100, "u8" }, char16 = { 2, "u", 0x10000, "u16" }, ptr = { 8, "p", nil, "u64" },
}

local function isView(value)
    return type(value) == "table" and rawget(value, "_address") ~= nil
end

local function trim(text)
    return (string.gsub(text, "^%s*(.-)%s*$", "%1"))
end

-- One function: views of a class and of its base are equal too
local function same(a, b)
    return rawget(a, "_address") == rawget(b, "_address")
end

-- ---- types: { size, get(address), set(address, value), and to be passed: letter, from(raw), to(value) } ------------

local primitives = {}
for name, info in PRIMITIVES do
    local memory, range = info[4] or name, info[3]
    local signed = info[2] == "i"
    primitives[name] = {
        size = info[1],
        letter = info[2],
        get = function(address)
            return mem.read(memory, address)
        end,
        set = function(address, value)
            mem.write(memory, address, value)
        end,
        -- The rest of the register is not part of a small integer
        from = function(raw)
            if range then
                raw %= range
                return if signed and raw >= range / 2 then raw - range else raw
            end
            return raw
        end,
        to = function(value)
            return value
        end,
    }
end
local texts = {}
local function keptText(value)
    if type(value) ~= "string" then
        return value
    end
    if not texts[value] then
        texts[value] = mem.alloc(#value + 1)
        for i = 1, #value do
            mem.write("u8", texts[value] + i - 1, string.byte(value, i))
        end
    end
    return texts[value]
end
primitives.cstr = {
    size = 8,
    letter = "p",
    get = function(address)
        local text = mem.read("u64", address)
        return if text ~= 0 then mem.string(text) else nil
    end,
    set = function(address, value)
        primitives.ptr.set(address, keptText(value))
    end,
    from = function(raw)
        return if raw ~= 0 then mem.string(raw) else nil
    end,
    to = keptText,
}
-- `count` f32, as a vector
local function vectorType(count, letter)
    return {
        size = count * 4,
        letter = letter,
        isVector = true,
        get = function(address)
            local z = if count > 2 then mem.read("f32", address + 8) else 0
            return vector.create(mem.read("f32", address), mem.read("f32", address + 4), z)
        end,
        set = function(address, value)
            mem.write("f32", address, value.x)
            mem.write("f32", address + 4, value.y)
            if count > 2 then
                mem.write("f32", address + 8, value.z)
            end
        end,
        from = function(raw)
            return raw
        end,
        to = function(value)
            return value
        end,
    }
end
primitives.vec2 = vectorType(2)
primitives.vec3 = vectorType(3, "V")
primitives.void = {
    size = 0,
    letter = "v",
    get = function(address)
        return setmetatable({ _address = address }, { __eq = same })
    end,
    set = function()
        error("void has no value", 3)
    end,
    from = function() end,
    to = function(value)
        return value
    end,
}

local function bitType(bit)
    local byte, mask = bit // 8, bit32.lshift(1, bit % 8)
    return {
        size = 1,
        get = function(address)
            return bit32.btest(mem.read("u8", address + byte), mask)
        end,
        set = function(address, value)
            if type(value) ~= "boolean" then
                error("a boolean expected", 3)
            end
            local others = bit32.band(mem.read("u8", address + byte), bit32.bnot(mask))
            mem.write("u8", address + byte, others + if value then mask else 0)
        end,
    }
end

local function enumType(name, base, values)
    local names = {}
    for key, value in values do
        names[value] = key
    end
    local function from(raw)
        raw = base.from(raw)
        return names[raw] or raw
    end
    local function to(value)
        if type(value) == "string" then
            return values[value] or error(`{value} is no {name}`, 3)
        end
        return value
    end
    return {
        size = base.size,
        letter = base.letter,
        from = from,
        to = to,
        get = function(address)
            return from(base.get(address))
        end,
        set = function(address, value)
            base.set(address, to(value))
        end,
    }
end

local bits = {}
for i = 0, 7 do
    bits[i] = bitType(i)
end
primitives.bit = { size = 1 / 8 }

local function arrayType(item, count)
    local meta = {}
    local function at(self, i)
        if type(i) ~= "number" or i % 1 ~= 0 or (self._count and (i < 0 or i >= self._count)) then
            error(`no item {i}`, 3)
        end
        if item == primitives.bit then
            return bits[i % 8], self._address + i // 8
        end
        return item, self._address + i * item.size
    end
    meta.__index = function(self, i)
        local type_, address = at(self, i)
        return type_.get(address)
    end
    meta.__newindex = function(self, i, value)
        local type_, address = at(self, i)
        type_.set(address, value)
    end
    meta.__len = function(self)
        return self._count or error("an unbounded array has no length", 2)
    end
    meta.__iter = function(self)
        return function(_, i)
            if i + 1 < #self then
                return i + 1, self[i + 1]
            end
            return nil
        end, nil, -1
    end
    meta.__eq = same

    local size = count and math.ceil(count * item.size)
    local text = count and item == primitives.char16
    local bytes = count and item == primitives.char8
    return {
        size = size,
        get = function(address)
            if text then
                return mem.utf16(address, count)
            elseif bytes then
                return mem.string(address, count)
            end
            -- _count is there even without a count: nothing else goes to __index by name
            return setmetatable({ _address = address, _count = count or false }, meta)
        end,
        set = function(address, value)
            if text then
                mem.setutf16(address, count, value)
            elseif bytes then
                if #value > count then
                    error(`{count} bytes are too few for {value}`, 3)
                end
                for i = 1, count do
                    mem.write("u8", address + i - 1, string.byte(value, i) or 0)
                end
            elseif isView(value) and rawget(value, "_count") == count then
                mem.copy(address, value, size)
            elseif type(value) == "table" and not isView(value) and #value == count then
                local array = setmetatable({ _address = address, _count = count }, meta)
                for i, v in value do
                    array[i - 1] = v
                end
            else
                error(`{count} items expected`, 3)
            end
        end,
    }
end

local function pointerType(target)
    local pointed = if target.class or target == primitives.void then target else arrayType(target)
    local function from(address)
        return if address ~= 0 then pointed.get(address) else nil
    end
    local function to(value)
        if value == nil then
            return 0
        elseif target.isVector and type(value) == "vector" then
            local at = mem.temp(target.size)
            target.set(at, value)
            return at
        elseif target.class and not isView(value) and target.class.def.coerce then
            return target.class.def.coerce(value)
        end
        return value
    end
    return {
        size = 8,
        letter = "p",
        from = from,
        to = to,
        get = function(address)
            return from(mem.read("u64", address))
        end,
        set = function(address, value)
            mem.write("u64", address, to(value))
        end,
    }
end

-- ---- functions ---------------------------------------------------------------------------------------------------

local Func = {}
Func.__index = Func

local function parseFunc(text, this, resolve)
    local offset, result, args = string.match(text, "^(%S+)%s+(.-)%((.*)%)$")
    if not offset then
        error(`not a function: {text}`, 0)
    end

    local self = { offset = tonumber(offset), isMethod = this ~= nil, result = resolve(trim(result)), args = { this } }
    for _, arg in if trim(args) == "" then {} else string.split(args, ",") do
        -- "Name* from" and "Name*" alike
        arg = string.match(trim(arg), "^(%S+)%s+[%a_][%w_]*$") or trim(arg)
        table.insert(self.args, resolve(arg))
    end
    self.signature = self.result.letter .. "("
    for _, arg in self.args do
        self.signature ..= arg.letter or error(`not passed by value: {text}`, 0)
    end
    self.signature ..= ")"
    return setmetatable(self, Func)
end

local function toRaw(self, ...)
    local raw = { ... }
    for i, arg in self.args do
        raw[i] = arg.to(raw[i])
    end
    return table.unpack(raw, 1, #self.args)
end

local function fromRaw(self, ...)
    local values = { ... }
    for i, arg in self.args do
        values[i] = arg.from(values[i])
    end
    return values
end

function Func.__call(self, ...)
    if self.isMethod and (...) == nil then
        error("called without its object", 2)
    end
    local address
    if self.virtual then
        address = mem.read("u64", mem.read("u64", (...)) + self.offset)
    else
        address = game.base + self.offset
    end
    return self.result.from(game.call(address, self.signature, toRaw(self, ...)))
end

function Func.address(self)
    return if self.virtual then error("a virtual has no address of its own", 2) else game.base + self.offset
end

function Func.replace(self, f)
    local address, vtable = game.base + self.offset, self.vtable and game.base + self.vtable
    if self.virtual then
        address = mem.read("u64", (vtable or error("the class's vtable is not known", 2)) + self.offset)
    end

    game.hook(address, self.signature, function(original, ...)
        if vtable and mem.read("u64", (...)) ~= vtable then
            return original(...)
        end
        local args = fromRaw(self, ...)
        local result = f(function(...)
            return self.result.from(original(toRaw(self, ...)))
        end, table.unpack(args, 1, #self.args))
        return if result == nil then nil else self.result.to(result)
    end)
end

function Func.before(self, f)
    self:replace(function(original, ...)
        f(...)
        return original(...)
    end)
end

function Func.after(self, f)
    local n = #self.args
    self:replace(function(original, ...)
        local args = { ... }
        args[n + 1] = original(...)
        return f(table.unpack(args, 1, n + 1))
    end)
end

function Func.during(self, scope, f)
    self:replace(function(original, ...)
        return scope:with(f(...), original, ...)
    end)
end

-- ---- classes -----------------------------------------------------------------------------------------------------

local Class = {}

local member

local function findMember(class, name)
    local def = class.def
    local found
    local function text(kind)
        return def[kind] and def[kind][name]
    end
    if text("lua") then
        found = def.lua[name]
    elseif text("fields") then
        local offset, type_ = string.match(def.fields[name], "^(%S+)%s+(.+)$")
        offset = tonumber(offset) or error(`not a field: {def.fields[name]}`, 0)
        found = { offset = offset, type = class.resolve(type_) }
    elseif text("methods") then
        found = parseFunc(def.methods[name], class.pointer, class.resolve)
    elseif text("functions") then
        found = parseFunc(def.functions[name], nil, class.resolve)
    elseif text("own") then
        found = parseFunc(def.own[name], class.pointer, class.resolve)
        found.vtable = def.vtable
    elseif text("virtuals") then
        found = parseFunc(def.virtuals[name], class.pointer, class.resolve)
        found.virtual, found.vtable = true, def.vtable
    elseif class.base then
        found = member(class.base, name)
        if type(found) == "table" and (found.virtual or found.vtable) then
            found = table.clone(found)
            found.vtable, found.args = def.vtable, table.clone(found.args)
            found.args[1] = class.pointer
        end
    end
    return found or false
end

-- What `name` is in the class or the ones it derives from: { offset, type }, a Func or a Luau function
function member(class, name)
    local found = class.members[name]
    if found == nil then
        local good
        good, found = pcall(findMember, class, name)
        if not good then
            error(`{class.name}.{name}: {found}`, 0)
        end
        class.members[name] = found
    end
    return found
end

Class.__index = function(class, name)
    local found = member(class, name)
    if not found or (type(found) == "table" and found.type) then
        error(`{class.name} has no function {name}`, 2)
    end
    return found
end

Class.__call = function(class, address)
    if isView(address) then
        address = address._address
    elseif not address or address == 0 then
        error(`no {class.name} at {address}`, 2)
    end
    return setmetatable({ _address = address }, class.meta)
end

Class.__tostring = function(class)
    return class.name
end

-- `item`: what T is, a type; `added`: the one this adds to
local function makeClass(name, def, resolve, item, added)
    if added then
        def = table.clone(def)
        def.vtable = def.vtable or added.class.def.vtable
    end
    local class = { name = name, def = def, resolve = resolve, members = {}, meta = {} }
    local base = added or (def.base and resolve(def.base))
    class.base = if base then base.class else false
    class.size = def.size or (base and base.size) or false

    local type_ = { class = setmetatable(class, Class), size = class.size }
    type_.get = class
    type_.set = function(address, value)
        local from = if def.coerce and not isView(value) then def.coerce(value) else value
        if from == value and not isView(value) or not class.size then
            error(`a {name} expected`, 3)
        end
        mem.copy(address, from, class.size)
    end
    class.pointer = pointerType(type_)
    local function make(alloc, count)
        local size = class.size or error(`{name}'s size is not known`, 3)
        local address = alloc(size * (count or 1))
        for i = 0, if def.vtable then (count or 1) - 1 else -1 do
            mem.write("u64", address + i * size, game.base + def.vtable)
        end
        return class(address)
    end
    class.new = function(count)
        return make(mem.alloc, count)
    end
    class.temp = function(count)
        return make(mem.temp, count)
    end

    local function special(key)
        local found = member(class, key)
        return found or nil
    end
    local at = special("__item")
    local meta = class.meta
    meta.class, meta.item = class, item
    meta.__len, meta.__iter = special("__len"), special("__iter")
    meta.__index = function(self, key)
        if type(key) == "number" then
            return if at then at(self, key) else class(self._address + key * class.size)
        end
        local found = member(class, key)
        if not found then
            error(`{name} has no {key}`, 2)
        elseif type(found) == "table" and found.type then
            return found.type.get(self._address + found.offset)
        end
        return found
    end
    meta.__newindex = function(self, key, value)
        if type(key) == "number" then
            type_.set(self._address + key * class.size, value)
            return
        end
        local found = member(class, key)
        if type(found) ~= "table" or not found.type then
            error(`{name} has no field {key}`, 2)
        end
        found.type.set(self._address + found.offset, value)
    end
    meta.__eq = same
    meta.__tostring = function(self)
        return if type(self._address) == "number" then string.format("%s 0x%x", name, self._address) else name
    end
    return type_
end

return function(defs, parent)
    local cache = {}
    local resolve

    local function find(name)
        return defs[name] or (parent and getmetatable(parent).find(name))
    end

    local function build(text)
        local item, count = string.match(text, "^(.*)%[(%w+)%]$")
        if item then
            return arrayType(resolve(item), tonumber(count))
        end
        item = string.match(text, "^(.*)%*$")
        if item then
            return pointerType(resolve(item))
        end
        if primitives[text] then
            return primitives[text]
        end
        local bit = string.match(text, "^bit(%d+)$")
        if bit then
            return bitType(tonumber(bit))
        end
        if defs[text] and defs[text].enum then
            return enumType(text, resolve(defs[text].enum), defs[text].values)
        end
        if defs[text] then
            local added = parent and not defs[text].base and getmetatable(parent).find(text)
            return makeClass(text, defs[text], resolve, nil, added and getmetatable(parent).resolve(text))
        end

        local generic, argument = string.match(text, "^([%w_]+)<(.*)>$")
        local template = generic and find(generic .. "<T>")
        if template then
            local def = table.clone(template)
            local function fill(part)
                return (string.gsub(part, "%f[%w_]T%f[^%w_]", (string.gsub(argument, "%%", "%%%%"))))
            end
            def.base = def.base and fill(def.base)
            def.fields = {}
            for name, field in template.fields or {} do
                def.fields[name] = fill(field)
            end
            return makeClass(text, def, resolve, resolve(argument))
        end
        if parent then
            return getmetatable(parent).resolve(text)
        end
        return error(`no type {text}`, 0)
    end

    function resolve(text)
        local found = cache[text]
        if not found then
            -- A class may point to itself: its members are only looked up later
            found = build(text)
            cache[text] = found
        end
        return found
    end

    return setmetatable({}, {
        resolve = resolve,
        find = find,
        __index = function(_, name)
            local good, found = pcall(resolve, name)
            return if good and found.class then found.class else error(if good then `{name} is no class` else found, 2)
        end,
    })
end
