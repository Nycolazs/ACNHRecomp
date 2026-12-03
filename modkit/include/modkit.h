// modkit: Luau mods for a running Switch game. Knows nothing about the runtime or the game: the host (this recomp, or
// an emulator) fills mk_host, and what is known about a game lives in Luau libraries (modkit/games).
// Guest addresses are 64-bit numbers; memory is only reached through mk_host.map.
#pragma once

#include <stddef.h>
#include <stdint.h>

#if defined(MODKIT_SHARED) && defined(_WIN32)
#define MK_API __declspec(dllexport)
#elif defined(MODKIT_SHARED)
#define MK_API __attribute__((visibility("default")))
#else
#define MK_API
#endif

// game.api: the version of what mods can use, modkit's and the game's libraries (modkit/games). It goes up when one of
// them changes in a way a mod could notice
#define MODKIT_API 1

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mk_state mk_state;

// The argument registers of a guest function; a result is in x[0] or v[0]
typedef struct mk_regs {
    uint64_t x[8];
    uint64_t v[8];  // the low halves
} mk_regs;

typedef struct mk_lib {
    const char* name;  // require("@name")
    const char* source;
    size_t size;
} mk_lib;

typedef struct mk_host {
    void* ctx;
    const char* version;  // of the game, "3.0.3"
    uint64_t base;        // where main is mapped
    const char* mods_dir;  // UTF-8; <mods_dir>/<mod>/main.luau
    uint32_t timeout_ms;   // how long a mod may run at once; 0: 2000
    uint64_t memory;       // how many bytes a mod may have, of Lua's and of the guest's each; 0: 128 MB
    const mk_lib* libs;
    size_t lib_count;

    void (*log)(void* ctx, const char* text);

    // Host memory of [address, address + size), null when the guest has none there (or may not write it)
    void* (*map)(void* ctx, uint64_t address, uint64_t size, int write);

    // Runs a guest function on the calling thread; 0: it did not return
    int (*call)(void* ctx, uint64_t address, mk_regs* regs);

    // Guest memory for the mods: zeroed, 16-byte aligned, never freed; 0: none left
    uint64_t (*alloc)(void* ctx, uint64_t size);

    // Both only called from mk_load, each with a new slot; a mod is loaded again while the game runs.
    // From now on calls to `address` go to mk_on_hook(slot); 0: cannot
    int (*hook)(void* ctx, uint64_t address, int slot);
    // A new address the guest can call; the calls go to mk_on_hook(slot), where `original` returns 0. 0: cannot
    uint64_t (*callback)(void* ctx, int slot);

    // What the player chose for a setting ("<mod>.<id>"), kept by the host; both may be null.
    // load: into `text`, 0: nothing chosen
    int (*load_setting)(void* ctx, const char* key, char* text, size_t size);
    void (*save_setting)(void* ctx, const char* key, const char* text);

    // A mod's game.data (JSON), kept by the host with the game's save; both may be null.
    // load: its size, and up to `size` of it into `text`; 0: none
    size_t (*load_data)(void* ctx, const char* mod, char* text, size_t size);
    void (*save_data)(void* ctx, const char* mod, const char* text, size_t size);
} mk_host;

MK_API mk_state* mk_create(const mk_host* host);  // copies *host, not what it points to
MK_API void mk_destroy(mk_state* s);

// Runs a mod's main.luau, on the game's main thread. 0: it failed (logged)
// Again: what its files are now, in place of what it was. With an error in how they are written it stays as it was
MK_API int mk_load(mk_state* s, const char* mod);

// Once per frame, on a guest thread: the game's main one
MK_API void mk_frame(mk_state* s);

// The game saved: each mod's game.data that changed goes to mk_host.save_data. From any guest thread
MK_API void mk_save(mk_state* s);

// A hooked function or a callback was called. `original` runs it with the registers it gets. Returns what the mods changed: 1 x[0],
// 2 v[0], 4 v[0] to v[2], 0 nothing (the results of the original stand). From any guest thread: one runs Lua at a time, and none while
// its mod is in the game (mk_host.call, `original`)
MK_API int mk_on_hook(mk_state* s, int slot, mk_regs* regs, void (*original)(void* user, mk_regs* regs), void* user);

// The mods' windows of the last frame, drawn by the host; from any thread
typedef struct mk_ui {
    void* ctx;
    void (*begin)(void* ctx, const char* title, const char* id);
    void (*end)(void* ctx);
    void (*text)(void* ctx, const char* text);
    int (*button)(void* ctx, const char* label, const char* id);               // 1: clicked
    int (*checkbox)(void* ctx, const char* label, const char* id, int value);  // 1: toggled
    int (*section)(void* ctx, const char* label, const char* id);              // 1: open, and ended with:
    void (*end_section)(void* ctx);
    int (*number)(void* ctx, const char* label, const char* id, double* value, double step, int whole);  // 1: changed
    int (*color)(void* ctx, const char* label, const char* id, double rgba[4]);               // 1: changed
    int (*input)(void* ctx, const char* label, const char* id, char* text, size_t size);      // 1: changed
} mk_ui;
MK_API int mk_has_ui(mk_state* s);
MK_API void mk_draw_ui(mk_state* s, const mk_ui* ui);

// How long each mod (a library, "@acnh", is one too) runs in a frame, of late: how many there are; from any thread
typedef struct mk_time {
    char mod[64];
    double ms;
} mk_time;
MK_API size_t mk_times(mk_state* s, mk_time* times, size_t room);

// The mods' settings (game.settings), shown and changed by the host while the game runs; from any thread
typedef enum mk_setting_kind { MK_HEADING, MK_TOGGLE, MK_NUMBER, MK_CHOICE } mk_setting_kind;
typedef struct mk_setting {
    mk_setting_kind kind;
    const char *mod, *id, *name, *info;  // for as long as the mk_state
    double value, initial;          // a toggle: 0 or 1; a choice: which option
    double min, max, step;          // of a number
    const char* const* options;     // of a choice
    size_t option_count;
} mk_setting;
MK_API size_t mk_setting_count(mk_state* s);
MK_API mk_setting mk_get_setting(mk_state* s, size_t index);
MK_API void mk_set_setting(mk_state* s, size_t index, double value);

#ifdef __cplusplus
}
#endif
