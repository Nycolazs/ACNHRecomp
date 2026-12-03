#!/usr/bin/env python3
"""ACNH's types for lib/struct.luau, from NookKit and main: gen_types.py <exefs/main> <NookKit clone> <romfs> [--change]

Mods use what is there already: when a run would change or remove some of it, it says what and writes nothing, unless
with --change.

Writes games/acnh/types-<version>.luau, what the game runs with, and types/acnh/{types,classes,pages,tables}.luau, the
same for editors:
- the save: data/save-<version>.toml
- the UI, sead and the game's other classes: the #[repr(C)] structs of crates/nookkit-types. Their layouts are computed
  here and checked against the asserts next to them; methods are native! functions, virtuals the Vft traits
- every other page and control: harvest_classes.py; a page's panes (editors only): data/layouts-<version>.toml
- actors and what they are made of: harvest_classes.py
- sequences, after their page, and what state machines are in: harvest_states.py
- the columns of the parameter tables (editors only): romfs' Bcsv, which has the hashes of the names of bcsv_names.txt
"""
import bisect
import glob
import os
import re
import struct
import sys
import tomllib
import zlib

import harvest_classes
import harvest_states

VERSION = "3.0.3"
MODKIT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NOOKKIT = sys.argv[2]
EVENTS = f"{MODKIT}/tools/events-{VERSION}.txt"  # each one's name and vtable
SOURCES = NOOKKIT + "/crates/nookkit-types/src"

PRIMITIVES = {"u8": ("u8", 1), "i8": ("s8", 1), "u16": ("u16", 2), "i16": ("s16", 2), "u32": ("u32", 4), "i32": ("s32", 4),
              "u64": ("u64", 8), "i64": ("s64", 8), "usize": ("u64", 8), "isize": ("s64", 8), "f32": ("f32", 4),
              "f64": ("f64", 8), "bool": ("bool", 1)}
OPAQUE = {"c_void", "StateVtable", "InputFrame"}
EDITOR = {"bool": "boolean", "vec2": "vector", "vec3": "vector", "cstr": "string?", "void": "Address", "ptr": "number"}

# Functions known by their address only: their signatures
MORE = {
    "ViewPage": {"initializePage": ("game::UI::ViewPage::initialize", "void(void* config)"),
                 "dispatchLayoutBuilt": ("game::UI::ViewPage::dispatchLayoutBuilt", "void(LayoutBuiltEvent* event)"),
                 "destroy": ("game::UI::ViewPage::~ViewPage", "void()")},
    "Sequence": {"create": ("game::UISys::Sequence::create", "void(void* arg)")},
    "SequenceBase": {"baseOnActivate": ("game::UI::SequenceBase::onActivate", "void()"),
                     "baseOnDeactivated": ("game::UI::SequenceBase::onDeactivated", "void()"),
                     "baseUpdate": ("game::UI::SequenceBase::update", "void()")},
}

