// Unlocked frame rate: the game's limiter sleeps until a frame has taken FrameTimeMin, 1/120 s in menus and two
// Havok steps (1/30 s) in play (82201668, 82370A68); with no floor only MAX FRAME RATE paces the frame. The long
// frame clamp at 827AA6DC stays, the game still steps by the frame time it measures.
#include <bit>
#include <cmath>

#include "common/cutscene_ticks.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr float kHeldFrame = 1e-6f;  // seconds; 0 would divide by zero where the game takes 1 / frame time
constexpr uint32_t kTimes = 3;

const uint32_t* Times() {
    static const uint32_t at[kTimes] = {SYM_FrameTime, SYM_FrameTimeRaw, SYM_FrameTimeUnscaled};
    return at;
}

float g_held[kTimes] = {};  // what the frames held since the last tick measured, which the next tick steps by

// a frame between cutscene ticks: the limiter measured it as usual, the game steps by next to none now
void HoldTime() {
    for (uint32_t i = 0; i < kTimes; i++) {
        g_held[i] += std::bit_cast<float>(R32(Times()[i]));
        W32(Times()[i], std::bit_cast<uint32_t>(kHeldFrame));
    }
}

// a tick steps by its own time and the held frames' since the last one
void AddHeldTime() {
    float own = std::bit_cast<float>(R32(SYM_FrameTime));
    for (uint32_t i = 0; i < kTimes; i++) {
        float t = std::bit_cast<float>(R32(Times()[i])) + g_held[i];
        W32(Times()[i], std::bit_cast<uint32_t>(t));
        g_held[i] = 0;
    }
    // Frame_Limit gave GameMs this frame's ms, the held frames' were drawn over
    float total = std::bit_cast<float>(R32(SYM_FrameTime));
    long held_ms = std::lround(total * 1000.0f) - std::lround(own * 1000.0f);
    W32(SYM_GameMs, R32(SYM_GameMs) + uint32_t(held_ms));
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Frame_Limit));

PPC_FUNC(GUEST(Frame_Limit)) {
    W32(SYM_FrameTimeMin, 0);  // 0.0f
    bool held = sr::BetweenCutsceneTicks();
    GUEST_ORIG(Frame_Limit)(ctx, base);
    if (held) {
        HoldTime();
    } else {
        AddHeldTime();
    }
}
