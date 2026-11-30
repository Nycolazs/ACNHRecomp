// The frame pacing's decisions: whether vsync holds the game to its frame rate (nvn_vsync_check.h). Standalone:
//   c++ -std=c++20 -Iruntime/src/nvn tests/pacing_test.cpp
// or through CMake (-DNX_TESTS=ON, ctest). Exit code 0: every case passed.
#include <cstdio>

#include "nvn_vsync_check.h"

using nx::nvn::VsyncCheck;

namespace {

int g_failed = 0;
constexpr uint64_t kTick = 16'666'667, kMs = 1'000'000;

void expect(bool ok, const char* what, int line) {
    if (!ok) std::printf("FAIL line %d: %s\n", line, what), g_failed++;
}
#define EXPECT(x) expect((x), #x, __LINE__)

// `frames` frames of `took` ns each; the last result other than kSame.
VsyncCheck::Result run(VsyncCheck& c, int frames, uint64_t took, uint64_t asked, int hz) {
    VsyncCheck::Result r = VsyncCheck::kSame;
    for (int k = 0; k < frames; k++)
        if (VsyncCheck::Result x = c.frame(took, asked, hz); x != VsyncCheck::kSame) r = x;
    return r;
}

void too_fast() {
    VsyncCheck c;
    EXPECT(run(c, 1000, kTick, kTick, 60) == VsyncCheck::kSame && c.trusted(60));
    for (int k = 0; k < 20; k++) {  // a hitch, then a few queued frames at once
        EXPECT(run(c, 1, 300 * kMs, kTick, 60) == VsyncCheck::kSame);
        EXPECT(run(c, 3, kMs, kTick, 60) == VsyncCheck::kSame);
        EXPECT(run(c, 100, kTick, kTick, 60) == VsyncCheck::kSame);
    }
    EXPECT(run(c, 60, kMs, kTick, 60) == VsyncCheck::kSame);  // a burst, as when the window was just shown
    EXPECT(run(c, 600, kTick, kTick, 60) == VsyncCheck::kSame && c.trusted(60));
    EXPECT(run(c, 360, kTick, 2 * kTick, 60) == VsyncCheck::kTooFast);  // 60 fps where 30 is asked for
    EXPECT(!c.trusted(60) && c.trusted(144) && c.trusted(120));
    EXPECT(run(c, 600, 2 * kTick, 2 * kTick, 60) == VsyncCheck::kSame && !c.trusted(60));  // now the timer
    EXPECT(run(c, 600, kTick, kTick, 120) == VsyncCheck::kSame && c.trusted(120));         // another display
}

}  // namespace

int main() {
    too_fast();
    if (!g_failed) std::printf("pacing_test: ok\n");
    return g_failed != 0;
}
