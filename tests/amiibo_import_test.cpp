// The Android app's Amiibo import (runtime/src/amiibo_import.cpp): what the player already has is never replaced or
// removed, and a file that is no Amiibo dump never gets to the folder.
#include "amiibo_import.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>

#include <unistd.h>

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using nx::amiibo::import_dump;

namespace {

int g_failed = 0;
#define CHECK(x) ((x) ? (void)0 : (void)(g_failed++, std::printf("line %d: failed: %s\n", __LINE__, #x)))

Bytes dump(uint8_t figure, size_t size = 540) {
    Bytes b(size);
    if (size > 0x10) b[0] = 0x04, b[0x10] = 0xA5;
    if (size > 0x5c) b[0x55] = figure, b[0x54] = 1;
    return b;
}

void put(const fs::path& p, const Bytes& b) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
}

// Everything in a folder: what it must look like after each import, strays and temporary files included.
std::map<std::string, Bytes> files(const fs::path& dir) {
    std::map<std::string, Bytes> m;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        std::ifstream f(e.path(), std::ios::binary);
        m[e.path().filename().string()] = e.is_directory() ? Bytes{} : Bytes(std::istreambuf_iterator<char>(f), {});
    }
    return m;
}

int g_rename_error = 0;
int fail_new(const char*, const char*) { return errno = g_rename_error, -1; }
int fail_rename(const char*, const char*) { return errno = EIO, -1; }
std::string g_taken;  // what another program puts at the target just before the rename
int taken_meanwhile(const char*, const char* to) {
    if (!g_taken.empty()) {
        put(to, Bytes(g_taken.begin(), g_taken.end()));
        g_taken.clear();
        return errno = EEXIST, -1;
    }
    return errno = EINVAL, -1;  // then the fallback
}

}  // namespace

