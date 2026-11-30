// The release links the launcher accepts (launcher/update_url.h).
#include <cstdio>

#include "update_url.h"

static int g_failed = 0;

static void expect(bool want, const char* url, const char* path = "") {
    if (is_project_url(url, path) == want) return;
    std::fprintf(stderr, "FAIL: %s (%s) should be %s\n", url, path, want ? "accepted" : "refused");
    g_failed++;
}

int main() {
    const char* dl = "releases/download/";
    // both names of the repository: the release's page and its files
    expect(true, "https://github.com/Nycolazs/ACNHRecomp/releases/tag/v0.12.0");
    expect(true, "https://github.com/Nycolazs/ProjectDodo/releases/tag/v0.12.0");
    expect(true, "https://github.com/Nycolazs/ACNHRecomp/releases/download/v0.12.0/ACNHRecomp-v0.12.0-linux-x64.tar.gz", dl);
    expect(true, "https://github.com/Nycolazs/ProjectDodo/releases/download/v0.12.0/ACNHRecomp-v0.12.0-linux-x64.tar.gz", dl);
    // a page is not a release's file
    expect(false, "https://github.com/Nycolazs/ProjectDodo/releases/tag/v0.12.0", dl);
    expect(false, "https://github.com/Nycolazs/ACNHRecomp/releases/download", dl);
    for (const char* path : {"", dl}) {
        expect(false, "", path);
        // other owners and repositories, look-alikes, another case
        expect(false, "https://github.com/evil/ProjectDodo/releases/download/v1/a.zip", path);
        expect(false, "https://github.com/Nycolazs2/ACNHRecomp/releases/download/v1/a.zip", path);
        expect(false, "https://github.com/Nycolazs/Other/releases/download/v1/a.zip", path);
        expect(false, "https://github.com/Nycolazs/ProjectDodo2/releases/download/v1/a.zip", path);
        expect(false, "https://github.com/Nycolazs/ProjectDodo.evil/releases/download/v1/a.zip", path);
        expect(false, "https://github.com/Nycolazs/ACNHRecomp-evil/releases/download/v1/a.zip", path);
        expect(false, "https://github.com/Nycolazs/projectdodo/releases/download/v1/a.zip", path);
        expect(false, "https://github.com/Nycolazs/ProjectDodo", path);
        // other schemes and hosts, a user name that looks like the host, the prefix further on
        expect(false, "http://github.com/Nycolazs/ProjectDodo/releases/download/v1/a.zip", path);
        expect(false, "http://github.com/Nycolazs/ACNHRecomp/releases/download/v1/a.zip", path);
        expect(false, "https://github.com@evil/", path);
        expect(false, "https://github.com@evil/Nycolazs/ProjectDodo/releases/download/v1/a.zip", path);
        expect(false, "https://github.com.evil/Nycolazs/ProjectDodo/releases/download/v1/a.zip", path);
        expect(false, " https://github.com/Nycolazs/ProjectDodo/releases/download/v1/a.zip", path);
        expect(false, "https://evil/?https://github.com/Nycolazs/ProjectDodo/releases/download/v1/a.zip", path);
        // out of the repository again
        expect(false, "https://github.com/Nycolazs/ProjectDodo/releases/download/../../../../evil/a.zip", path);
        expect(false, "https://github.com/Nycolazs/ProjectDodo/releases/download/%2e%2e/a.zip", path);
    }
    if (!g_failed) std::puts("update_url: ok");
    return g_failed ? 1 : 0;
}
