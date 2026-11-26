// In game cutscenes step the game in whole 30 fps ticks, as on the console, so Havok takes its two 1/60 s steps a
// tick and the scene's objects keep to its audio. Frames between ticks still run and draw with almost no time
// passing (frame_limit.cpp), and every frame draws the camera between its last two ticks.
#include "common/cutscene_ticks.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>

#include "xdk/hle.h"

using namespace kernel;

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kTick = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / 30.0));
constexpr int kMostBehind = 4;  // ticks; further behind restarts the count, as after a load
constexpr float kCut = 4.0f;    // metres the camera jumps in a tick at a cut

// the camera Frame_Build draws with: its position, then its right, up and forward rows
struct Camera {
    float position[3];
    float rows[3][3];
};

Clock::time_point g_last_tick{};
Clock::time_point g_next_tick{};
bool g_between = false;
bool g_ticked = false;  // a cutscene tick has been drawn
Camera g_before{};
Camera g_after{};

float Read(uint32_t at) { return GF(at); }
void Write(uint32_t at, float value) { W32(at, std::bit_cast<uint32_t>(value)); }

Camera ReadCamera() {
    Camera c;
    for (int i = 0; i < 3; i++) c.position[i] = Read(SYM_CameraPosition + i * 4);
    for (int r = 0; r < 3; r++) {
        for (int i = 0; i < 3; i++) c.rows[r][i] = Read(SYM_CameraRows + (r * 3 + i) * 4);
    }
    return c;
}

void WriteCamera(const Camera& c) {
    for (int i = 0; i < 3; i++) Write(SYM_CameraPosition + i * 4, c.position[i]);
    for (int r = 0; r < 3; r++) {
        for (int i = 0; i < 3; i++) Write(SYM_CameraRows + (r * 3 + i) * 4, c.rows[r][i]);
    }
}

float Distance(const float* a, const float* b) {
    return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
}

Camera Blend(const Camera& a, const Camera& b, float share) {
    if (Distance(a.position, b.position) > kCut) return b;
    Camera c;
    for (int i = 0; i < 3; i++) c.position[i] = a.position[i] + (b.position[i] - a.position[i]) * share;
    for (int r = 0; r < 3; r++) {
        float length = 0;
        for (int i = 0; i < 3; i++) {
            c.rows[r][i] = a.rows[r][i] + (b.rows[r][i] - a.rows[r][i]) * share;
            length += c.rows[r][i] * c.rows[r][i];
        }
        length = std::sqrt(length);
        for (int i = 0; i < 3; i++) c.rows[r][i] /= length;
    }
    return c;
}

float Share() {
    float share = std::chrono::duration<float>(Clock::now() - g_last_tick) / std::chrono::duration<float>(kTick);
    return std::clamp(share, 0.0f, 1.0f);
}

}  // namespace

namespace sr {

bool BetweenCutsceneTicks() {
    auto now = Clock::now();
    if (!R8(SYM_CutsceneOn)) {
        g_next_tick = now;
        g_between = false;
        g_ticked = false;
        return false;
    }
    g_between = now < g_next_tick;
    if (!g_between) {
        g_last_tick = now;
        g_next_tick = now - g_next_tick > kTick * kMostBehind ? now + kTick : g_next_tick + kTick;
    }
    return g_between;
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(Frame_Build));

// every cutscene frame draws the camera between its last two ticks, a tick behind
PPC_FUNC(GUEST(Frame_Build)) {
    if (!R8(SYM_CutsceneOn)) {
        GUEST_ORIG(Frame_Build)(ctx, base);
        return;
    }
    if (!g_between) {
        Camera now = ReadCamera();
        g_before = g_ticked ? g_after : now;
        g_after = now;
        g_ticked = true;
    }
    WriteCamera(Blend(g_before, g_after, Share()));
    GUEST_ORIG(Frame_Build)(ctx, base);
    WriteCamera(g_after);
}