# Read in main's code (the names are ours). As lib/struct.luau takes them; "instance" is a singleton's
FOUND = {
    # nn::ui2d, what is drawn: the SDK's names
    "Pane": {"size": 0xd8,
             "fields": {"parent": "0x18 Pane*", "translate": "0x30 vec3", "rotate": "0x3c vec3", "scale": "0x48 vec2",
                        "size": "0x50 vec2", "visible": "0x58 bit0", "moved": "0x58 bit4", "alpha": "0x59 u8",
                        "name": "0xb0 char8[24]"},
             "methods": {"find": "0x27e6c0 Pane*(cstr name)"},  # it or what is in it
             "virtuals": {"materialCount": "0x50 u8()", "material": "0x58 Material*(u32 index)"}},
    "PartsCtrl": {"fields": {"rootPane": "0x1d0 PaneAccessor*",  # what has the pane, not the pane
                             "inOutState": "0x1b0 InOutState*",
                             # A page's sounds and effects (XLink): its builder gives its root the events (0x3c72e88)
                             "xlinkEvents": "0x1e0 XLinkEvents*", "ptrs1e0": None},
                  "methods": {"fireEvent": "0x3c66950 void(SafeString* name, XLinkEvent* event)"}},
    "InOutState": {"fields": {"vtable": "0x0 ptr"},  # setIn at once; a mode is how to play it
                   "virtuals": {"setIn": "0x20 void(bool on)", "playIn": "0x28 void(u32 mode)", "playOut": "0x30 void(u32 mode)",
                                "isIn": "0x48 bool()"}},
    "PaneAccessor": {"fields": {"pane": "0x8 Pane*"}},
    "Material": {"size": 0x50, "fields": {"oddTextures": "0x14 bit0", "manyTextures": "0x14 bit1",  # how many: 0 to 3
                                          "texture": "0x18 TextureMap*",  # the first
                                          "black": "0x8 u8[4]", "white": "0xc u8[4]", "floatBlack": "0x49 bit3",
                                          "floatWhite": "0x49 bit4", "ownsFloats": "0x49 bit5",
                                          # As 0x3c19c18 reads them: the texture maps' room (bits 0-1), the transforms'
                                          # count (bits 2-3), and the block of the maps (0x10 each) then the transforms
                                          "mapRoom": "0x10 u8", "counts": "0x14 u8", "block": "0x18 ptr"}},
    "TextureMap": {"size": 0x10, "fields": {"isCaptured": "0x0 bit8", "isOwned": "0x0 bit12",  # freed with the material
                                            "texture": "0x8 TextureInfo*"}},
    "TextureInfo": {"size": 0x20, "vtable": 0x4a17408,
                    "fields": {"descriptor": "0x8 s64", "width": "0x10 u16", "height": "0x12 u16"}},
    # A Model/<name>.Nin_NX_NVN.zs, as the pages load their icons
    "ModelLoader": {"size": 0x148,  # its constructor also makes the pages' states, for which there may be no memory
                    "fields": {"hasFailed": "0x8 bool", "handle": "0x10 ModelHandle", "index": "0x48 s32", "heap": "0x50 ModelHeap"},
                    "methods": {"isDone": "0x717520 bool()",
                                "texture": "0x3363a4c bool(ptr unused, TextureInfo* into)"}},
    "ModelHandle": {"size": 0x38, "vtable": 0x4aa8ad8,
                    "fields": {"isFree": "0x8 bit0", "isRequested": "0x8 bit1", "task": "0x18 ModelTask"}},
    "ModelTask": {"size": 0x20, "vtable": 0x4aa93e0, "fields": {"vtable": "0x0 ptr"}},
    "ModelMgr": {"instance": 0x4bce818,
                 "methods": {"load": "0x718830 bool(ModelLoader* loader, SafeString* name, ModelHeap heap, SafeString* options)"}},
    "ModelHeap": {"enum": "u32", "values": {"ui": 2}},
    # The island's clock, as its update (0x9818cc) runs it: neither lock set, it reads the device's clock into
    # deviceTime and moves time; with requested set it takes the request's date (2000 to 2099) and clears it
    "GameClock": {"instance": 0x4ca6480, "size": 0x40c0, "vtable": 0x482eb88,
                  "fields": {"deviceTime": "0x10 s64",  # seconds, UTC
                             "time": "0x18 s64", "zone": "0x38 s32",  # the island's; seconds from UTC
                             "now": "0x4060 CalendarTime", "locked": "0x4084 bool", "lockedDemo": "0x4085 bool",
                             "request": "0x408a CalendarTime", "speed": "0x4094 ClockSpeed", "requested": "0x4098 bool"}},
    # The island's weather (0x4ca7238): its own day (it takes the clock's when the field loads), today's pattern and
    # where it is. weather() is now's, from the hour of pattern's list (0x9868d0), rain made snow in the SeasonCalendar's
    # Snow_N/Snow_S days. Setting pattern changes it at once, until the next day picks another
    # days: the save's weather, live: yesterday's, today's (pattern) and tomorrow's patterns, its seed (UniqId) and the
    # hours' clouds, rainbows and auroras. patternOn/weatherOn: of any day, the cached three's or picked (0x98d9f0)
    "Env": {"instance": 0x4ca7238, "fields": {"date": "0x651e0 CalendarTime", "pattern": "0x651fc WeatherPattern",
                                             "days": "0x651f0 SaveWeather", "patterns": "0x653a0 s32",
                                             "hemisphere": "0x65204 Hemisphere"},
            "methods": {"weather": "0x986724 WeatherKind()", "weatherAt": "0x9868d0 WeatherKind(u8 hour)",
                        "patternOn": "0x98d9f0 WeatherPattern(SaveWeather* days, CalendarTime* date)",
                        "weatherOn": "0x98d8a8 WeatherKind(CalendarTime* date)",
                        "calendar": "0x98ae20 u8(u16 month, u16 day, CalendarKind kind)"}},
    # calendar(month, day, kind): the SeasonCalendar's value of that day, of the hemisphere's column (kind's _N or _S).
    # A row is of the days up to its Month and Day: snow is 1 from Nov 26 to Dec 10 and 2 to Feb 24 in the north
    "CalendarKind": {"enum": "u32", "values": {"shop": 0, "bush": 1, "spWeather": 2, "cloud": 3, "snow": 4, "season": 5,
                                               "weed": 6, "fog": 7, "sakura": 8}},
    # apply: the day's work when the island loads (0x266aab0), the weather's days among it: days is how many since the
    # save's last (0 for none), today the day now (from 5 AM), last the save's
    "DayChange": {"size": 0x30, "fields": {"days": "0x0 s64", "today": "0x10 CalendarTime", "last": "0x18 CalendarTime"},
                  "functions": {"apply": "0x266dba0 void(DayChange* change)"}},
    # write: a save, on the thread that asks for it (0x273d4c4 writes the files and commits them)
    "SaveWriter": {"methods": {"write": "0x273d404 void(SaveRequest* request)"}},
    "SaveRequest": {"fields": {"flags": "0x0 u64"}},
    # The sound's triggers by name, played next frame: what SoundTriggerEmit adds (0xd832a8), an id of -1 for one not
    # kept, at a position or (0, 0, 0)
    "SoundMgr": {"instance": 0x59e2a30, "fields": {"triggers": "0x3048 SoundTrigger*", "triggerRoom": "0x3050 s32",
                                                   "triggerStart": "0x3054 s32", "triggerCount": "0x3058 s32"}},
    "SoundTrigger": {"size": 0xa0, "fields": {"id": "0x0 s32", "position": "0x4 vec3", "name": "0x10 TextBuffer"}},
    # land: an item that falls lands (0x10f0c94): on the cells of the position, x and z from (p - 2.5) / 5 made even, the
    # field's items set as the game sets them (0x10f3880), seen at once. state 2 is a drop that is done; it is 0 after
    "ItemDrop": {"size": 0x14, "fields": {"state": "0x8 s32", "item": "0xc SaveItemName"},
                 "methods": {"land": "0x10f0c94 void(DropAt* at)"}},
    "DropAt": {"size": 0x14, "fields": {"position": "0x8 vec3"}},
    # measure: the cells an item takes, from its own (min, max: 0, 0 for one space of 2 x 2 cells), as it is set
    # support: the cells of the top of an item at a cell, facing a direction, where others go (false for none)
    "ItemArea": {"size": 0x28, "fields": {"minX": "0x10 s32", "minZ": "0x14 s32", "maxX": "0x20 s32", "maxZ": "0x24 s32"},
                 "methods": {"measure": "0x11e5518 void(SaveItemName* item)",
                             "support": "0x1400520 bool(SaveItemName* item, FieldCell* at, u32* direction)"}},
    # The field's items: its layers' cells are the save's (MainField.ItemLayer0's ItemArray[x][z] on the island, from
    # origin (0, 32); a room's ItemLayerList[0] from (22, 22)). Layer 0 is the ground, 1 on top of what is there, 2 to
    # 5 a room's walls (2 + the direction its items face)
    # The field's furniture are FtrActorMgr's actors, made around what the camera looks at when it moves (0x13a48d0).
    # With rescanAsked and rescanSeen (a full look sets it when asked, 0x13a2d80) it looks again for 10 frames
    "FtrActorMgrModeOutdoor": {"fields": {"rescanAsked": "0x280 bool", "rescanSeen": "0x281 bool"}},
    # In a house all are made as the room loads (0x1398b60), each with make: the item on a cell (at, from the field's
    # origin) of a layer (0 the floor, 1 on what is there). remove: the furniture on a cell of a layer, as the game's own
    # taking away does (0x1413b9c, mode 0 or 1): its actor and its cells, with what is on it; else, the cells of one
    # with no actor (0x13931b0). True when it had an actor
    "FtrActorMgr": {"methods": {"make": "0x1391ddc u64(u32* made, SaveItemName* item, FieldCell* at, u32* layer)",
                                "remove": "0x1392fac bool(u32* layer, FieldCell* at, s32* mode)"}},
    # A cell is 5 a side, cell x from 5x to 5x + 5 (0x13ca0bc). redraw: the field's drawn items that are not
    # furniture (FgActorParent), there as the cell is now; effect 0 is none (0x10dbc54)
    "FieldCell": {"size": 0x10, "fields": {"x": "0x8 s32", "z": "0xc s32"},
                  "methods": {"redraw": "0x10dbc54 void(s32 effect)"}},
    # field: where the player is, the island or a house's room; area its cells (0x194fa00), from the field's origin
    "FieldItemMgr": {"instance": 0x509d040, "fields": {"field": "0x1f8 FieldItems*"}},
    "FieldItems": {"fields": {"area": "0x38 ItemArea", "layers": "0xc8 FieldItemSlot[8]"}},
    "FieldItemSlot": {"size": 0x10, "fields": {"layer": "0x8 FieldItemLayer*"}},
    # A layer's cells are in the save: grid's save + offset (as 0x11e4d78 reads one), x and z from the layer's origin
    # put: an item and the cells of its space on the layer, as the game's own placing does (0x1950970)
    # clear: the item whose space has the cell, all its cells (Field_ClearPlacedObject); not what is drawn
    "FieldItemLayer": {"fields": {"originX": "0x10 s32", "originZ": "0x14 s32", "cells": "0x28 FieldItemCells"},
                       "methods": {"put": "0x11e5290 bool(SaveItemName* item, FieldCell* at)",
                                   "clear": "0x11e5af4 void(FieldCell* at)"}},
    "FieldItemCells": {"virtuals": {"grid": "0x0 FieldItemGrid*()"}},
    "FieldItemGrid": {"fields": {"save": "0x8 ptr"},
                      "virtuals": {"width": "0x18 u32()", "height": "0x20 u32()", "offset": "0x28 u64(s32 x, s32 z)"}},
    "TextBuffer": {"size": 0x10, "fields": {"text": "0x0 ptr", "length": "0x8 s32", "room": "0xc s32"},
                   "methods": {"set": "0x37d1670 u32(cstr text, s32 length)"}},
    # pick: a day's pattern from UniqId and the date, by the hemisphere's rates; events: festivals' own (EventDay00,
    # EventDay04). Each new day picks tomorrow's with it (0x27da85c): replaced, it sets the days to come; days already
    # in the save stay. ReserveWeatherPattern (52 for none) is today's once, set by SetWeatherPattern
    "SaveWeather": {"methods": {"pick": "0x27da340 WeatherPattern(CalendarTime* date, bool events)"}},
    # As seen in the game: 1 has a few clouds, 3 the gray of rain without it
    "WeatherKind": {"enum": "u32", "values": {"clear": 0, "sunny": 1, "cloudy": 2, "rainClouds": 3, "rain": 4,
                                              "hardRain": 5, "snow": 6, "hardSnow": 7}},
    "Hemisphere": {"enum": "u32", "values": {"north": 0, "south": 1}},  # 1 has snow in July, by Snow_S
    # WeatherPatternParam's Label by row; 43 has no row
    "WeatherPattern": {"enum": "s32", "values": {
                       "Fine00": 0, "Fine01": 1, "Fine02": 2, "Fine03": 3, "Fine04": 4, "Fine05": 5, "Fine06": 6,
                       "Cloud00": 7, "Cloud01": 8, "Cloud02": 9, "Rain00": 10, "Rain01": 11, "Rain02": 12,
                       "Rain03": 13, "Rain04": 14, "Rain05": 15, "FineCloud00": 16, "FineCloud01": 17,
                       "FineCloud02": 18, "CloudFine00": 19, "CloudFine01": 20, "CloudFine02": 21, "FineRain00": 22,
                       "FineRain01": 23, "FineRain02": 24, "FineRain03": 25, "CloudRain00": 26, "CloudRain01": 27,
                       "CloudRain02": 28, "RainCloud00": 29, "RainCloud01": 30, "RainCloud02": 31, "Commun00": 32,
                       "EventDay00": 33, "EventDay01": 34, "EventDay02": 35, "EventDay03": 36, "EventDay04": 37,
                       "Rain06": 38, "Fine07": 39, "Rain07": 40, "Fine08": 41, "Fine09": 42}},
    "ClockSpeed": {"enum": "s32", "values": {"stopped": 0, "normal": 1}},  # 2 to 6 add 1s, 10s, 1m, 10m, 1h per update
    "CalendarTime": {"size": 8, "fields": {"year": "0x0 s16", "month": "0x2 u8", "day": "0x3 u8", "hour": "0x4 u8",
                                           "minute": "0x5 u8", "second": "0x6 u8"}},  # nn::time's
    # The character maker. Its icons' builder (0x2b9d7d0) gives each icon iconTextures and resets its parts; cAppear_Enter
    # fills mouths (fillMouths); a request is what the page asks the sequence for, reset to -1
    # The value of each list or row of buttons: cAppear_Enter (0x2ba1460) shows the face's value as the one at its index
    "CharaMakeSeq": {"fields": {"face": "0x314 CharaMakeFace", "hairs": "0x330 ObjArray<u32>", "hairColors": "0x650 ObjArray<u32>",
                                "eyes": "0x770 ObjArray<u32>", "eyeColors": "0xad0 ObjArray<u32>", "cheeks": "0xbb0 u32[3]",
                                "mouths": "0xbc0 ObjArray<u32>", "faceColors": "0xca0 ObjArray<u32>",
                                "iconTextures": "0xff0 void", "request": "0x1cfcc CharaMakeRequest",
                                "mw": "0x310 u32"},  # what the MW buttons pick: 0 or 1
                     "methods": {"enableGroup": "0x2ba7fe0 void(CharaMakeGroup group, u32 enable, u32 mode)"},
                     # cAppear_Enter fills the lists; a value is offered when the player has its event flag (AddHairColor,
                     # AddBodyColor: faceColors are the skin's, UnlockPlayerHair44...). The eyes are filled in it, the noses
                     # and cheeks are not lists. fillHairs' flag is the seq's 0x320 bit 0: without it, hair 1 is offered
                     "functions": {"fillMouths": "0x2b8fe60 void(ObjArray<u32>* mouths)",
                                   "fillHairs": "0x2b8f150 void(ObjArray<u32>* hairs, PlayerIndex* player, u32 flag)",
                                   "fillHairColors": "0x2b8f4f0 void(ObjArray<u32>* hairColors, PlayerIndex* player)",
                                   "fillEyeColors": "0x2b8fb00 void(ObjArray<u32>* eyeColors, PlayerIndex* player)",
                                   "fillFaceColors": "0x2b90010 void(ObjArray<u32>* faceColors, PlayerIndex* player)"}},
    # A row of buttons or a list, as enableGroup turns them on and off
    "CharaMakeGroup": {"enum": "u32", "values": {"faceColor": 0, "hair": 1, "hairColor": 2, "eye": 3, "eyeColor": 4, "nose": 5,
                                                 "mouth": 6, "cheekColor": 7, "cheek": 8, "mw": 9, "myDesign": 10}},
    "CharaMakeRequest": {"size": 12, "fields": {"state": "0x0 s32", "item": "0x4 s32", "category": "0x8 CharaMakeCategory"}},
    # What a request is for: picked (state 3), cPlay_Exec (0x2ba4a00) writes that byte of the face. Not the groups' order
    "CharaMakeCategory": {"enum": "s32", "values": {"none": -1, "faceColor": 0, "hair": 1, "hairColor": 2, "eye": 3,
                                                    "eyeColor": 4, "nose": 5, "mouth": 6, "cheek": 7, "cheekColor": 8,
                                                    "mw": 9, "myDesign": 10}},
    # What the maker edits: copied from and back to MenuSequences' state (+0x28, at +0x920); named by the control that shows it
    "CharaMakeFace": {"size": 12, "fields": {"hair": "0x0 u8", "hairColor": "0x1 u8", "eye": "0x2 u8", "eyeColor": "0x3 u8",
                                             "nose": "0x4 u8", "mouth": "0x5 u8", "cheek": "0x6 u8", "cheekColor": "0x7 u8",
                                             "faceColor": "0x8 u8", "myDesign": "0xa u16"}},
    # Its builders (0x2b95580, 0x2b9656c) find them by pane: the field's name is the pane's (L_BtnNose_00..02 is noses)
    "CharaMakePage": {"fields": {"mwMan": "0x588 AppUniteBtnCtrl*", "mwWoman": "0x590 AppUniteBtnCtrl*",
                                 "noses": "0x598 AppUniteBtnCtrl*[3]", "mouths": "0x5b0 AppUniteBtnCtrl*[4]",
                                 "cheekColors": "0x5d0 AppUniteBtnCtrl*[2]", "cheeks": "0x5e0 AppUniteBtnCtrl*[3]",
                                 "myDesigns": "0x5f8 AppUniteBtnCtrl*[2]", "ok": "0x608 AppUniteBtnCtrl*",
                                 "faceColors": "0x610 AppUniteBtnCtrl*[12]", "eyeList": "0x670 AppScrollBtnListCtrl*",
                                 "hairList": "0x678 AppScrollBtnListCtrl*", "hairColorList0": "0x680 AppScrollBtnListCtrl*",
                                 "eyeColorList0": "0x688 AppScrollBtnListCtrl*", "hairColorList1": "0x690 AppScrollBtnListCtrl*",
                                 "eyeColorList1": "0x698 AppScrollBtnListCtrl*"}},
    "CharaMakeParamMgr": {"instance": 0x4bf00a0, "size": 0x268,
                          # The CharaMake*Param tables, by their vtables: HairStyle, HairColor, SkinColor, EyeColor,
                          # NoseType, EyeType, MouthType, CheekType
                          "fields": {"hairs": "0x8 Table*", "hairColors": "0x10 Table*", "skinColors": "0x18 Table*",
                                     "eyeColors": "0x20 Table*", "noses": "0x28 Table*", "eyes": "0x30 Table*",
                                     "mouths": "0x38 Table*", "cheeks": "0x40 Table*"}},
    "CharaMakeIconCtrl": {"fields": {"textures": "0x208 void*", "parts": "0x228 CharaMakeIconPart[7]"},
                          "methods": {"render": "0x2fc37ac void(CharaMakeFace* face)",
                                      "moveFrom": "0x2fc3ff0 void(CharaMakeIconCtrl* other, CharaMakeFace* face)",
                                      "release": "0x2fc4398 void()", "tick": "0x2fc47d8 void()"},
                          "functions": {"find": "0x2baaf20 CharaMakeIconCtrl*(OffsetList<Control>* children)"}},  # by type
    "CharaMakeIconPart": {"size": 0x50, "methods": {"reset": "0x2fc3694 void()"}},
    # The online session; with more than one player the island has no new day
    "SessionMgr": {"instance": 0x527d558, "size": 0xb8, "fields": {"session": "0x0 Session*"}},
    "Session": {"fields": {"players": "0x476 u8"}},
    "Layout": {"fields": {"name": "0x30 cstr"},
               "methods": {"build": "0x268d60 u64(void* result, void* device, LayoutFile* file, void* accessor, void* args, "
                                    "void* parts)"}},
    "LayoutFile": {"size": 0x14, "fields": {"headerSize": "0x6 u16", "fileSize": "0xc u32", "blockCount": "0x10 u16"}},
    "LayoutBlock": {"size": 0x8, "fields": {"kind": "0x0 LayoutBlockKind", "blockSize": "0x4 u32"}},
    "LayoutBlockKind": {"enum": "u32", "values": {k: int.from_bytes(k.encode(), "little") for k in (
        "lyt1", "pan1", "pic1", "txt1", "wnd1", "bnd1", "prt1", "ali1", "scr1", "cpt1", "mat1", "usd1", "pas1", "pae1", "grp1", "grs1",
        "gre1", "cnt1", "txl1")}},
    "LayoutInfo": {"base": "LayoutBlock", "size": 0x1c, "fields": {"name": "0x1c char8[32]"}},
    "LayoutPane": {"base": "LayoutBlock", "size": 0x54,
                   "fields": {"visible": "0x8 bit0", "fades": "0x8 bit1", "origin": "0x9 u8", "alpha": "0xa u8", "name": "0xc char8[24]", "translate": "0x2c vec3",
                              "rotate": "0x38 vec3", "scale": "0x44 vec2", "size": "0x4c vec2"}},
    "LayoutPicture": {"base": "LayoutPane", "fields": {"material": "0x64 u16", "uvCount": "0x66 u8"}},
    # part: the layout's name when there are no properties, else it is after them
    "LayoutParts": {"base": "LayoutPane", "size": 0x60, "fields": {"propertyCount": "0x54 u32", "magnify": "0x58 vec2",
                                                                   "part": "0x60 char8[64]"}},
    "LayoutPartsProperty": {"size": 0x28, "fields": {"name": "0x0 char8[24]"}},
    "LayoutText": {"base": "LayoutPane", "fields": {"bufferBytes": "0x54 u16", "position": "0x5c LayoutTextPosition", "labelOffset": "0x80 u32"}},
    "LayoutTextPosition": {"enum": "u8", "values": {"center": 0, "left": 1, "right": 2}},
    "LayoutMaterials": {"base": "LayoutBlock", "fields": {"count": "0x8 u16", "offsets": "0xc u32[256]"}},
    "LayoutTextures": {"base": "LayoutBlock", "fields": {"count": "0x8 u16", "offsets": "0xc u32[256]"}},  # names after them
    "LayoutMaterial": {"fields": {"name": "0x0 char8[28]", "black": "0x24 u8[4]", "white": "0x28 u8[4]"}},
    "LayoutTextLabel": {"size": 0x20, "fields": {"text": "0x0 char8[32]"}},
    "MapCtrl": {"methods": {"toMap": "0x2ff530c vec3(vec3* position)"}},
    "PlayerInputState": {"fields": {"heldKeys": "0x0 Keys", "consumedKeys": "0x3c Keys", "consumedAnalog": "0x40 Sticks"}},
    "Keys": {"size": 4, "fields": "ButtonId"},  # a bit each
    "Sticks": {"size": 4, "fields": {"left": "0x0 bit0"}},
    "SetContentParams": {"fields": {"loop": "0x17 bool"}},
    "ListMove": {"enum": "u32", "values": {"none": 0, "column": 1, "line": 2}},
    "ListDirection": {"enum": "u32", "values": {"up": 0, "down": 1}},
    "LpPageBase": {"virtuals": {"priorManipulateImpl": "0x48 void(InputFrame* input, bool blocked)",
                                "manipulateImpl": "0x50 void(InputFrame* input, bool blocked)"}},
    "UiSystem": {"instance": 0x59f83f0, "fields": {"contexts": "0x418 UiContexts*"}},
    "UiContexts": {"fields": {"mask": "0x10 u32"}},
    "ScrollBtnListCtrl": {"fields": {"loops": "0x3e8 bit1", "moveKind": "0x3ec ListMove",
                                     "moveDirection": "0x3f0 ListDirection", "moveBy": "0x3f4 s32", "moveAlternate": "0x3f8 bool", "focusedLine": "0x440 s32",
                                     # Not pointer handlers: attach (0x3763fe0) gives them to Page::addKeyHandler, and
                                     # disable (0x335b550) turns off their 0xbc, KeyHandler.enabled
                                     "keyHandlers": "0x480 ListKeyHandler[6]", "pointerHandler": None},
                          "methods": {"move": "0x375fd8c void()"}},
    # The list's key handlers, as attach adds them: the first four with keys of the game's, the last two with
    # AttachParams.keys, when neither is invalid
    "ListKeyHandler": {"size": 0x10, "fields": {"handler": "0x0 KeyHandler*"}},
    "AttachParams": {"fields": {"keys": "0x18 ButtonId[2]", "key18": None, "key1c": None}},
    "WorkBenchNumSelectPage": {"fields": {"list": "0x578 ScrollBtnListCtrl*"}},
    "KitchenNumSelectPage": {"fields": {"list": "0x578 ScrollBtnListCtrl*"}},
    "WorkBenchNumSelectSeq": {"methods": {"bindRows": "0x3469b50 void(ScrollEvent* event)"}},
    "KitchenNumSelectSeq": {"methods": {"bindRows": "0x2de7730 void(ScrollEvent* event)"}},
    "KeyboardMgr": {"instance": 0x5255a60},
    # sead's, as HeapMgr finds the current heap: the thread is nn::os::GetTlsValue of the slot (0x3ba21a0 inlines it)
    "ThreadMgr": {"instance": 0x59e7790, "fields": {"threadSlot": "0x68 u32"},
                  "functions": {"threadOf": "0x3f033a0 Thread*(u32 slot)"}},
    "Thread": {"fields": {"currentHeap": "0xa8 Heap*"}},
    "Graphics": {"instance": 0x59e77d8, "fields": {"device": "0x48 void*"}},  # what a layout's textures are made with (0x3ba4210)
    "CameraFlags": {"instance": 0x53f5738, "fields": {"locked": "0x200 bit9"}},
    "Camera": {"functions": {"canTilt": "0x241dab4 bool()"}},
    "AmiiboScan": {"fields": {"frame": "0xf4 s32", "timeout": "0xf8 u16"}, "methods": {"start": "0xbc3fa0 void()"}},
    "AnimPlayer": {"methods": {"setRate": "0x3750760 void(f32 rate)"}},
    "HumanActorLook": {"fields": {"anim": "0x1138 AnimPlayer*"},  # a name in HumanAnimParam
                       "methods": {"playAnim": "0x16081d0 u64(SafeString* name, u32 layer, u64, u32)"}},
    # The bubbles over the players' heads: what they say
    "ChatBalloonSeq": {"instance": 0x55658d0, "fields": {"balloons": "0x220 ChatBalloon[9]"},
                       "methods": {"setTyped": "0x2bb11c0 void(WideString* text, PlayerIndex* player, bool sends)"}},
    "ChatBalloon": {"size": 0x320, "fields": {
        "text": "0x8 char16*", "capacity": "0x10 s32", "player": "0x2f4 u8", "frames": "0x2f8 s32", "kind": "0x300 BalloonKind",
        "isShown": "0x30c bit0", "isTyped": "0x30c bit3"}},
    "BalloonKind": {"enum": "u32", "values": {"chat": 1, "typed": 7}},
    "WideString": {"size": 0x18, "fields": {"vtable": "0x0 ptr", "text": "0x8 char16*", "capacity": "0x10 s32"}},
    "PlayerActions": {"size": 8, "fields": {"act": "0x0 bit0", "pickUp": "0x0 bit3", "y": "0x0 bit38"}},
    "ItemAccessor": {"size": 0x18, "fields": {"item": "0x8 SaveItemName", "row": "0x10 ptr"},
                     "methods": {"init": "0x19d5d04 void(SaveItemName* item)", "isStackable": "0x19f0020 bool()",
                                 "quantity": "0x19f02d0 s32()", "stackLimit": "0x19f2610 s32()",
                                 "setQuantity": "0x19f2bc0 bool(u8 quantity)", "canStackWith": "0x19f28ac bool(SaveItemName* item)",
                                 "toolKind": "0x19d78cc ToolKind()", "diyCard": "0x1a0c3c8 u32()", "cookingCard": "0x1a0d26c u32()",
                                 "menuIcon": "0x19f43a0 u32()", "picture": "0x19f5e70 bool(FixedSafeString<64>* name)",
                                 # placement: how it is put; 1 to 6 have a top others go on, 5 and 7 go on one,
                                 # 10 hangs on a wall (0x1288cf0). direction: SystemParam's 0 to 3
                                 "placement": "0x19e7550 u16()", "direction": "0x19e98d0 u32()",
                                 "isFurniture": "0x19e59b0 bool()"}},  # its ItemKind's CanFtr: it has an FtrActor
    "ItemNameText": {"size": 0x3d0, "fields": {"kind": "0x8 u32", "singular": "0x10 TextForm", "plural": "0x1f0 TextForm"},
                     "methods": {"build": "0x1b0c050 bool(ItemAccessor* item, void* loader)",
                                 "init": "0x1b0b8d4 void(SaveItemName* item, void* loader)",
                                 "make": "0x1b0bafc void(SaveItemName* item, void* loader)"}},
    "TextForm": {"size": 0x1e0, "fields": {"text": "0x8 char16*", "capacity": "0x10 u32"}},
    # canPickUp: false for a visitor and some kinds of item (0x2326c14); pickUpPressed: the player's pressedActions.pickUp,
    # false on every call seen (the press picks up, or says the pockets are full, before it); other: the player's second
    # item at 0x1ea0, that some of the time is shown in its place (0x226af00 calls it)
    "ItemBalloon": {"methods": {"show": "0x2ddbacc void(SaveItemName* item, PlayerIndex* player, bool canPickUp, "
                                         "bool pickUpPressed, SaveItemName* other)"}},
    "NameWindow": {"methods": {"show": "0x3011440 void(NameWindowItem* shown)"}},  # what the cursor is on
    "NameWindowItem": {"fields": {"anchor": "0x0 Pane*", "item": "0x8 SaveItemName"}},
    "CatalogSeq": {"methods": {"bindRows": "0x2b6af40 void(ScrollEvent* event)",
                               "showColor": "0x2b69630 void(SaveItemName* item)", "order": "0x2b7f384 void()"}},
    "HotelCatalogSeq": {"methods": {"bindRow": "0x2d60930 void(SaveItemName* item, u32 slot)"}},
    "NatteeCatalogSeq": {"fields": {"shownColor": "0x574f8 s32"},
                         "methods": {"bindRow": "0x2f99110 void(SaveItemName* item, u32 slot)",
                                     "showColor": "0x2f98930 void(SaveItemName* item)"}},
    "NatteeCatalogPage": {"fields": {"colors": "0x590 ColorBtnList*"}},
    "ColorBtnList": {"fields": {"content": "0x220 ColorContent*"}},
    "ColorContent": {"fields": {"item": "0x8 SaveItemName", "count": "0x10 s32", "items": "0x18 SaveItemName**"}},
    "ShopSonkatsuSeq": {"methods": {"bindRow": "0x31253d0 void(SaveItemName* item, u32 slot)"}},  # Nook Miles
    # What gives a conversation the name of an item: of its own, of a menu's result, of the script's
    "TalkItemName": {"fields": {"event": "0x8 TalkEvent*"}, "methods": {
        "setOwn": "0xc56ee0 void()", "setResult": "0xc5bff0 void()", "setScript": "0xa45cc0 void()"}},
    "TalkEvent": {"fields": {"player": "0x2a8 u8"}},
    "TalkContext": {"fields": {"message": "0x0 TalkMessage*", "window": "0x2c TalkWindow"}},
    "TalkWindow": {"enum": "s32", "values": {"talk": 0, "dialog": 1, "balloon": 2}},
    # The one conversation: its singleton is built at 0x1adff98 (0x89a0 bytes), the message in it by 0x1af7564
    "TalkMgr": {"instance": 0x523ec08, "size": 0x89a0, "fields": {"message": "0x8 TalkMessage"}},
    # The part of an actor that talks, at an offset of its own in each class (the player's 0x1a10, a villager's
    # 0x189d8): no way back to the actor, so TalkMessage:speakerActor finds it. The message's "in" (0x1af9d74) puts
    # the window by it. A message's owner is the talker whose conversation it is (a villager's, in one with them):
    # whose message it is comes from its player (0x1b04544). player: the one in its conversation (a player's own index
    # on theirs; not set by a passing remark), 0xff out of one
    "Talker": {"vtable": 0x493e560, "fields": {"player": "0xc u8"}},
    "TalkMessage": {
        "fields": {"context": "0x20 TalkContext*", "speaker": "0xc0 Talker*", "owner": "0xb8 Talker*", "bank": "0x2480 SafeString", "label": "0x24f0 SafeString",
                   "text": "0x28 MessageText*", "stateMachine": "0x40 StateMachine", "choiceOpens": "0xac bool",
                   "delay": "0x2464 s32", "goOn": "0x2476 bool", "hasChoices": "0x2478 bool", "endsNow": "0x247c bool"},
        "states": {i: (name, [f"{at:x}" for at in functions]) for i, (name, functions) in enumerate({
            "idle": (0x1af87cc, 0x1af87d0, 0x1af87d4), "ready": (0x1af87d8, 0x1af8800, 0x1af9cd8),
            "in": (0x1af9cdc, 0x1af9d74, 0x1af9f30), "play": (0x1af9f74, 0x1af9fb0, 0x1afa300),
            "fermata": (0x1afa30c, 0x1afa310, 0x1afa394), "pause": (0x1afa398, 0x1afa4a4, 0x1afa834),
            "out": (0x1afa838, 0x1afa8e4, 0x1afa9f0), "stand": (0x1afaa0c, 0x1afaa48, 0x1afab5c),
            "suspend": (0x1afab98, 0x1afab9c, 0x1afabcc), "choice": (0x1afabd0, 0x1afac9c, 0x1afb1c4)}.items())}},
    "TextProgress": {"enum": "u32", "values": {"page": 2, "end": 3, "input": 4}},
    "Pad": {"fields": {"held": "0x8 PadKeys"}, "functions": {"active": "0x2435188 Pad*()"}},
    "PadKeys": {"size": 2, "fields": {"a": "0x0 bit0", "b": "0x0 bit1", "x": "0x0 bit3", "y": "0x0 bit4", "l": "0x0 bit13",
                                      "r": "0x0 bit14"}},  # sead's order
    "HopResult": {"enum": "s32", "values": {"none": 0, "ready": 1, "waiting": 2}},  # waiting: hopFrames counts
    "ToolKind": {"enum": "u32", "values": {"ladder": 0x11, "pole": 0x28}},
    "ContactRequest": {"fields": {"classes": "0x20 ContactClasses"}},
    "ContactClasses": {"enum": "u32", "values": {"edge": 6}},
    "PlayerParameters": {"fields": {"hopFrames": "0xed0 PlayerParameter"}, "functions": {"get": "0x241e98c PlayerParameters*(u32 kind)"}},
    "PlayerParameter": {"size": 0x30, "virtuals": {"value": "0xf0 s32*()"}},
    "SaveMuseum": {"methods": {"isDonated": "0x26bf130 bool(SaveItemName* item)"}},
    "UIMgr": {"functions": {"findMessage": "0x3c4cd40 bool(WideBuffer* text, SafeString* file, SafeString* label)"}},
    "WideBuffer": {"size": 0x18, "fields": {"vtable": "0x0 ptr", "text": "0x8 char16*", "capacity": "0x10 s32"}},  # sead's
    "PlayerIndex": {"size": 1, "fields": {"index": "0x0 u8"}},
    "House": {"functions": {"isPlayersOwn": "0x2815598 bool(PlayerIndex* player)"}},  # where the player is
    "PocketMenuSeq": {"functions": {"requestOpen": "0x33598a0 void(PlayerIndex* player, PocketOpenOptions* options)"},
                      "fields": {"selectedSlots": "0x1c4e8 bit[64]", "blockedSlots": "0x1c4f0 bit[64]",
                                 "selectionLimit": "0x1c4f8 s32", "mode": "0x1c4fc PocketMode", "opensCommands": "0x1c51a bit2"},
                      "methods": {"split": "0x3076348 bool()"}},
    "ItemCount": {"size": 4, "fields": {"count": "0x0 s32"}},
    "CatchMessage": {"fields": {"event": "0x8 TalkEvent*"},  # what the event says; false for nothing
                     "methods": {"fish": "0xb72898 bool()", "insect": "0xb73768 bool()", "dive": "0xb70888 bool()"}},
    "DigRequest": {"fields": {"item": "0x1c SaveItemName"}},
    # What events do and ask: events-3.0.3.txt has the vtable of each
    "EventFlowAction": {"fields": {"event": "0x8 TalkEvent*", "nameHash": "0x10 u32", "paramCount": "0x20 s32", "params": "0x28 EventParam**"},
                        "virtuals": {"isAtOnce": "0x30 bool()", "start": "0x40 void(EventPlace* place)", "update": "0x48 void()",
                                     "stop": "0x50 void()", "run": "0x58 void(EventPlace* place)"}},  # at once: only run
    "EventFlowQuery": {"fields": {"event": "0x8 TalkEvent*", "nameHash": "0x10 u32", "paramCount": "0x20 s32", "params": "0x28 EventParam**"},
                       "virtuals": {"ask": "0x30 u32(EventPlace* place)"}},
    "EventPlace": {"size": 0x20, "fields": {"entry": "0x0 SafeString", "flow": "0x10 SafeString"}},
    "EventParam": {"fields": {"kind": "0x0 ptr", "name": "0x8 SafeString", "flag": "0x18 bool", "integer": "0x18 s32",
                              "number": "0x18 f32", "text": "0x20 cstr"}},
    # Bells: in the wallet and the pockets' bags, and at the bank
    "Wallet": {"functions": {"total": "0x257abf0 u32(PlayerIndex* player)", "space": "0x257ad90 u32(PlayerIndex* player)",
                             "pay": "0x257b340 void(PlayerIndex* player, u32 bells)",
                             "add": "0x257af90 void(PlayerIndex* player, u32 bells)",
                             "capacity": "0x257b6f0 u32(PlayerIndex* player, u32 reservedSlots)",  # of bells it takes
                             "slotsAfterPaying": "0x2579fe0 u32(PlayerIndex* player, u32 bells, u32 tickets)"}},
    # wears: yes to "Do you want to wear what you picked out?" (DIALOG_Msg 2005; 0x31141cc)
    "ShopBuyTailorSeq": {"methods": {"checkOut": "0x311d3b0 void(bool wears)"}},
    "Savings": {"functions": {"total": "0x257f8b0 u32(PlayerIndex* player)",
                              "deposit": "0x257f9f0 void(PlayerIndex* player, u32 bells)",  # out of nowhere, to 999999999
                              "withdraw": "0x257fb30 void(PlayerIndex* player, u32 bells)"}},
    # The Miles of Nook Miles, not the tickets; add counts as the game's do (a total, an achievement), to 9999999
    "Miles": {"functions": {"total": "0x26a139c u32(PlayerIndex* player)", "earned": "0x26a14bc u32(PlayerIndex* player)",
                            "add": "0x26a1814 void(PlayerIndex* player, u32 miles)",
                            "pay": "0x26a1b64 void(PlayerIndex* player, u32 miles)"}},
    # Of who plays here, for the Paradise Planning work
    "Poki": {"functions": {"total": "0x2580a20 u32(PlayerIndex* player)", "add": "0x2580b60 void(PlayerIndex* player, u32 poki)",
                           "pay": "0x2580cb0 void(PlayerIndex* player, u32 poki)"}},
    "HotelTickets": {"functions": {"total": "0x2676bdc u32(PlayerIndex* player)",
                                   "add": "0x2676d24 void(PlayerIndex* player, s32 tickets)",
                                   "pay": "0x2676f7c void(PlayerIndex* player, s32 tickets)"}},
    "Storage": {"functions": {"put": "0x257d630 bool(PlayerIndex* player, SaveItemName* item)",  # also onto stacks there
                              "item": "0x257ce80 SaveItemName*(PlayerIndex* player, u32 slot)",
                              "freeSlots": "0x257c230 s32(PlayerIndex* player)"}},
    # What the game remembers, by the Key of EventFlagsPlayerParam, EventFlagsLandParam (the island's), and for a
    # villager EventFlagsNpcSaveParam and, per player, EventFlagsNpcMemoryParam. Setting one cuts it to its MaxValue,
    # and tells the other players of those that are for them
    "PlayerFlags": {"functions": {"get": "0x264bce0 u32(PlayerIndex* player, SafeString* key)",
                                  "set": "0x264bfe8 void(PlayerIndex* player, SafeString* key, u32 value)"}},
    "LandFlags": {"functions": {"get": "0x263ea30 u16(SafeString* key)", "set": "0x263f3c4 void(SafeString* key, u32 value)"}},
    # Who lives here, by house: 0 to 9
    "Villager": {"functions": {"id": "0x20d7c00 bool(FixedSafeString<64>* id, u32 index)",  # false in an empty one
                               "friendship": "0x20d7160 u32(u32 index, PlayerIndex* player)",
                               "befriend": "0x20d7310 void(u32 index, PlayerIndex* player, s32 change)",
                               "flag": "0x26490f0 u16(u32 index, SafeString* key)",
                               "setFlag": "0x26494ac void(u32 index, SafeString* key, u32 value)",
                               "memory": "0x2646c30 u8(u32 index, PlayerIndex* player, SafeString* key)",
                               "setMemory": "0x255d4e0 void(u32 index, PlayerIndex* player, SafeString* key, u32 value)"}},
    "SaveItemFreeParam": {"fields": {"value": "0x0 u32"}},  # by the item: a recipe's number, a stack's less one...
    # postCalc: after the game's own update, and before it draws
    "SystemTask": {"methods": {"postCalc": "0x3a00b10 void()"}},
    # The settings of the AAMP files (bloom, shadows, fog, lights...): lists of objects of parameters, each by the CRC32 of
    # its name. The game loads a file into its own objects, and works with those
    "AglList": {"fields": {"objects": "0x8 AglObject*", "lists": "0x18 AglList*", "hash": "0x28 u32", "next": "0x30 AglList*",
                           "name": "0x40 cstr"},
                "methods": {"load": "0x3855fe0 void(bool blends, void* from, void* to, f32 blend)"},
                "virtuals": {"loaded": "0x28 void()"}},
    # Of a file: what has loadFile at its virtual
    "AglFile": {"base": "AglList", "fields": {"functions": "0x0 AglFileTable*", "extension": "0x48 FixedSafeString<64>"},
                "methods": {"loadFile": "0x3855e18 void(void* file)"}},
    "AglFileTable": {"fields": {"loadFile": "0x50 ptr"}},
    "AglObject": {"fields": {"parameters": "0x8 AglParameter*", "hash": "0x1c u32", "next": "0x20 AglObject*",
                             "name": "0x28 cstr"},
                  "methods": {"load": "0x3856720 void(bool blends, void* from, void* to, AglList* list, f32 blend)"},
                  "virtuals": {"loaded": "0x28 void()"}},
    "AglParameter": {"fields": {"class": "0x0 ptr", "hash": "0x8 u32", "next": "0x10 AglParameter*"},
                     "virtuals": {"kind": "0x38 AglKind()", "value": "0x48 AglValue*()"}},
    "AglKind": {"enum": "s32", "values": {"bool": 0, "f32": 1, "s32": 2, "vec2": 3, "vec3": 4, "vec4": 5, "color": 6,
                                          "text32": 7, "text64": 8, "curve": 12, "text256": 15, "u32": 17, "text": 20}},
    "AglValue": {"fields": {"flag": "0x0 bool", "integer": "0x0 s32", "number": "0x0 f32", "numbers": "0x0 f32[4]",
                            "text": "0x0 char8[32]"}},
    "Dream": {"functions": {"isAwake": "0xf70488 bool()"}},
    "Achievements": {"functions": {"add": "0x269a9f0 void(PlayerIndex* player, SafeString* name, s32 count)"}},
    "PocketOpenOptions": {"fields": {"mode": "0x0 PocketMode"}},
    "MutexType": {"size": 0x20, "fields": {"locks": "0x8 s32", "owner": "0x10 u64", "state": "0x18 u32"},
                  "methods": {"lock": "0x3f03880 void()", "unlock": "0x3f038c0 void()"}},  # nn::os::LockMutex, UnlockMutex
    # What updates the sequences that are in its list: those of a menu's, or the phone's
    "SequenceMgr": {"size": 0x110,
                    "fields": {"sequences": "0x40 SequenceLink", "count": "0x50 s32", "heap": "0xb8 Heap*",
                               "mutex": "0xf0 MutexType"},
                    "methods": {"activate": "0x376b090 void(Sequence* sequence)",
                                "deactivate": "0x376b2b0 void(Sequence* sequence)"}},
    "SequenceLink": {"size": 0x10, "fields": {"next": "0x0 SequenceLink*", "previous": "0x8 SequenceLink*"}},
    "Sequence": {"fields": {"link": "0x18 SequenceLink", "context": "0x98 SequenceMgr*"},
                 "methods": {"finish": "0x3768b80 void()"}, "virtuals": {"delete": "0x18 void()"}},
    "MenuSequences": {"instance": 0x5639190,
                      "fields": {"keyGuide": "0x58 KeyGuideSeq*", "pockets": "0x88 PocketMenuSeq*",
                                 "device": "0x90 MenuDeviceSeq*", "cursor": "0xd0 SelectCursorSeq*"}},
    # The phone's grid: its list of apps, and the pager of their buttons
    "MenuDeviceSeq": {"fields": {"count": "0x228 s32", "capacity": "0x22c s32", "entries": "0x230 PhoneEntry**",
                                 "entriesAt": "0x230 ptr", "free": "0x238 PhoneEntry*", "pager": "0x248 PhonePager",
                                 "pages": "0x2b4 s32", "focused": "0x308 s32", "event": "0x310 s32",
                                 "eventIndex": "0x314 s32"},
                      "methods": {"showTitle": "0x2e5abac void(u32 index)",
                                  "showPage": "0x2e5afd0 void(PhonePagerPage** page)",
                                  "addGuides": "0x2e5fe5c void()", "enablePage": "0x2e5ca50 void(bool enable)",
                                  "enableOtherPage": "0x2e5cb2c void(bool enable)"}},
    "PhoneEntry": {"size": 8, "fields": {"app": "0x0 s32", "next": "0x0 PhoneEntry*", "all": "0x0 u64"}},
    "PhonePager": {"fields": {"pageCapacity": "0x24 s32"},
                   "methods": {"indexOf": "0x3306580 s32(Control* button)",
                               "start": "0x3305830 void(PhonePagerConfig* config)"}},
    "PhonePagerConfig": {"fields": {"pages": "0x0 s32", "first": "0x4 s32"}},
    "PhonePagerPage": {"fields": {"count": "0x0 s32", "buttons": "0x8 AppUniteBtnCtrl**"}},
    "SwkbdPage": {"methods": {"wake": "0x3c5c660 void(u32 unk)"}},
    "Page": {"methods": {"makeNavigator": "0x3c59360 void(CursorCount* cursors)"}},
    "CursorCount": {"size": 4, "fields": {"count": "0x0 u32"}},
    "PageBase": {"methods": {"initializeBase": "0x2af0fa4 void()"}},
    "FocusNavigator": {"fields": {"nodes": "0x0 OffsetList<FocusNode>"}},
    "FocusNode": {"fields": {"listNode": "0x8 ListNode", "navigator": "0x18 FocusNavigator*", "ptr10": None, "focusRoot": None}},
    "XLinkEvents": {"fields": {"all": "0x28 OffsetList<XLinkEvent>"}},
    "XLinkEvent": {"size": 0x80, "fields": {"name": "0x20 SafeString"}},
    "SelectCursorSeq": {"fields": {"hides": "0x26c bool"}},
    "KeyGuideSeq": {"fields": {"replaces": "0x239 bit0", "empties": "0x239 bit1", "hides": "0x239 bit2"}},
    # A control's texts, panes and so on, by the names its layout gives them (0x376e230 makes them)
    "AppBodyCtrl": {"fields": {"parts": "0x200 ControlParts"}},
    "ControlParts": {"size": 0x40, "fields": {"textCount": "0x10 u32", "texts": "0x18 TextAnimCtrl**"},
                     "methods": {"make": "0x376e230 void(Control* control, ControlPartsWanted* wanted)"}},
    "ControlPartsWanted": {"size": 0x30, "fields": {"texts": "0x18 NameArray*"}},
    "NameArray": {"size": 0x10, "fields": {"count": "0x0 u32", "names": "0x8 SafeString*", "namesAt": "0x8 ptr"}},
    # What a text shows, of a message file's label, and where the cursor goes: set() as the pages do it
    "TextTarget": {"size": 0x60, "fields": {"control": "0x58 TextAnimCtrl*"},
                   "functions": {"set": "0x3362ecc void(TextTarget* target, SafeString* file, SafeString* label)"}},
    "FocusTarget": {"size": 0x18, "fields": {"page": "0x0 Page*", "control": "0x8 Control*", "player": "0x10 u32"},
                    "functions": {"set": "0x31017e0 void(FocusTarget* target)"}},
    "StorageSeq": {"fields": {"categoryArrows": "0xaa8f8 KeyHandler*[2]", "changesWall": "0xaa9e0 bit12"}},
    "PocketMode": {"enum": "s32", "values": {"use": 0, "select": 1, "store": 9}},
    "BtnPartsCtrl": {"fields": {"keyHold": "0x240 KeyHold*"}},
    "KeyHold": {"fields": {"frames": "0x50 u32"}},
    # On its control events (eventDelegate: 0x2fbeef0), a "Decide" plays decideEvents[decideEvent], of the page's XLink
    # events, or with -1 the event's own
    "AppUniteBtnCtrl": {"fields": {"dragStarts": "0x312 bool", "decideEvents": "0x350 Buffer<XLinkEvent*>",
                                   "decideEvent": "0x360 s32", "eventDelegate": "0x368 Delegate",
                                   "unk350": None, "ptr358": None, "index360": None, "delegate368": None},
                        "methods": {"onKey": "0x2fc0a44 void(KeyEventKind kind, void* event)"}},
    "KeyEventKind": {"enum": "s32", "values": {"trigger": 0, "release": 1, "hold": 4}},
    "KeyGuideEntry": {"fields": {"key": "0x0 ButtonId"}},
    "UniteBtnCtrl": {"fields": {"dispValid": "0x2c3 bit0"}},
    "CommandBuilder": {"base": "Delegate", "size": 0x20, "virtuals": {"build": "0x0 void(CommandList* list)", "canBuild": "0x8 bool()"}},
    "CommandList": {"size": 0x208, "vtable": 0x49c7208,
                    "fields": {"bank": "0x8 SafeString", "count": "0x44 s32", "rows": "0x48 Command[7]",
                               "callbacks": "0x128 CommandCallback[7]"}},
    "Command": {"size": 0x20, "fields": {"bank": "0x0 cstr", "label": "0x8 cstr", "command": "0x10 s32"}},
    "CommandCallback": {"size": 0x20, "vtable": 0x49c7230},
    "CommandSelectSeq": {"fields": {"builder": "0x218 CommandBuilder"}, "methods": {"open": "0x2cb1b64 void(void* from)"}},
    "LostListSeq": {"fields": {"itemName": "0x220 SequenceBase*"}},
    "TextRevealer": {"fields": {"done": "0x204 bool", "fast": "0x205 bool", "rate": "0x214 f32", "fastRate": "0x218 f32"}},
    "MessageText": {"vtable": 0x493e410,
                    "fields": {"revealer": "0x1488 TextRevealer", "revealer2": "0x1af8 TextRevealer", "rate": "0x219c f32",
                               "fastRate": "0x21a0 f32", "message": "0x208 TalkMessage*", "progress": "0x21ac TextProgress", "fast": "0x21b4 bool"},
                    "virtuals": {"start": "0x18 void()", "update": "0x28 bool()"}},
    "PlayerInput": {"fields": {"held": "0x8 PlayerActions", "pressed": "0x10 PlayerActions", "player": "0x48 PlayerActor*"},
                    "methods": {"update": "0x2461f30 u64(void* request)"}},
    "PickUpRequests": {"methods": {"reserve": "0x21baf28 bool(void* request, SaveItemName* source, SaveItemName* result, "
                                              "vec3* position, u8* flags)"}},
    "SaveItemName": {"methods": {"init": "0x267d4ac void()", "resolvedId": "0x267d6c4 u32()", "variantIndex": "0x1a00960 u32()", "madeBy": "0x251eff4 u32()"}},
    # put: all of a stack or nothing, as the game's events do: mark and source are 1 and nil
    "Pockets": {"functions": {"put": "0x25738b0 bool(PlayerIndex* player, SaveItemName* item, u32 mark, void* source)",
                              "isFullFor": "0x24579bc bool(PlayerIndex* player, SaveItemName* item, ItemCount* count)",
                              "caught": "0x24580c0 SaveItemName*(PlayerIndex* player)",  # not in them yet
                              "capacity": "0x2572e00 s32(PlayerIndex* player)", "item": "0x2577ea0 SaveItemName*(PlayerIndex* player, u32 slot)",
                              "hasRoom": "0x2572fb0 bool(PlayerIndex* player)",
                              "isEquipped": "0x256a0c0 bool(PlayerIndex* player, SaveItemName* item, s32 slot)"}},
    "ActorMgr": {"instance": 0x4b93e08, "size": 0x7a8, "fields": {"actors": "0x1c0 ActorTable*"}},
    "ActorTable": {"fields": {"capacity": "0x0 u32", "actors": "0x8 ActorBase**", "free": "0x10 u32", "last": "0x18 ptr",
                              "serial": "0x24 u32"}},
    "ActorBase": {"fields": {"look": "0x60 ActorLook*", "body": "0x68 ActorBody*", "states": "0x70 ActorStateMachine*",
                             "modelLoader": "0x78 ActorModelResLoader*", "xlink": "0x80 ActorXLink*", "family": "0x88 ActorFamily*",
                             "eventFlow": "0x98 ActorEventFlowReceptor*", "spawnPosition": "0x160 vec3", "parent": "0x158 u32", "profile": "0x15c u32", "name": "0x188 FixedSafeString<128>",
                             "handle": "0x230 u32", "heap": "0x240 void*", "dead": "0x248 bit1",
                             "children": "0xa8 OffsetList<ActorBase>"}},  # its parts and modes (0x5f9fc0)
    "ActorStateMachine": {"fields": {"stateMachine": "0x278 StateMachine"}},
    # What requestAction gives a state to do
    "PlayerRequest": {"size": 0x80, "fields": {"common": "0x0 u8[32]", "item": "0x20 SaveItemName", "slot": "0x29 s8",
                                               "shortcut": "0x2a bool", "animated": "0x2e bool"}},
    "ActorBody": {"fields": {"position": "0x278 vec3"}},
    "PlayerActor": {
        "fields": {"controlledBy": "0x178 u32",
                   "craftPresses": "0xc08 s32", "cookPresses": "0xdb8 s32", "heldActions": "0xec8 PlayerActions",
                   "pressedActions": "0xed0 PlayerActions", "stick": "0xeec vec2", "stickEnabled": "0x12f8 bool",
                   "actFrames": "0x13d8 u32", "inputLocked": "0x17ac bool", "speed": "0x1820 f32",
                   "targetSpeed": "0x1844 f32", "cookRate": "0x1920 f32", "craftRate": "0x1928 f32",
                   "stateFrames": "0x1c04 u32", "index": "0x1ee8 u8",
                   "messageStarted": "0x17cc bit11", "inTournament": "0x17d0 bit27", "caughtItem": "0x1902 SaveItemName",
                   "netIconShown": "0xaf5 bool",
                   "hopFrames": "0x6a0 u16", "toolBlocked": "0x2264 bool", "look": "0x60 HumanActorLook*", "request": "0x18e0 PlayerRequest"},
        "methods": {"chooseAction": "0x2222950 bool()", "isCatchMessageReady": "0x23bc518 bool()", "heldTool": "0x15f5c40 ToolKind()",
                    # As A does them, where they work; `probe`: only asks. tryHop also is what pushing the stick does
                    "showDug": "0x23bfe84 void(DigRequest* request)", "pocketDug": "0x23bfb68 void(DigRequest* request)",
                    "tryHop": "0x230b8d0 HopResult(bool probe, bool pushing)", "tryVault": "0x239a340 bool(bool probe)",
                    "prepareVault": "0x239aff4 bool(vec3* position, bool probe)",  # once it has found where to
                    "requestAction": "0x2272704 bool(PlayerActorState state, PlayerRequest* request)",
                    "tryLadder": "0x2396154 bool(bool probe)", "tryPlacedLadder": "0x22d9bd8 bool(bool probe)",
                    "touches": "0x15f3040 bool(ContactRequest* request)", "showToolError": "0x23480f0 void(void* message)",
                    "tryPickUp": "0x2326e2c bool(u8 probe, SaveItemName* item, vec3* position, u32 flags)",
                    "pickUpFurniture": "0x23282d0 bool(void* candidate, SaveItemName* item, vec3* position, u32 flags)",
                    "swimDrift": "0x2364b10 u32(f32* params)", "swimStroke": "0x2365878 u32(f32* params)"}},
}

