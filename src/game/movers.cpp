// Keyframed movers (doors and the like) follow their animation by a velocity: 82497F00 hands 8268C8C0 one over the
// frame time, then the frame's Havok steps (821FFAF0) run it for whole 1/60 s steps. Above 60 fps most frames step
// nothing and a stepping frame runs the velocity too long, so doors overshoot back and forth; it is made for the time
// Havok steps instead, keeping the share of the frame time Havok runs it for at 30 fps. The animation's clock adds
// whole ticks a frame, which drops more of each second the shorter the frames; the fraction carries over.
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr double kTicksPerSecond = 4800;  // 82497F98

}  // namespace

// after 82497FB0, r27 the whole ticks of f31 the frame time; every mover takes the frame's same ticks
void MoverTicks(PPCContext& ctx, uint8_t*) {
    static uint32_t frame = 0;
    static double carry = 0;
    static uint32_t ticks = 0;
    uint32_t now = R32(SYM_FrameCount);
    if (now != frame) {
        frame = now;
        carry += ctx.f[31] * kTicksPerSecond;
        ticks = uint32_t(carry);
        carry -= ticks;
    }
    ctx.r[27] = ticks;
}

// before 8268C8C0, f1 one over the frame time
bool MoverVelocity(PPCContext& ctx, uint8_t*) {
    double inverse = ctx.f[1];
    double scaled = GF(SYM_FrameTime);
    CallGuest(ctx, SYM_Havok_FrameTime, {});
    double stepped = ctx.f[1];
    if (stepped <= 0) return false;
    // Havok runs it for the scaled frame time at 30 fps, not the frame time
    ctx.f[1] = inverse * scaled / stepped;
    return true;
}