int main() {
    std::string root = (fs::temp_directory_path() / "amiibo_import.XXXXXX").string();
    if (!mkdtemp(root.data())) return std::perror("mkdtemp"), 1;
    const auto real_new = nx::amiibo::import_rename_new;
    const auto real_rename = nx::amiibo::import_rename;
    const Bytes one = dump(1), two = dump(2), three = dump(3);

    // Both ways of publishing: the system's "do not replace", and what is done without it (EINVAL).
    for (int fallback = 0; fallback < 2; fallback++) {
        g_rename_error = EINVAL;
        nx::amiibo::import_rename_new = fallback ? fail_new : real_new;
        const fs::path dir = fs::path(root) / ("a" + std::to_string(fallback));
        const std::vector<std::string> dirs{dir.string()};
        std::string why;
        auto import = [&](const Bytes& b, const std::string& name) {
            why.clear();
            const std::string p = import_dump(b, name, dirs, &why);
            return p.empty() ? p : fs::path(p).filename().string();
        };

        // Refused: nothing is written, not even the folder, and the reason is given.
        for (const Bytes& bad : {Bytes{}, dump(1, 100), dump(1, 0x207), Bytes(540), Bytes(1 << 20, 7), dump(0)}) {
            Bytes b = bad;
            if (b.size() == 540) b[0x54] = b[0x55] = 0;  // no figure
            CHECK(import(b, "01.bin").empty() && !why.empty() && !fs::exists(dir));
        }
        CHECK(import(one, "01.bin") == "01.bin");
        CHECK((files(dir) == std::map<std::string, Bytes>{{"01.bin", one}}));
        CHECK(import(one, "01.bin") == "01.bin");  // the same bytes: that file
        CHECK(import(two, "01.bin") == "01 (2).bin");
        CHECK(import(two, "01.bin") == "01 (2).bin");
        CHECK(import(three, "01.bin") == "01 (3).bin");
        CHECK(import({}, "01.bin").empty() && !why.empty());
        CHECK(import(dump(9, 0x207), "01.bin").empty() && !why.empty());
        CHECK(import(dump(4, 0x208), "short.bin") == "short.bin");  // the smallest that loads
        // No name, and names that are no file name
        CHECK(import(one, "") == "amiibo.bin");
        CHECK(import(two, "") == "amiibo (2).bin");
        CHECK(import(one, "..") == "amiibo.bin");
        CHECK(import(three, "../../x.bin") == "x.bin");
        CHECK(import(three, ".hidden") == "hidden");
        CHECK(import(three, "a:b\n?.bin") == "a_b__.bin");
        std::string longest;
        for (int k = 0; k < 150; k++) longest += "\xc3\xa9";  // 300 bytes
        const std::string cut = import(three, longest + ".bin");
        CHECK(cut.size() == 204 && cut.substr(198) == "\xc3\xa9.bin");
        // A folder or a file with bytes of its own (an empty one too) keeps its name
        fs::create_directories(dir / "dir.bin");
        put(dir / "empty.bin", {});
        CHECK(import(one, "dir.bin") == "dir (2).bin");
        CHECK(import(one, "empty.bin") == "empty (2).bin");
        // One the app was ended over
        put(dir / ".acnh-import.tmp", two);
        CHECK(import(one, "after.bin") == "after.bin");
        const auto all = files(dir);
        CHECK(all.size() == 15 && !all.count(".acnh-import.tmp"));
        CHECK(all.at("01.bin") == one && all.at("01 (2).bin") == two && all.at("01 (3).bin") == three);
        CHECK(all.at("empty.bin").empty() && all.at("empty (2).bin") == one && all.at("dir (2).bin") == one);
    }

    // The rename fails: the player's files stay, nothing else does, and the next folder is tried.
    {
        const fs::path a = fs::path(root) / "r1", b = fs::path(root) / "r2";
        put(a / "01.bin", two);
        std::string why;
        nx::amiibo::import_rename_new = fail_new;
        g_rename_error = EIO;
        CHECK(import_dump(one, "01.bin", {a.string()}, &why).empty() && !why.empty());
        CHECK((files(a) == std::map<std::string, Bytes>{{"01.bin", two}}));
        g_rename_error = EINVAL;  // then the fallback's rename fails, after it took the name
        nx::amiibo::import_rename = fail_rename;
        why.clear();
        CHECK(import_dump(one, "01.bin", {a.string(), b.string()}, &why).empty() && !why.empty());
        CHECK((files(a) == std::map<std::string, Bytes>{{"01.bin", two}}) && files(b).empty());
        nx::amiibo::import_rename_new = real_new;
        nx::amiibo::import_rename = real_rename;
        put(fs::path(root) / "file", one);  // a folder that cannot be made
        CHECK(import_dump(one, "01.bin", {root + "/file", b.string()}, &why) == (b / "01.bin").string());
        CHECK((files(b) == std::map<std::string, Bytes>{{"01.bin", one}}));
        if (geteuid() != 0) {  // one that cannot be written
            fs::permissions(a, fs::perms::owner_read | fs::perms::owner_exec);
            CHECK(import_dump(one, "01.bin", {a.string(), b.string()}, &why) == (b / "01.bin").string());
            fs::permissions(a, fs::perms::owner_all);
            CHECK((files(a) == std::map<std::string, Bytes>{{"01.bin", two}}));
        }
    }

    // The name is taken between the look and the rename: by another file, which stays, or by the same one.
    {
        const fs::path dir = fs::path(root) / "t";
        std::string why;
        nx::amiibo::import_rename_new = taken_meanwhile;
        g_taken = "another program's";
        CHECK(import_dump(one, "01.bin", {dir.string()}, &why) == (dir / "01 (2).bin").string());
        g_taken = std::string(two.begin(), two.end());
        CHECK(import_dump(two, "02.bin", {dir.string()}, &why) == (dir / "02.bin").string());
        const auto all = files(dir);
        CHECK(all.size() == 3 && all.at("01.bin").size() == 17 && all.at("01 (2).bin") == one && all.at("02.bin") == two);
    }

    fs::remove_all(root);
    std::printf(g_failed ? "%d checks failed\n" : "all passed\n", g_failed);
    return g_failed != 0;
}