# What makes a state machine that is not its object's own -> its class
STATES = {0x2287054: "PlayerActor"}
ACTOR_MACHINE = 0x278  # in ActorBase.states
CREATE_PAGE, INIT_STATES = 0xc8, 0x1e0  # a sequence's virtuals

# Read in main's code too
SYMBOLS = {"sead::SafeStringBase<char16>::vtable": 0x47fc768, "itemNameLoader": 0x4b894d0, "stageName": 0x54cdaf8,
           "EventParam::integer": 0x4833bc8, "EventParam::flag": 0x4833b28, "EventParam::number": 0x4833d60,
           "EventParam::text": 0x4833af8,
           "Eui::heapScopes": 0x59eff78}  # the heap ui2d allocates from is its latest's (0x3ba088c)

# For editors. No generic types: the checker gives up on one of every class
ARRAY = "{ _address: number, [number]: %s }"
POINTERS = ("{ _address: number, size: number, capacity: number, [number]: any, values: (self: any) -> { T }, "
            "swap: (self: any, values: { T }) -> (), restore: (self: any) -> () }")
CONTAINERS = {"PtrArray": POINTERS, "ObjArray": POINTERS, "Buffer": "{ _address: number, size: number, [number]: T }",
              "OffsetList": "{ _address: number, count: number, offset: number, items: (self: any) -> { T } }"}

