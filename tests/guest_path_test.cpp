// guest_path.h: the game's paths stay inside their mount's folder.
#include "guest_path.h"

#include <cstdio>
#include <filesystem>

static int g_failed = 0;
#define CHECK(c) ((c) ? void() : void((std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), g_failed++)))

static std::string in(std::string s) { return nx::contain_guest_path(s) ? s : "<out>"; }

int main() {
    // The usual paths aren't changed, odd ones included.
    for (const char* same : {"", "main.dat", "Villager0/personal.dat", "a//b/", "a\\b", "./a/./b", "a..b/c..", "..a/b", ".hidden", "a b/c. d"})
        CHECK(in(same) == same);
    // ".." inside the folder
    CHECK(in("a/../b") == "b" && in("a/b/../../c") == "c" && in("a\\..\\b") == "b" && in("a/..") == "" && in("a/b/..") == "a");
    CHECK(in("./a/.././b") == "b" && in("a//../b") == "b" && in("a..b/../c") == "c");
    // and out of it
    for (const char* out : {"..", "../", "../x", "/../x", "\\..\\x", "./../x", "a/../../x", "a\\..\\..\\x", "a/..\\../x", "a//../../x",
                            "a/../b/../../x", "../a/../x", "...", ".. ", "a/.. /x", "a/ ../x", "a/.../x", "a/. ./../.. /x"})
        CHECK(in(out) == "<out>");
    // Windows: a drive, a stream
    for (const char* out : {"C:/x", "C:x", "a/C:/x", "main.dat:x", ":"}) CHECK(in(out) == "<out>");
    CHECK(in(std::string("a\0b", 3)) == "<out>");

    // Every path of a few parts and both separators: what is let through stays inside the folder.
    namespace fs = std::filesystem;
    const char* parts[] = {"..", ".", "", "a", "b.."};
    size_t kept = 0;
    for (int n = 0; n < 5 * 5 * 5 * 5 * 5; n++)
        for (int seps = 0; seps < 16; seps++) {
            std::string p;
            for (int i = 0, k = n; i < 5; i++, k /= 5) p += std::string(i ? (seps >> (i - 1) & 1 ? "\\" : "/") : "") + parts[k % 5];
            while (!p.empty() && (p[0] == '/' || p[0] == '\\')) p.erase(0, 1);  // as resolve() does
            if (!nx::contain_guest_path(p)) continue;
            kept++;
            for (char& c : p)
                if (c == '\\') c = '/';
            const std::string full = (fs::path("/mount") / p).lexically_normal().generic_string();
            if (full != "/mount" && full.compare(0, 7, "/mount/") != 0) CHECK(!"left the folder");
        }
    CHECK(kept > 1000);

    std::printf(g_failed ? "%d checks failed\n" : "guest_path: ok\n", g_failed);
    return g_failed != 0;
}
