// Unlocked frame rate: the game's limiter sleeps until a frame has taken FrameTimeMin, 1/120 s in menus and two
// Havok steps (1/30 s) in play (82201668, 82370A68); with no floor only MAX FRAME RATE paces the frame. The long
// frame clamp at 827AA6DC stays, the game still steps by the frame time it measures.
#include "xdk/hle.h"

PPC_EXTERN_FUNC(GUEST_ORIG(Frame_Limit));

PPC_FUNC(GUEST(Frame_Limit)) {
    kernel::W32(SYM_FrameTimeMin, 0);  // 0.0f
    GUEST_ORIG(Frame_Limit)(ctx, base);
}