# What games/acnh/acnh.luau adds
LUA = {
    "SafeString": {"text": "(self) -> string"},
    "Name": {"text": "(self) -> string"},
    "Table": {"rowCount": "(self) -> number"},
    "InputRoot": {"isBlocked": "(self) -> boolean"},
    "PartsCtrl": {"find": "(self, name: string) -> Pane?"},
    "Pane": {"moveTo": "(self, x: number, y: number) -> ()", "resize": "(self, scale: number) -> ()",
             "tint": "(self, red: number, green: number, blue: number) -> boolean",
             "show": "(self, texture: TextureInfo) -> boolean"},
    "TalkMessage": {"id": "(self) -> string", "speakerActor": "(self) -> ActorBase?"},
    "Delegate": {"calls": "(self, method: any) -> boolean"},
    "SaveItemName": {"isEmpty": "(self) -> boolean", "accessor": "(self) -> ItemAccessor", "row": "(self) -> any",
                     "name": "(self) -> string", "kind": "(self) -> string?", "recipe": "(self) -> number?", "inCatalog": "(self) -> boolean",
                     "icon": "(self) -> string?", "picture": "(self) -> string"},
    "SavePlayerOther": {"hasCataloged": "(self, item: SaveItemName, variant: boolean?) -> boolean",
                        "hasLearned": "(self, recipe: number) -> boolean"},
    "EventFlowAction": {"get": "(self, name: string) -> any", "set": "(self, name: string, value: any) -> ()"},
    "EventFlowQuery": {"get": "(self, name: string) -> any", "set": "(self, name: string, value: any) -> ()"},
    "TextForm": {"append": "(self, text: string) -> boolean"},
    "WideBuffer": {"append": "(self, text: string) -> boolean"},
    "CommandSelectSeq": {"commands": "(self) -> { Command }", "owner": "(self) -> any"},
    "Command": {"name": "(self) -> string?"},
    "FixedSafeString<64>": {"set": "(self, text: string) -> ()"},
    "SequenceBase": {"hasRequest": "(self) -> boolean", "requestState": "(self, state: string) -> boolean"},
    "SavePlayerItemBaggage": {"items": "(self) -> { SaveItemName }"},
    "PlayerActor": {"isLocal": "(self) -> boolean", "hold": "(self, slot: number?, animated: boolean?) -> boolean"},
    "SaveIoNode": {"payload": "(self, class: string) -> any"},
    "BtnPartsCtrl": {"link": '(self, direction: "up" | "down" | "left" | "right", target: any, line: number?, last: boolean?) -> ()'},
}


