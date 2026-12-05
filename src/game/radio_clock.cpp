// The radio stations play on while nobody listens: each keeps its song's clock in whole milliseconds, stepped every
// frame by the frame time rounded up (82564888), and moves to the next song once the clock passes the song's length.
// Rounding up every frame runs the clock fast at high frame rates, so songs ended early; the clock here keeps the
// fraction for the next frame instead.
#include <bit>
#include <cmath>

#include "xdk/hle.h"

namespace {

constexpr double kMsPerSecond = 1000.0;

double g_carry = 0;  // milliseconds not yet given to the stations
double g_step = 0;   // whole milliseconds every station steps by this frame

}  // namespace

// the stations' update, once a frame
void RadioClockStep(PPCContext&, uint8_t*) {
    g_carry += std::bit_cast<float>(kernel::R32(SYM_FrameTimeRaw)) * kMsPerSecond;
    g_step = std::floor(g_carry);
    g_carry -= g_step;
}

// a station's step in place of the rounded up frame time
void RadioClockMs(PPCContext& ctx, uint8_t*) { ctx.f[1] = g_step; }
