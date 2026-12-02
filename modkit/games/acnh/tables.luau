-- The game's parameter tables, romfs' Bcsv: require("@acnh/tables").ItemParam, nil while the game has not loaded it.
--
-- Its rows count from 0: #tables.ItemParam, tables.ItemParam[0], a for loop, and :find("UniqueID", 123), the first with
-- that. A row has its columns by name, row.Price, and writes them for everything that reads the table after. A column of
-- the hash of a text (.hshCstringRef) is a number: acnh.hash("text").
local acnh = require("@acnh")
local types = acnh.types

-- In the file a column's name is the hash of "<name> <kind>"
local KINDS = { u8 = 1, u16 = 2, u32 = 4, s8 = 1, s16 = 2, s32 = 4, f32 = 4 }
local HEADER, EXTENDED_HEADER, COLUMN = 12, 28, 8

local function readColumns(header)
    local file = types.FileHeader(header)
    local at = file._address + if file.hasExtHeader then EXTENDED_HEADER else HEADER
    local columns, after = {}, file.rowSize
    for k = file.fieldCount - 1, 0, -1 do
        local offset = mem.read("u32", at + k * COLUMN + 4)
        columns[mem.read("u32", at + k * COLUMN)] = { offset = offset, size = after - offset }
        after = offset
    end
    return columns, at + file.fieldCount * COLUMN - file._address
end

-- A column as struct's field
local function field(columns, name)
    for kind, size in KINDS do
        local column = columns[acnh.hash(`{name} {kind}`)]
        if column and column.size >= size then
            return `{column.offset} {kind}`
        end
    end
    local column = columns[acnh.hash(`{name}.hshCstringRef`)]
    if column then
        return `{column.offset} u32`
    end
    for _, text in columns do
        for length = 1, text.size do
            if columns[acnh.hash(`{name} string{length}`)] == text then
                return `{text.offset} char8[{length}]`
            end
        end
    end
    return nil
end

local function define(name, header)
    local columns, rows = readColumns(header)
    local rowName = name .. "Row"
    local classes

    local function at(self, i)
        if i % 1 ~= 0 or i < 0 or i >= #self then
            error(`no row {i}`, 3)
        end
        return classes[rowName](self.resource.rawData._address + rows)[i]
    end
    local lua = { __item = at }

    function lua.__len(self)
        return types.FileHeader(self.resource.rawData).rowCount
    end

    function lua.__iter(self)
        local count = #self
        return function(_, i)
            if i + 1 < count then
                return i + 1, at(self, i + 1)
            end
            return nil
        end, nil, -1
    end

    local found = {} -- column -> value -> the row it was in

    function lua.find(self, column, value)
        local rows = found[column]
        local row = rows and rows[value] and rows[value] < #self and at(self, rows[value])
        if row and row[column] == value then
            return row
        end
        rows, row = {}, nil
        for i, other in self do
            local at = other[column]
            if rows[at] == nil then
                rows[at] = i
            end
            if at == value then
                row = row or other
            end
        end
        found[column] = rows
        return row
    end

    local fields = setmetatable({}, {
        __index = function(_, column)
            return field(columns, column)
        end,
    })
    classes = acnh.define({
        [rowName] = { size = types.FileHeader(header).rowSize, fields = fields },
        [name] = { base = "Table", lua = lua },
    })
    return classes[name]
end

local slots, classes = {}, {}

return setmetatable({}, {
    __index = function(_, name)
        local mgr, file = types.BcsvMgr.instance(), `Bcsv/{name}.bcsv`
        local function at(i)
            local found = mgr.tables[i]
            return if found and found.name:text() == file and found.resource then found else nil
        end
        local found = mgr and slots[name] and at(slots[name])
        for i = 0, if mgr and not found then mgr.tableCount - 1 else -1 do
            found = at(i)
            if found then
                slots[name] = i
                break
            end
        end
        if not found then
            return nil
        end
        classes[name] = classes[name] or define(name, found.resource.rawData)
        return classes[name](found)
    end,
})