class Struct:
    def __init__(self, name, fields, packed=0, align=1):
        self.name, self.rust_fields, self.packed, self.align = name, fields, packed, align
        self.size = None
        self.base, self.fields = None, {}  # name -> (offset, type)
        self.methods, self.functions, self.virtuals = {}, {}, {}
        self.vtable = self.rtti = None
        self.actor = None  # where its vtable has checkDerivedRuntimeTypeInfo
        self.states, self.machine = {}, None  # index -> (name, its functions); the field that has the machine


def read_sources():
    for folder, _, files in os.walk(SOURCES):
        for file in sorted(files):
            path = os.path.join(folder, file).replace("\\", "/")
            text = re.sub(r"(?<!:)//[^\n]*", "", open(path, encoding="utf-8").read())
            yield path[len(SOURCES) + 1:], text


def split(text):
    """By the commas outside brackets."""
    out, depth, start = [], 0, 0
    for i, ch in enumerate(text):
        depth += (ch in "([{<") - (ch in ")]}" or (ch == ">" and text[i - 1] != "-"))
        if ch == "," and depth == 0:
            out.append(text[start:i])
            start = i + 1
    return [part.strip() for part in out + [text[start:]] if part.strip()]


def camel(name):
    head, *rest = name.strip("_").split("_")
    return head + "".join(part[:1].upper() + part[1:] for part in rest)


