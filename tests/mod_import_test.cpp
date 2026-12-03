// The launcher's mod import (runtime/src/mod_manager.cpp) on the layouts mods come in: a plain romfs/, Atmosphere's
// atmosphere/contents/<title id>/romfs (three folders deep) with NookKit's runtime beside it, a bare NookKit/ folder,
// loose NookKit .json patches (a folder, one file, a zip), each as a folder and as a zip.
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "mod_manager.h"

namespace fs = std::filesystem;

namespace nx {
void log(const char* fmt, ...) {
    va_list a;
    va_start(a, fmt);
    std::vprintf(fmt, a);
    va_end(a);
    std::printf("\n");
}
}  // namespace nx

static int failures = 0;
#define CHECK(c)                                                                         \
    do {                                                                                 \
        if (!(c)) std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), failures++; \
    } while (0)

static const char* kMessage = R"({"file":"Version","archive":"LayoutMsg","messages":[]})";
static const char* kBcsv = R"({"file":"ItemParam","rows":[]})";
static const char* kPack = R"({"file":"Param/a.byml","archive":"StaticParam","data":{}})";

static void put(const fs::path& p, const std::string& data) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << data;
}

// A stored (uncompressed) zip of (name, data).
static void zip(const fs::path& p, const std::vector<std::pair<std::string, std::string>>& files) {
    auto crc = [](const std::string& d) {
        uint32_t c = 0xFFFFFFFF;
        for (unsigned char b : d) {
            c ^= b;
            for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320 & (0 - (c & 1)));
        }
        return ~c;
    };
    std::string out, cd;
    auto le = [](std::string& s, uint32_t v, int n) {
        for (int k = 0; k < n; k++) s += char(v >> (8 * k));
    };
    for (auto& [name, data] : files) {
        uint32_t at = uint32_t(out.size()), c = crc(data);
        le(out, 0x04034b50, 4), le(out, 20, 2), le(out, 0, 2), le(out, 0, 2), le(out, 0, 4), le(out, c, 4);
        le(out, uint32_t(data.size()), 4), le(out, uint32_t(data.size()), 4), le(out, uint32_t(name.size()), 2), le(out, 0, 2);
        out += name + data;
        le(cd, 0x02014b50, 4), le(cd, 20, 2), le(cd, 20, 2), le(cd, 0, 2), le(cd, 0, 2), le(cd, 0, 4), le(cd, c, 4);
        le(cd, uint32_t(data.size()), 4), le(cd, uint32_t(data.size()), 4), le(cd, uint32_t(name.size()), 2);
        le(cd, 0, 2), le(cd, 0, 2), le(cd, 0, 2), le(cd, 0, 2), le(cd, 0, 4), le(cd, at, 4);
        cd += name;
    }
    uint32_t cd_at = uint32_t(out.size());
    out += cd;
    le(out, 0x06054b50, 4), le(out, 0, 2), le(out, 0, 2), le(out, uint32_t(files.size()), 2);
    le(out, uint32_t(files.size()), 2), le(out, uint32_t(cd.size()), 4), le(out, cd_at, 4), le(out, 0, 2);
    put(p, out);
}

struct Result {
    bool ok;
    std::string id, error;
    bool exefs;
};

static Result import(const fs::path& data, const fs::path& src) {
    Result r{};
    r.ok = nx::mod_manager::import_mod(data.string(), src.string(), &r.id, &r.exefs, &r.error);
    if (!r.ok) std::printf("  import %s: %s\n", src.filename().string().c_str(), r.error.c_str());
    return r;
}

static bool has(const fs::path& data, const Result& r, const std::string& rel) {
    return fs::is_regular_file(data / "mods" / r.id / "romfs" / rel);
}

