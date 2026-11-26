// Unlocked frame rate: the game's limiter sleeps until a frame has taken FrameTimeMin, 1/120 s in menus and two
// Havok steps (1/30 s) in play (82201668, 82370A68); with no floor only MAX FRAME RATE paces the frame. The long
// frame clamp at 827AA6DC stays, the game still steps by the frame time it measures.
#include <bit>

#include "common/cutscene_ticks.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr float kHeldFrame = 1e-6f;  // seconds; 0 would divide by zero where the game takes 1 / frame time

// a frame between cutscene ticks: the next tick measures its time, the game steps by next to none now
void HoldTime() {
    uint32_t held = std::bit_cast<uint32_t>(kHeldFrame);
    W32(SYM_FrameTime, held);
    W32(SYM_FrameTimeRaw, held);
    W32(SYM_FrameTimeUnscaled, held);
    W32(SYM_FrameCount, R32(SYM_FrameCount) + 1);  // 82255FD0 caches Havok's time per frame by it
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Frame_Limit));

PPC_FUNC(GUEST(Frame_Limit)) {
    W32(SYM_FrameTimeMin, 0);  // 0.0f
    if (sr::BetweenCutsceneTicks()) {
        HoldTime();
        return;
    }
    GUEST_ORIG(Frame_Limit)(ctx, base);
}