def short(name):
    return re.sub(r"^sead::BitFlag(\d+)$", r"u\1", name).removeprefix("::").removeprefix("Game::").replace("::", "_")


class Generator:
    def __init__(self):
        offsets = tomllib.load(open(f"{NOOKKIT}/offsets/{VERSION}.toml", "rb"))
        self.symbols = {**offsets["fn"], **offsets["vtable"], **offsets["data"], **SYMBOLS}
        self.instances = {name.split("::")[-2]: at for name, at in offsets["data"].items() if name.endswith("::sInstance")}
        self.structs, self.constants, self.traits, self.enums = {}, {}, {}, {}
        self.item_types = {}  # (struct, list field) -> item
        self.save = {short(name): t for name, t in tomllib.load(open(f"{NOOKKIT}/data/save-{VERSION}.toml", "rb")).items()}
        self.sources = list(read_sources())
        for path, text in self.sources:
            # Lp::UI and game::UI both have a PageBase
            self.path, self.rename = path, {"PageBase": "LpPageBase", "VftPageBase": "LpVftPageBase"} if path.startswith("lp/") else {}
            self.parse(text)
        for struct in list(self.structs.values()):
            self.lay_out(struct)
        for path, text in self.sources:
            self.path, self.rename = path, {"PageBase": "LpPageBase", "VftPageBase": "LpVftPageBase"} if path.startswith("lp/") else {}
            self.functions(text)
            self.check(text)

    def name(self, name):
        return self.rename.get(name, name)

    def number(self, text):
        text = text.strip()
        minus = re.match(r"(\w+) - core::mem::size_of::<(\w+)>\(\)$", text)
        if minus:
            return self.number(minus[1]) - self.type(minus[2])[1]
        return int(text, 0) if text[0].isdigit() else self.constants[text]

    # ---- crates/nookkit-types --------------------------------------------------------------------------------------

    def parse(self, text):
        for name, value in re.findall(r"const (\w+): \w+ = (0x[0-9a-f]+|\d+);", text):
            self.constants[name] = self.constants["Self::" + name] = int(value, 0)
        for repr_, name, body in re.findall(r"#\[repr\((i32|u32)\)\][^{]*?pub enum (\w+) \{(.*?)\n\}", text, re.S):
            values = {camel(n[0].lower() + n[1:]): int(v) for n, v in re.findall(r"(\w+) = (-?\d+),", body)}
            self.enums[name] = (PRIMITIVES[repr_][0], values)
            if "const COUNT" in text:
                self.constants[name + "::COUNT"] = self.constants["Self::COUNT"]
        for repr_, name, params, body in re.findall(r"#\[repr\(C(?:, )?([^)]*\)?)\)\]\s*(?:#\[[^\]]*\]\s*)*(?:pub )?struct (\w+)(<[^>]*>)? \{(.*?)\n\}", text, re.S):
            if not re.search(r"pub struct " + name + r"\b", text):
                continue
            packed = re.search(r"packed\((\d+)\)", repr_)
            align = re.search(r"align\((\d+)\)", repr_)
            fields = [re.match(r"(?:#\[[^\]]*\]\s*)*(?:pub )?(\w+): (.*)", f, re.S).groups() for f in split(body)]
            key = self.name(name)
            assert key not in self.structs, key
            self.structs[key] = Struct(key, [(n, re.sub(r"\s+", " ", t)) for n, t in fields],
                                       int(packed[1]) if packed else 0, int(align[1]) if align else 1)
            self.structs[key].rename = self.rename
            self.structs[key].params = re.findall(r"const (\w+)|(?<!')\b([A-Z])\b", params or "")
        for name, parent, body in re.findall(r"pub unsafe trait (Vft\w+)(?:: (\w+))? \{(.*?)\n\}", text, re.S):
            methods = re.findall(r"((?:#\[[^\]]*\]\s*)*)unsafe fn (\w+)\((.*?)\)(?: -> ([^;]+))?;", body, re.S)
            self.traits[self.name(name)] = (parent and self.name(parent), methods, self.rename)
        for body in re.findall(r"impl(?:<[^>]*>)? \w+ \{.*?\n\}", text, re.S):
            owner = re.match(r"impl(?:<[^>]*>)? (\w+)", body)[1]
            for item, field in re.findall(r"impl Iterator<Item = \*mut (\w+)> \+ '_ \{\s*unsafe \{ self\.(\w+)\.iter\(\) \}", body):
                self.item_types[self.name(owner), field] = self.name(item)

    def type(self, text, params=(), name_only=False):
        """(struct.luau's type, size, alignment) of a Rust type."""
        text = re.sub(r"<'\w+>", "", text.strip())
        if text in params:
            return "T", None, None
        if text in PRIMITIVES:
            name, size = PRIMITIVES[text]
            return name, size, size
        if text.startswith("unsafe extern"):
            return "void*", 8, 8
        if text in self.enums:
            return text, 4, 4
        pointer = re.match(r"\*(?:mut|const) (.*)", text)
        if pointer:
            target = pointer[1].strip()
            if target == "c_char":
                return "cstr", 8, 8
            inner = re.sub(r"<.*", "", target)
            if inner.endswith("Layout"):
                return "ptr", 8, 8
            if (inner in OPAQUE) or (inner == "Self"):
                return "void*" if inner != "Self" else "Delegate*", 8, 8
            return self.type(target, params, True)[0] + "*", 8, 8
        array = re.match(r"\[(.*); ([^;\]]+)\]$", text)
        if array:
            item, size, align = self.type(array[1], params, name_only)
            count = self.number(array[2])
            return f"{item}[{count}]", size and size * count, align
        if text.startswith("PhantomData"):
            return None, 0, 1
        generic = re.match(r"(\w+)<(.*)>$", text)
        if generic and generic[2].isdigit():
            return self.instance(generic[1], int(generic[2]))
        if generic:
            struct = self.structs[generic[1]]
            argument = "void" if generic[2] == "c_void" else self.type(generic[2], params, True)[0]
            if name_only:
                return f"{generic[1]}<{argument}>", None, None
            self.lay_out(struct)
            return f"{generic[1]}<{argument}>", struct.size, struct.alignment
        if text in OPAQUE:
            return "void", 0, 1
        name = self.name(text)
        if name in self.save:
            return name, self.save[name]["size"], self.save[name]["align"]
        struct = self.structs[name]
        if name == "OffsetList":
            name = "OffsetList<void>"
        if name_only:
            return name, None, None
        self.lay_out(struct)
        return name, struct.size, struct.alignment

    def instance(self, name, count):
        """A struct with a constant parameter: one class per value."""
        key = f"{name}<{count}>"
        if key not in self.structs:
            template = self.structs[name]
            fields = [(n, re.sub(r"\bN\b", str(count), t)) for n, t in template.rust_fields]
            struct = self.structs[key] = Struct(key, fields, template.packed, template.align)
            struct.rename, struct.params = template.rename, []
            self.lay_out(struct)
            struct.base = "SafeString" if name == "FixedSafeString" else None
        return key, self.structs[key].size, self.structs[key].alignment

    def lay_out(self, struct):
        if struct.size is not None:
            return
        struct.size = 0
        if any(constant for constant, _ in struct.params):  # only its instances have one
            return
        params = [p for _, p in struct.params if p]
        outer, self.rename = self.rename, struct.rename
        at, alignment = 0, struct.align
        for name, text in struct.rust_fields:
            kind, size, align = self.type(text, params)
            if kind is None:
                continue
            align = min(align, struct.packed) if struct.packed else align
            at = (at + align - 1) // align * align
            alignment = max(alignment, align)
            struct.offsets = getattr(struct, "offsets", {})
            struct.offsets[name] = at
            if (struct.name, name) in self.item_types:
                kind = f"OffsetList<{self.item_types[struct.name, name]}>"
            if name == "base":
                struct.base = kind
            elif not name.startswith("_"):
                struct.fields[camel(name)] = (at, kind)
            at += size
        struct.alignment = alignment
        struct.size = (at + alignment - 1) // alignment * alignment
        self.rename = outer

    def check(self, text):
        """The asserts beside the structs."""
        for name, field, at in re.findall(r"offset_of!\((\w+)(?:<[^>]*>)?, (\w+)\) == (0x[0-9a-f]+|\d+)", text):
            struct = self.structs[self.name(name)]
            assert struct.offsets[field] == int(at, 0), (name, field, struct.offsets[field], at)
        for name, size in re.findall(r"size_of::<(\w+)(?:<[^>]*>)?>\(\) == (0x[0-9a-f]+|\d+)", text):
            struct = self.structs[self.name(name)]
            if struct.size:
                assert struct.size == int(size, 0), (name, struct.size, size)
        for name, count in re.findall(r"(Vft\w+)Layout::SLOT_COUNT == (\d+)", text):
            assert len(self.slots(self.name(name))[0]) == int(count), name

    def signature(self, args, result):
        kinds = []
        for arg in split(args):
            if re.match(r"&(mut )?self|this:", arg):
                continue
            name, kind = re.match(r"(\w+): (.*)", arg, re.S).groups()
            kind = self.type(kind, (), True)[0]
            kinds.append(f"{kind} {camel(name)}")
        kind = self.type(result, (), True)[0] if result else "void"
        return f"{kind}({', '.join(kinds)})"

    def slots(self, trait):
        """(the traits's virtuals from the first, the index of the next)"""
        parent, methods, rename = self.traits[trait]
        out = list(self.slots(parent)[0]) if parent else []
        at = len(out)
        for attributes, name, args, result in methods:
            offset = re.search(r"offset = (0x[0-9a-f]+)", attributes)
            at = int(offset[1], 0) // 8 if offset else at
            out += [None] * (at - len(out))
            outer, self.rename = self.rename, rename
            out.append((trait, name, self.signature(args, result)))
            self.rename = outer
            at += 1
        return out, at

    def functions(self, text):
        for name, base in re.findall(r"derive_base!\((\w+) => (\w+)\)", text):
            assert self.structs[self.name(name)].base == self.name(base)
        for name, symbol in re.findall(r"impl Class for (\w+) \{\s*const RUNTIME_TYPE_INFO: Fn = sym::([\w:]+)\.erase", text):
            self.structs[self.name(name)].rtti = self.symbols[symbol]
        for trait, name in re.findall(r"unsafe impl (Vft\w+) for (\w+)", text):
            trait, struct = self.name(trait), self.structs[self.name(name)]
            for index, slot in enumerate(self.slots(trait)[0]):
                if slot and not slot[1].startswith("destructor"):
                    struct.virtuals[camel(slot[1])] = f"{index * 8:#x} {slot[2]}"
        for block in re.findall(r"native! \{(.*?)\n\}", text, re.S):
            owner = re.search(r"impl (\w+) \{", block)
            for name, args, result, symbol in re.findall(r"unsafe fn (\w+)\((.*?)\)(?: -> ([^=]+?))?\s*= sym::([\w:]+);", block, re.S):
                name = camel(re.sub(r"_native$", "", name))
                function = f"{self.symbols[symbol]:#x} {self.signature(args, result.strip())}"
                if owner:
                    self.structs[self.name(owner[1])].methods[name] = function
                elif "::" in symbol:
                    key = symbol.split("::")[-2]
                    if key not in self.structs:
                        self.structs[key] = Struct(key, [])
                    self.structs[key].functions[name] = function

    # ---- the rest --------------------------------------------------------------------------------------------------

    def add_save(self):
        for name, t in self.save.items():
            if name in PRIMITIVES or re.match(r"[us]\d+$|char16$", name):
                continue
            assert name not in self.structs, name
            struct = self.structs[name] = Struct(name, [])
            struct.size = t["size"]
            for field, text in t.get("field", {}).items():
                offset, kind, *counts = text.split()
                kind = short(kind)
                for count in reversed([c for n in counts for c in n.split("x")]):  # ours read from the innermost
                    kind += f"[{int(count, 0)}]"
                struct.fields[field] = (int(offset, 0), kind)

    def add_harvest(self):
        infos, returned, module = harvest_classes.main()
        main = harvest_states.Main(module)
        self.slot = lambda vtable, function: next(o for o in range(0, 0x80, 8) if main.slots.get(vtable + o) == function)
        named = sorted((v[:4] for v in infos.values() if v[2] and not v[4]), key=lambda v: v[0])
        seen, names = {}, {}
        for vtable, get, name, chain in named:  # Lp's come last
            if name in seen:
                assert name not in ("ViewPage",) and "Lp" + name not in seen, name
                name = "Lp" + name
            seen[name] = names[chain[0]] = name
        ours = {returned(s.rtti): s.name for s in self.structs.values() if s.rtti}
        assert None not in ours
        for info, name in ours.items():
            assert names.get(info, name) == name, (name, names.get(info))
        names = {**names, **ours}

        for vtable, get, _, chain in named:
            name = names[chain[0]]
            ancestors = [names[a] for a in chain[1:] if a in names]
            if name not in self.structs:
                self.structs[name] = Struct(name, [])
                self.structs[name].base = ancestors[0] if ancestors else None
            struct = self.structs[name]
            struct.vtable, struct.rtti = vtable, get
        for struct in self.structs.values():  # the bases are main's
            info = struct.rtti and infos.get(returned(struct.rtti))
            if info and struct.base in ours.values():
                assert struct.base in [names.get(a) for a in info[3][1:]], (struct.name, struct.base)

        self.add_actors(infos, names)
        self.add_sequences(infos, names, main)
        self.add_states(infos, names, main)
        self.pages = {}
        for line in open(f"{NOOKKIT}/data/pages-{VERSION}.tsv"):
            if line[0] != "#":
                name, layout, vtable = line.split()
                assert self.structs[name].vtable == int(vtable, 16) - 0x7100000000, name
                self.pages[name] = layout

    def add_actors(self, infos, names):
        """A name that several have is of the one the others may derive from, if any."""
        actors = {}
        for v in infos.values():
            if v[4]:
                actors.setdefault(v[2], []).append(v)
        for name, same in sorted(actors.items()):
            if name in self.structs or name == "Self":
                continue
            same.sort(key=lambda v: len(v[3]))
            if len(same) == 1 or len(same[0][3]) < len(same[1][3]):
                struct = self.structs[name] = Struct(name, [])
                struct.vtable, struct.rtti, _, chain, struct.size = same[0]
                struct.actor = self.slot(struct.vtable, struct.rtti) - 8
                names[chain[0]] = name
        for info, name in names.items():
            if self.structs[name].actor:
                self.structs[name].base = next((names[a] for a in infos[info][3][1:] if a in names), None)

    def add_sequences(self, infos, names, main):
        """Named after their page, unless another has the same."""
        at = {v[0]: v for v in infos.values()}
        of_vtable = {vtable: names[v[3][0]] for vtable, v in at.items() if v[3][0] in names}
        base = next(info for info, name in names.items() if name == "SequenceBase")
        found = {}
        for vtable, (_, get, _, chain, _) in sorted(at.items()):
            create = main.slots.get(vtable + CREATE_PAGE)
            if base in chain[1:] and create:
                pages = {o: of_vtable.get(v, "ViewPage") for o, v in harvest_states.pages(main, create).items()}
                kinds = sorted({p.removesuffix("Page") for p in pages.values()} - {"View"}, key=len)
                name = names.get(chain[0])
                if name or (kinds and all(k.startswith(kinds[0]) for k in kinds)):
                    found.setdefault(name or kinds[0] + "Seq", []).append((vtable, get, chain, pages))
        for name, [(vtable, get, chain, pages), *others] in found.items():
            if others:
                continue
            struct = self.structs.setdefault(name, Struct(name, []))
            struct.vtable, struct.rtti = vtable, get
            names[chain[0]] = name
            for at, page in pages.items():
                field = "page" if len(pages) == 1 or page == name.removesuffix("Seq") + "Page" else page[0].lower() + page[1:]
                if page != "ViewPage" or len(pages) == 1:
                    old = next((f for f, (o, _) in struct.fields.items() if o == at), field)
                    struct.fields[old] = (at, page + "*")
        for info, name in names.items():
            struct = self.structs[name]
            if struct.vtable and not struct.base and info in infos:
                struct.base = next((names[a] for a in infos[info][3][1:] if a in names), None)

    def add_states(self, infos, names, main):
        owners = {v[0]: names[v[3][0]] for v in infos.values() if v[3][0] in names}
        vtables = sorted(v[0] for v in infos.values())
        uses = {}  # function -> (vtable, offset) it is at
        for slot, function in main.slots.items():
            k = bisect.bisect_right(vtables, slot) - 1
            if k >= 0 and slot - vtables[k] < 0x400:
                uses.setdefault(function, []).append((vtables[k], slot - vtables[k]))

        def add(struct, rows):
            for index, (name, owner, functions) in rows.items():
                name = re.sub(r"^c(?=[A-Z])", "", name.rsplit("::", 1)[-1])
                if owner == harvest_states.THIS and index not in struct.states:
                    struct.states[index] = (name[0].lower() + name[1:], [
                        "" if not (pointer or adjustment) else f"v{pointer:x}" if adjustment else f"{pointer:x}"
                        for pointer, adjustment in functions])

        def has(struct, field):
            while struct:
                if field in struct.fields:
                    return struct.fields[field][0]
                struct = self.structs.get(struct.base)

        for start, (vtable, made) in harvest_states.machines(main).items():
            for machine, rows in made:
                if start in STATES:
                    self.structs[STATES[start]].machine = "states"
                    add(self.structs[STATES[start]], rows)
                for owner, slot in {(vtable, 0)} | set(uses.get(start, [])):
                    struct = self.structs.get(owners.get(owner))
                    if not struct or struct.name == "StateMachine":
                        continue
                    if machine == harvest_states.ARGUMENT and slot == INIT_STATES:
                        add(struct, rows)
                    elif machine == ACTOR_MACHINE and struct.actor:
                        struct.machine = "states"
                        add(struct, rows)
                    elif harvest_states.THIS <= machine < harvest_states.ARGUMENT:
                        offset = has(struct, "stateMachine")
                        if offset is None:
                            offset = machine - harvest_states.THIS
                            struct.fields["stateMachine"] = (offset, "StateMachine")
                        if offset == machine - harvest_states.THIS:
                            add(struct, rows)

    def derives(self, struct, base):
        while struct and struct is not base:
            struct = self.structs.get(struct.base)
        return struct is base

    def set_virtual(self, struct, name, text):
        """Also where a class of it has it again."""
        for other in self.structs.values():
            if other is struct or (name in other.virtuals and self.derives(other, struct)):
                other.virtuals[name] = text

    def finish(self):
        for name, found in FOUND.items():
            if "enum" in found:
                self.enums[name] = (found["enum"], found["values"])
                continue
            if isinstance(found["fields"] if "fields" in found else None, str):
                found["fields"] = {n: f"0x0 bit{v}" for n, v in self.enums[found["fields"]][1].items() if v >= 0}
            struct = self.structs.setdefault(name, Struct(name, []))
            struct.base = found.get("base", struct.base)
            struct.size = found.get("size", struct.size)
            struct.vtable = found.get("vtable", struct.vtable)
            struct.states = found.get("states", struct.states)
            for field, text in found.get("fields", {}).items():
                if text is None:  # one read from the Rust that is something else
                    del struct.fields[field]
                    continue
                offset, kind = text.split(" ", 1)
                struct.fields[field] = (int(offset, 0), kind)
            for kind in ("methods", "functions"):
                getattr(struct, kind).update(found.get(kind, {}))
            for virtual, text in found.get("virtuals", {}).items():
                self.set_virtual(struct, virtual, text)
            if "instance" in found:
                self.instances[name] = found["instance"]
        for struct in self.structs.values():  # a save class of nothing but bits
            for field, (offset, kind) in struct.fields.items():
                flags = self.structs.get(kind)
                if flags and re.search(r"_\w*Flag$", kind) and not flags.fields:
                    struct.fields[field] = (offset, f"bit[{flags.size * 8}]")
        for name in [n for n, s in self.structs.items() if re.search(r"^Save\w*_\w*Flag$", n) and not s.fields]:
            del self.structs[name]
        for owner, methods in MORE.items():
            for name, (symbol, signature) in methods.items():
                self.structs[owner].methods[name] = f"{self.symbols[symbol]:#x} {signature}"
        for name in self.instances:
            if name not in self.structs:
                self.structs[name] = Struct(name, [])
        for name in [n for n, s in self.structs.items() if hasattr(s, "params") and any(c for c, _ in s.params)]:
            del self.structs[name]
        for struct in self.structs.values():
            for name in list(struct.virtuals):
                # its own field, or one it has from a base
                at = struct
                while at and name not in at.fields and name not in at.methods:
                    at = self.structs.get(at.base)
                if at:
                    struct.virtuals["get" + name[0].upper() + name[1:]] = struct.virtuals.pop(name)
        for struct in self.structs.values():  # what a base has already
            at = self.structs.get(struct.base)
            while at:
                for name, text in at.virtuals.items():
                    if struct.virtuals.get(name) == text:
                        del struct.virtuals[name]
                at = self.structs.get(at.base)

    def generic(self, struct):
        return struct.name + ("<T>" if getattr(struct, "params", None) or struct.name == "OffsetList" else "")

    def runtime(self):
        out = ["-- Generated by modkit/tools/gen_types.py: do not edit", "return {", "classes = {"]
        for struct in sorted(self.structs.values(), key=lambda s: s.name):
            parts = []
            if struct.base:
                parts.append(f'base="{struct.base}"')
            if struct.size:
                parts.append(f"size={struct.size:#x}")
            for key in ("vtable", "rtti"):
                if getattr(struct, key):
                    parts.append(f"{key}={getattr(struct, key):#x}")
            if struct.fields:
                parts.append("fields={" + ",".join(f'{n}="{at:#x} {kind}"' for n, (at, kind) in struct.fields.items()) + "}")
            for key in ("methods", "functions", "virtuals"):
                if getattr(struct, key):
                    parts.append(key + "={" + ",".join(f'{n}="{t}"' for n, t in getattr(struct, key).items()) + "}")
            if struct.actor and not struct.base:
                parts.append(f"typeInfo={struct.actor:#x}")
            if struct.machine:
                parts.append(f'machine="{struct.machine}"')
            if struct.states:
                parts.append('states="' + ";".join(f"{k} {n} {','.join(f)}" for k, (n, f) in sorted(struct.states.items())) + '"')
            out.append(f'["{self.generic(struct)}"]={{{",".join(parts)}}},')
        for name, (kind, values) in sorted(self.enums.items()):
            out.append(f'["{name}"]={{enum="{kind}",values={{{",".join(f'["{n}"]={v}' for n, v in values.items())}}}}},')
        out.append("},\ninstances = {" + ",".join(f"{n}={at:#x}" for n, at in sorted(self.instances.items())) + "},")
        out.append("symbols = {")
        out += [f'["{n}"]={at:#x},' for n, at in sorted(self.symbols.items())]
        out.append("},")
        out.append(f"events = [[\n\n{open(EVENTS).read()}]],\n}}")
        return "\n".join(out) + "\n"

    # ---- editors ---------------------------------------------------------------------------------------------------

    def editor_type(self, kind):
        if kind.endswith("*"):
            target = kind[:-1]
            if target == "void":
                return "Address?"
            inner = self.editor_type(target)
            return f"{inner}?" if self.is_class(target) else ARRAY % inner + "?"
        array = re.match(r"(.*)\[\d+\]$", kind)
        if array:
            return "string" if array[1] == "char16" else ARRAY % self.editor_type(array[1])
        if kind in EDITOR:
            return EDITOR[kind]
        if re.match(r"bit\d*$", kind):
            return "boolean"
        if kind in self.enums or kind.endswith("State") and kind not in self.structs:
            return kind
        generic = re.match(r"(\w+)<(.*)>$", kind)
        if generic and not generic[2].isdigit():
            return CONTAINERS[generic[1]].replace("T", self.editor_type(generic[2]))
        return "number" if not self.is_class(kind) else self.identifier(kind)

    def identifier(self, name):
        return re.sub(r"<(\d+)>", r"\1", name)

    def is_class(self, kind):
        return re.sub(r"<\D.*", "", kind) in self.structs

    def editor_function(self, text, this, hookable):
        result, args = re.match(r"\S+ (.*?)\((.*)\)$", text).groups()
        kinds = [this if hookable else "any"] if this else []
        views = list(kinds)  # what a hook gets
        for arg in split(args):
            kind = arg.rsplit(" ", 1)[0]
            kinds.append("SafeString | string" if kind == "SafeString*" else "vector | Pointer" if re.match(r"vec\d\*$", kind) else "Pointer" if kind.endswith("*") else self.editor_type(kind))
            views.append(self.editor_type(kind).removesuffix("?") if kind.endswith("*") else kinds[-1])  # nil is rare
        result = "" if result == "void" else self.editor_type(result)
        args, seen = ", ".join(kinds), ", ".join(views)
        function = f"({args}) -> {result or '()'}"
        if not hookable:
            return function
        return (f"({function}) & {{ address: (self: any) -> number, before: (self: any, f: ({seen}) -> ...any) -> (), "
                f"after: (self: any, f: ({', '.join(views + [result] * bool(result))}) -> ...any) -> (), "
                f"during: (self: any, scope: any, f: ({seen}) -> ...any) -> (), "
                f"replace: (self: any, f: ({', '.join(['original: ' + function] + views)}) -> ...any) -> () }}")

    def editor_functions(self, struct, this, hookable):
        """Its own and its bases'."""
        out = self.editor_functions(self.structs[struct.base], this, hookable) if struct.base and not hookable else {}
        for kind in ("methods", "virtuals", "functions"):
            for name, text in getattr(struct, kind).items():
                out[name] = self.editor_function(text, None if kind == "functions" else this, hookable)
        for name, text in LUA.get(struct.name, {}).items():
            out[name] = text.replace("self", this)
        if struct.states:
            out.update(state=f"(any) -> {this}State", changeState=f"(any, {this}State) -> ()")
            for index, (name, functions) in struct.states.items() if hookable else ():
                out.update({kind + name[0].upper() + name[1:]: this + ("Exit" if kind == "exit" else "Run")
                            for kind, at in zip(("enter", "update", "exit"), functions) if at})
        if struct.name in self.instances:
            out["instance"] = f"() -> {this}?"
        return out

    def functions_of(self, struct):
        own = struct.states or struct.methods or struct.virtuals or struct.functions or struct.name in LUA or struct.name in self.instances
        return own or (struct.base and self.functions_of(self.structs[struct.base]))

    def editor_fields(self, struct):
        out = self.editor_fields(self.structs[struct.base]) if struct.base else {"_address": "number"}
        return {**out, **{name: self.editor_type(kind) for name, (_, kind) in struct.fields.items()}}

    def editor(self):
        out = ["-- Generated by modkit/tools/gen_types.py, for editors: do not edit", "--!nolint",
               'local struct = require("@struct")', "",
               "type Address = struct.Address", "type Pointer = struct.Pointer", ""]
        layouts = tomllib.load(open(f"{NOOKKIT}/data/layouts-{VERSION}.toml", "rb"))

        def pane(layout):
            control = layouts.get(layout, {}).get("control", "")
            # Seen in the game; the rest by name
            known = {"UISysScrollBtnList": "AppScrollBtnListCtrl", "UISysScrollSign": "ScrollSignCtrl",
                     "LpUniteButton": "AppUniteBtnCtrl", "FixedButton": "FixedBtnCtrl"}
            name = known.get(control, control if control in self.structs else control + "Ctrl")
            return name if name in self.structs else "PartsCtrl"

        base = self.structs["SequenceBase"]
        self.sequence = {**self.editor_functions(base, "SequenceBase", False), **self.editor_fields(base)}
        types, pages = [], []
        for name, (_, values) in sorted(self.enums.items()):
            out.append(f"export type {name} = number | " + " | ".join(f'"{n}"' for n in values))
        for struct in sorted(self.structs.values(), key=lambda s: s.name):
            if self.generic(struct).endswith("<T>"):
                continue
            name = self.identifier(struct.name)
            if struct.states:
                out.append(f"export type {name}State = number | " + " | ".join(f'"{n}"' for n, _ in struct.states.values()))
                for kind, signature in ("Run", "0 void()"), ("Exit", f"0 void({name}State next)"):
                    out.append(f"type {name}{kind} = {self.editor_function(signature, name, True)}")
            if struct.base and not (struct.states or struct.fields or struct.methods or struct.virtuals or struct.functions):
                base = self.identifier(struct.base)
                out += [f"export type {name} = {base}", f"export type {name}Functions = {base}Functions"]
            else:
                def table(members):
                    return "{ " + ", ".join(f"{k}: {v}" for k, v in members.items()) + " }"

                view = {**self.editor_functions(struct, name, False), **self.editor_fields(struct)}
                base = ""
                if struct.base == "SequenceBase":  # they are many
                    base = "SequenceBase & "
                    view = {k: v for k, v in view.items() if k not in self.sequence}
                out.append(f"export type {name} = {base}{table(view)}")
                new = {"new": f"(count: number?) -> {name}", "temp": f"(count: number?) -> {name}"} if struct.size and name not in self.save else {}
                own = table({**new, **self.editor_functions(struct, name, True)})
                out.append(f"export type {name}Functions = {self.identifier(struct.base) + 'Functions & ' if struct.base else ''}{own}")
            functions = f" & {name}Functions" if self.functions_of(struct) else ""
            if name == struct.name:
                functions = functions.replace("& ", "& types.")
                types.append(f"    {name}: ((address: any) -> types.{name}){functions},")
        for page, layout in sorted(self.pages.items()):
            panes = [f"{pane_name}: {pane(part)}" for pane_name, part in layouts.get(layout, {}).get("parts", {}).items()]
            out.append(f"export type {page}Panes = {{ {', '.join(panes)} }}")
            pages.append(f"    {page}: Page<{page}, {page}Panes>,")
        out += ["", "return nil", ""]
        # Files of their own: together they are too complex for the checker
        return "\n".join(out), "\n".join(
            ["-- Generated by modkit/tools/gen_types.py, for editors: do not edit", 'local types = require("./types")', "",
             "export type Types = {", *types, "}", "", "return nil", ""]), "\n".join(
            ["-- Generated by modkit/tools/gen_types.py, for editors: do not edit", 'local types = require("./types")',
             'local ui = require("./page")', "", "export type Pages = {",
             *(re.sub(r": Page<(\w+), (\w+)>", r": { onBuilt: (f: (page: ui.Page & { view: types.\1, panes: types.\2 }) -> ()) -> () }", p) for p in pages), "}", "", "return nil", ""])