int main() {
    fs::path root = fs::temp_directory_path() / "nx_mod_import_test";
    fs::remove_all(root);
    fs::path in = root / "in", data = root / "data";
    fs::create_directories(data);

    // A plain romfs/ mod, as before.
    put(in / "plain" / "romfs" / "Bcsv" / "ItemParam.bcsv", "x");
    Result r = import(data, in / "plain");
    CHECK(r.ok && r.id == "plain" && has(data, r, "Bcsv/ItemParam.bcsv") && !r.exefs);

    // Atmosphere layout, three folders deep, with NookKit's runtime: no ExeFS warning, named after the folder picked.
    fs::path atmo = in / "nkmod" / "atmosphere" / "contents" / "01006F8002326000";
    put(atmo / "romfs" / "NookKit" / "Message" / "version.json", kMessage);
    put(atmo / "romfs" / "skyline" / "plugins" / "libnookkit_core.nro", "nro");
    put(atmo / "exefs" / "main.npdm", "npdm");
    put(atmo / "exefs" / "subsdk9", "skyline");
    r = import(data, in / "nkmod");
    CHECK(r.ok && r.id == "nkmod" && has(data, r, "NookKit/Message/version.json") && !r.exefs);

    // The same with another plugin: a code mod, warned about.
    put(in / "codemod" / "atmosphere" / "contents" / "01006F8002326000" / "romfs" / "NookKit" / "Bcsv" / "a.json", kBcsv);
    put(in / "codemod" / "atmosphere" / "contents" / "01006F8002326000" / "romfs" / "skyline" / "plugins" / "libother.nro", "nro");
    put(in / "codemod" / "atmosphere" / "contents" / "01006F8002326000" / "exefs" / "subsdk9", "skyline");
    r = import(data, in / "codemod");
    CHECK(r.ok && r.exefs);

    // A bare NookKit/ folder.
    put(in / "bare" / "NookKit" / "Bcsv" / "rows.json", kBcsv);
    r = import(data, in / "bare");
    CHECK(r.ok && r.id == "bare" && has(data, r, "NookKit/Bcsv/rows.json"));

    // Loose patches in a folder: sorted into their kinds, a JSON that is none of them left out.
    put(in / "loose" / "names.json", kMessage);
    put(in / "loose" / "items.json", kBcsv);
    put(in / "loose" / "house.json", kPack);
    put(in / "loose" / "manifest.json", R"({"name":"x"})");
    r = import(data, in / "loose");
    CHECK(r.ok && has(data, r, "NookKit/Message/names.json") && has(data, r, "NookKit/Bcsv/items.json") &&
          has(data, r, "NookKit/Pack/house.json") && !fs::exists(data / "mods" / r.id / "romfs" / "NookKit" / "manifest.json"));

    // One .json file.
    put(in / "version.json", kMessage);
    r = import(data, in / "version.json");
    CHECK(r.ok && r.id == "version" && has(data, r, "NookKit/Message/version.json"));
    put(in / "junk.json", "{}");
    CHECK(!import(data, in / "junk.json").ok);

    // Zips: Atmosphere layout with NookKit's runtime, a bare NookKit/, loose patches.
    zip(in / "zatmo.zip", {{"atmosphere/contents/01006F8002326000/romfs/NookKit/Pack/p.json", kPack},
                           {"atmosphere/contents/01006F8002326000/romfs/skyline/plugins/libnookkit_core.nro", "nro"},
                           {"atmosphere/contents/01006F8002326000/exefs/subsdk9", "skyline"}});
    r = import(data, in / "zatmo.zip");
    CHECK(r.ok && r.id == "zatmo" && has(data, r, "NookKit/Pack/p.json") && !r.exefs);
    zip(in / "zbare.zip", {{"wrap/NookKit/Message/m.json", kMessage}});
    r = import(data, in / "zbare.zip");
    CHECK(r.ok && has(data, r, "NookKit/Message/m.json"));
    zip(in / "zloose.zip", {{"patches/a.json", kBcsv}, {"patches/b.json", kMessage}, {"readme.txt", "hi"}});
    r = import(data, in / "zloose.zip");
    CHECK(r.ok && has(data, r, "NookKit/Bcsv/a.json") && has(data, r, "NookKit/Message/b.json"));
    zip(in / "zempty.zip", {{"readme.txt", "hi"}});
    CHECK(!import(data, in / "zempty.zip").ok);

    // The kinds the launcher shows as chips: RomFS files, NookKit patches, ExeFS the pack had (kept after import).
    auto info = [&](const std::string& id) {
        for (auto& m : nx::mod_manager::list_mods(data.string()))
            if (m.id == id) return m;
        return nx::mod_manager::ModInfo{};
    };
    auto plain = info("plain"), nk = info("nkmod"), code = info("codemod"), loose = info("loose");
    CHECK(plain.has_romfs && !plain.has_nookkit && !plain.has_exefs);
    CHECK(!nk.has_romfs && nk.has_nookkit && !nk.has_exefs);  // NookKit's own plugin is neither
    CHECK(code.has_exefs && code.has_nookkit);
    CHECK(!loose.has_romfs && loose.has_nookkit);

    // Rename: the folder moves, the mod keeps its place in game.mods; taken names and bundled mods refused.
    auto order = [&] {
        std::vector<std::string> ids;
        for (auto& m : nx::mod_manager::list_mods(data.string()))
            if (m.enabled) ids.push_back(m.id);
        return ids;
    };
    std::vector<std::string> before = order();
    std::string to, err;
    std::ofstream(data / "config.ini", std::ios::app) << "\n[mod:plain]\na = 1\n\n[input]\nkey.up = W\n";
    CHECK(nx::mod_manager::rename_mod(data.string(), "plain", "  Plain Mod ", &to, &err) && to == "Plain Mod");
    std::ifstream ini(data / "config.ini");
    const std::string config(std::istreambuf_iterator<char>(ini), {});
    ini.close();
    CHECK(config.find("[mod:Plain Mod]\na = 1\n") != config.npos && config.find("[input]\nkey.up = W\n") != config.npos);
    CHECK(fs::is_directory(data / "mods" / "Plain Mod" / "romfs") && !fs::exists(data / "mods" / "plain"));
    std::vector<std::string> after = order();
    CHECK(after.size() == before.size() && after[0] == "Plain Mod");  // "plain" was imported first
    CHECK(!nx::mod_manager::rename_mod(data.string(), "bare", "loose", &to, &err));
    CHECK(nx::mod_manager::rename_mod(data.string(), "nkmod", "NKMod", &to, &err) && to == "NKMod" &&
          info("NKMod").has_nookkit);  // only the case changes
    CHECK(nx::mod_manager::rename_mod(data.string(), "bare", "a/b:c", &to, &err) && to == "a-b-c");
    CHECK(!nx::mod_manager::rename_mod(data.string(), "loose", "   ", &to, &err));
    {  // A comma separates the mods in game.mods: one in a name would turn on others ("hair,cool": "cool").
        const fs::path root = data / "mods";
        const auto on = [&](const std::string& id) {
            const std::vector<std::string> all = order();
            return std::find(all.begin(), all.end(), id) != all.end();
        };
        put(root / "cool" / "romfs" / "a.txt", "a");
        put(root / "hair,cool" / "romfs" / "b.txt", "b");  // imported before
        CHECK(!on("cool"));
        CHECK(!nx::mod_manager::set_enabled(data.string(), "hair,cool", true, &err) && err.find("comma") != std::string::npos);
        CHECK(!on("cool") && !on("hair"));
        CHECK(nx::mod_manager::rename_mod(data.string(), "hair,cool", "hair,cool\n2", &to, &err) && to == "hair-cool-2");
        CHECK(nx::mod_manager::set_enabled(data.string(), to, true, &err) && on(to) && !on("cool") && !on("hair"));
        put(root / "x,y" / "romfs" / "c.txt", "c");  // it can still be deleted
        CHECK(nx::mod_manager::delete_mod(data.string(), "x,y", &err) && !fs::exists(root / "x,y") && !on("cool"));
    }
    CHECK(!nx::mod_manager::rename_mod(data.string(), "loose", "ptbr", &to, &err));

    {  // config.ini is there but can't be read (here: a folder): it isn't replaced by one with only the mods.
        const fs::path other = root / "unread";
        fs::create_directories(other / "config.ini" / "x");
        put(other / "mods" / "cool" / "romfs" / "a.txt", "a");
        CHECK(!nx::mod_manager::set_enabled(other.string(), "cool", true, &err) && err.find("cannot read") != std::string::npos);
        CHECK(fs::is_directory(other / "config.ini" / "x") && !fs::exists(other / "config.ini.tmp"));
        fs::remove_all(other / "config.ini");
        put(other / "config.ini", "[audio]\nvolume = 40\n");
        CHECK(nx::mod_manager::set_enabled(other.string(), "cool", true, &err));
        std::ifstream f(other / "config.ini");
        const std::string now((std::istreambuf_iterator<char>(f)), {});
        CHECK(now.find("volume = 40") != std::string::npos && now.find("mods = cool") != std::string::npos);
    }

    // Script mods: the .luau files and the romfs/ of main.luau's folder, not enabled.
    auto file = [&](const Result& r, const char* rel) { return fs::is_regular_file(data / "mods" / r.id / rel); };
    put(in / "script" / "wrap" / "main.luau", "print(1)");
    put(in / "script" / "wrap" / "lib" / "types.luau", "return {}");
    put(in / "script" / "wrap" / "romfs" / "Layout" / "a.zs", "x");
    put(in / "script" / "wrap" / "evil.exe", "x");
    r = import(data, in / "script");
    CHECK(r.ok && r.id == "wrap" && file(r, "main.luau") && file(r, "lib/types.luau") && has(data, r, "Layout/a.zs") &&
          !file(r, "evil.exe"));
    CHECK(info("wrap").has_luau && info("wrap").has_romfs && !info("wrap").enabled);
    // Heaven Tool's metadata comes with a mod, from a folder or a zip
    const char* metadata = "\xEF\xBB\xBF{ \"Name\": \"Baldur\\u0027s \\u00e9\", \"Author\": \"me\", \"Version\": null, \"ModId\": 1,"
                           " \"Category\": \"Skins\", \"Subcategory\": \"Villagers\", \"Tags\": [\"A: b\", 2], \"ProfileUrl\": \"https://x/1\" }";
    put(in / "heaven" / "romfs" / "Layout" / "a.zs", "x");
    put(in / "heaven" / "metadata.json", metadata);
    zip(in / "zheaven.zip", {{"pack/romfs/Layout/a.zs", "x"}, {"pack/metadata.json", metadata}, {"metadata.json", "{"}});
    zip(in / "zheaven2.zip", {{"main.luau", ""}, {"metadata.json", "{ \"Name\": \"N\", \"Version\": \"1.2\", \"ProfileUrl\": \"file:///c\" }"}});
    for (const char* name : {"heaven", "zheaven.zip"}) {
        r = import(data, in / name);
        const auto m = info(r.id.c_str());
        CHECK(r.ok && m.name == "Baldur's \xC3\xA9" && m.author == "me" && m.version.empty() && m.category == "Skins / Villagers");
        CHECK(m.url == "https://x/1" && m.tags == std::vector<std::string>({"A: b"}));
    }
    r = import(data, in / "zheaven2.zip");
    CHECK(r.ok && info(r.id.c_str()).name == "N" && info(r.id.c_str()).version == "v1.2" && info(r.id.c_str()).url.empty());
    put(in / "onlymeta" / "metadata.json", metadata);
    CHECK(!import(data, in / "onlymeta").ok);

    put(data / "mods" / "wr.ap" / "main.luau", "--!strict\n-- What it\r\n-- does\nlocal a = 1 -- no\n");
    put(data / "mods" / "wr.ap" / ".modkit", "failed\twhy\nheading\t\tBig\t\t0\ntoggle\ton\tOn\t\t1\nnumber\tn\tN\tabout\t2\t1\t3\t0.5\n"
                                             "number\tbad\tN\t\t2\t1\t3\t0\nchoice\tc\tC\t\tb\ta\tb\n");
    const auto ran = info("wr.ap");
    CHECK(ran.about == "What it does" && ran.failed == "why" && ran.settings.size() == 4);
    if (ran.settings.size() == 4) {
        CHECK(ran.settings[0].kind == "heading" && ran.settings[1].key == "mod:wr_ap.on" && ran.settings[1].info.empty());
        CHECK(ran.settings[2].initial == "2" && ran.settings[2].max == 3 && ran.settings[2].step == 0.5);
        CHECK(ran.settings[3].options == std::vector<std::string>({"a", "b"}) && ran.settings[3].initial == "b");
    }
    zip(in / "zscript.zip", {{"main.luau", "print(1)"}, {"more.luau", ""}, {"readme.txt", "hi"}});
    r = import(data, in / "zscript.zip");
    CHECK(r.ok && r.id == "zscript" && file(r, "main.luau") && file(r, "more.luau") && !file(r, "readme.txt"));
    CHECK(info("zscript").has_luau && !info("zscript").has_romfs && !info("zscript").enabled);
    zip(in / "ztwo.zip", {{"a/main.luau", ""}, {"b/main.luau", ""}});
    CHECK(!import(data, in / "ztwo.zip").ok);
    zip(in / "znested.zip", {{"mod/sub/main.luau", ""}, {"mod/main.luau", ""}, {"mod/other/main.luau", ""}});
    r = import(data, in / "znested.zip");
    CHECK(r.ok && file(r, "main.luau") && file(r, "sub/main.luau"));

    fs::remove_all(root);
    std::printf(failures ? "%d failures\n" : "ok\n", failures);
    return failures != 0;
}
