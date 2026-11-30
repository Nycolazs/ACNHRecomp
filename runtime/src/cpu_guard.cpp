// The player's check of the CPU, before any of its own code runs (Linux: .preinit_array, before the constructors of
// every library; Windows: a C initializer, before the C++ ones). The player is built for x86-64-v3, or for x86-64-v2 as
// acnh_compat (CMake's NX_X86_LEVEL): on a CPU without that level it would stop at its first such instruction
// (SIGILL, 0xc000001d) with no word why. Instead, <this executable>_compat beside it is started in its place when
// there is one (the packages carry it) and the CPU has x86-64-v2, else it says what this CPU lacks. Built without the
// level's flags (CMake's nx_add_cpu_guard), so this file runs on any x86-64. It uses no inline function or template
// with external linkage (std::wstring, the UCRT's printf): the linker could take its copy from a file built for the
// level. The launcher starts the right player itself (launcher/files.cpp).
#if (defined(__x86_64__) || defined(_M_X64)) && defined(NX_X86_LEVEL_BUILT)

#include "x86_level.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <string.h>
#include <unistd.h>
#endif

namespace {

constexpr bool kHasCompat = NX_X86_LEVEL_BUILT > nx::x86::kV2;  // another player may run where this one cannot

// What this CPU lacks for `level`; the level's name when NX_CPU_LEVEL caps it
const char* lacking(int level) {
    const char* m = nx::x86::missing(level);
    return m ? m : nx::x86::name(level);
}

constexpr size_t kMessageSize = 512;  // more than the texts below and the longest name
void message(bool compat_runs, char (&out)[kMessageSize]) {  // this player does not run here; acnh_compat would
    const char* parts[] = {
        "This processor lacks ", lacking(compat_runs ? NX_X86_LEVEL_BUILT : nx::x86::kV2),
        compat_runs ? ", which this build of the game needs (" : ", which Project Dodo needs",
        compat_runs ? nx::x86::name(NX_X86_LEVEL_BUILT) : "",
        compat_runs ? "). Start the game from the Project Dodo launcher: it picks the player made for this computer "
                      "(acnh_compat)."
                    : ": it runs on 64-bit processors with SSE4.2 (Intel Core 1st generation, AMD FX or newer).",
        "\n"};
    size_t n = 0;
    for (const char* p : parts)
        while (*p && n + 1 < kMessageSize) out[n++] = *p++;
    out[n] = 0;
}

#ifdef _WIN32
int __cdecl guard() {
    char cap[4];
    const DWORD len = GetEnvironmentVariableA("NX_CPU_LEVEL", cap, sizeof cap);
    const int level = nx::x86::detect(len && len < sizeof cap ? cap : nullptr);
    if (level >= NX_X86_LEVEL_BUILT) return 0;
    const bool compat_runs = kHasCompat && level >= nx::x86::kV2;
    constexpr DWORD kMax = 32768;  // the longest path, and the longest command line
    static wchar_t exe[kMax], cmd[kMax];
    const DWORD n = GetModuleFileNameW(nullptr, exe, kMax - 8);
    if (compat_runs && n > 4 && n < kMax - 8 && lstrcmpiW(exe + n - 4, L".exe") == 0) {
        lstrcpyW(exe + n - 4, L"_compat.exe");
        lstrcpynW(cmd, GetCommandLineW(), kMax);  // CreateProcessW wants it writable
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        if (GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES &&
            CreateProcessW(exe, cmd, nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            WaitForSingleObject(pi.hProcess, INFINITE);
            DWORD code = 1;
            GetExitCodeProcess(pi.hProcess, &code);
            ExitProcess(code);
        }
    }
    char m[kMessageSize];
    message(compat_runs, m);
    DWORD written;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), m, DWORD(lstrlenA(m)), &written, nullptr);
    MessageBoxA(nullptr, m, "Project Dodo", MB_OK | MB_ICONERROR);
    ExitProcess(1);
}
}  // namespace

#pragma section(".CRT$XIU", long, read)
extern "C" __declspec(allocate(".CRT$XIU")) int(__cdecl* const nx_cpu_guard_entry)(void) = guard;
#pragma comment(linker, "/include:nx_cpu_guard_entry")

#else
void guard(int, char** argv, char** envp) {
    const char* cap = nullptr;  // from envp: getenv has no environment yet
    for (char** e = envp; *e; e++)
        if (strncmp(*e, "NX_CPU_LEVEL=", 13) == 0) cap = *e + 13;
    const int level = nx::x86::detect(cap);
    if (level >= NX_X86_LEVEL_BUILT) return;
    const bool compat_runs = kHasCompat && level >= nx::x86::kV2;
    if (compat_runs) {
        char self[4096];
        const ssize_t n = readlink("/proc/self/exe", self, sizeof self - 16);
        if (n > 0) {
            memcpy(self + n, "_compat", 8);
            if (access(self, X_OK) == 0) execve(self, argv, envp);  // returns only when it failed
        }
    }
    char m[kMessageSize];
    message(compat_runs, m);
    if (write(STDERR_FILENO, m, strlen(m)) < 0) _exit(1);
    _exit(1);
}
}  // namespace

__attribute__((section(".preinit_array"), used)) static void (*nx_cpu_guard_entry)(int, char**, char**) = guard;
#endif

#endif