def tables():
    """romfs' parameter tables, for editors."""
    kinds = {" u8": 1, " u16": 2, " u32": 4, " s8": 1, " s16": 2, " s32": 4, " f32": 4, ".hshCstringRef": 4}
    kinds.update({f" string{n}": n for n in range(1, 513)})
    names = {zlib.crc32((name + kind).encode()): (name, size, "string" if "string" in kind and kind[0] == " " else "number")
             for name in open(MODKIT + "/tools/bcsv_names.txt").read().split() for kind, size in kinds.items()}
    rows, out = [], []
    for path in sorted(glob.glob(sys.argv[3] + "/Bcsv/*.bcsv")):
        data = open(path, "rb").read()
        _, row_size, count, extended = struct.unpack_from("<IIHB", data)
        columns = [struct.unpack_from("<II", data, (28 if extended else 12) + k * 8) for k in range(count)]
        fields = []
        for k, (name, offset) in enumerate(columns):
            name, size, kind = names.get(name, (None, 0, None))
            if name and size <= (columns[k + 1][1] if k + 1 < count else row_size) - offset:  # else a chance hit
                fields.append(f"{name}: {kind}")
        table = os.path.basename(path)[:-5]
        rows.append(f"export type {table}Row = {{ _address: number, {', '.join(fields)} }}")
        out.append(f"    {table}: {{ _address: number, [number]: {table}Row, find: (any, column: string, value: any) -> {table}Row? }}?,")
    return "\n".join(["-- Generated by modkit/tools/gen_types.py, for editors: do not edit", "", *rows, "", "return (nil :: any) :: {", *out, "}", ""])


def editor_events():
    names = [line.split()[0] for line in open(EVENTS)]
    out = ["-- Generated by modkit/tools/gen_types.py, for editors: do not edit", 'local types = require("@self/types")', ""]
    for kind, plural in (("Action", "Actions"), ("Query", "Queries")):
        out.append(f"export type {plural} = {{")
        out += [f"    {n.removeprefix(kind)}: types.EventFlow{kind}Functions," for n in names if n.startswith(kind)]
        out += ["}", ""]
    return "\n".join(out + ["return {}", ""])


def members(text):
    """What a types-*.luau has: {"Class.member": its type}."""
    out = {}
    for line in text.splitlines():
        if found := re.match(r'\["([^"]+)"\]=\{', line):
            out[found[1]] = "a class"
            for entry in re.finditer(r'(?:\["([^"]+)"\]|(?<![\w"])(\w+))=("[^"]*"|-?\w+)', line[found.end():]):
                out[f"{found[1]}.{entry[1] or entry[2]}"] = entry[3]
    return out


def placeholder(name, value):
    """A field or virtual named by its offset (ptr10 at 0x10, vf260Retnull at 0x260): mods are told it may change."""
    offset = re.match(r'"0x([0-9a-f]{2,}) ', value)
    return bool(offset and re.search(rf"(?<![0-9]){offset[1]}(?![0-9a-f])", name.rsplit(".", 1)[-1].lower()))


def changes(old, new):
    old, new = members(old), members(new)
    return [f"{name}: {value} -> {new.get(name, 'gone')}" for name, value in old.items()
            if new.get(name) != value and not placeholder(name, value)]


def write(path, text):
    with open(os.path.join(MODKIT, path), "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


if __name__ == "__main__":
    g = Generator()
    g.add_save()
    g.add_harvest()
    g.finish()
    runtime, path = g.runtime(), f"games/acnh/types-{VERSION}.luau"
    changed = changes(open(os.path.join(MODKIT, path), encoding="utf-8").read(), runtime)
    if changed:
        print(*changed, sep="\n")
        if "--change" not in sys.argv:
            sys.exit("Nothing is written: run it with --change if mods can take these")
    write(path, runtime)
    types, classes, pages = g.editor()
    write("types/acnh/classes.luau", classes)
    write("types/acnh/types.luau", types)
    write("types/acnh/pages.luau", pages)
    write("types/acnh/tables.luau", tables())
    write("types/acnh/events.luau", editor_events())
    print(f"{len(g.structs)} classes, {len(g.pages)} pages, "
          f"{sum(len(s.fields) for s in g.structs.values())} fields, "
          f"{sum(len(s.methods) + len(s.functions) + len(s.virtuals) for s in g.structs.values())} functions")
