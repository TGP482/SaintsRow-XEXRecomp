// VOLUMETRIC CLOUDS over the sky. Their marker goes in once the base pass is replayed (821929C8); the sky draws after
// it, where the stencil is still 0, and the renderer puts the clouds into the same pixels before the scene's next
// resolve, ahead of the lights (interiors clear the stencil for theirs). They are lit by the time of day's light, the
// sun or at night the moon (8214FD68), in the colour the sky draws the sun with (82153760), and by the game's fog
// colour around them. The clouds' world has z up, the game's has y up.
#include <algorithm>
#include <chrono>
#include <cstdint>

#include "common/settings.h"
#include "game/render_state.h"

using namespace kernel;

namespace {

// render state (RenderState): the camera's position at +0, its rows (right, up, forward) from +0xC, three floats each
constexpr uint32_t kStatePosition = 0;
constexpr uint32_t kStateRows = 0xC;
constexpr uint32_t kRowBytes = 12;

// a game direction or point with y up, as the clouds take it with z up
void ZUp(uint32_t at, float out[3]) {
    out[0] = GF(at);
    out[1] = GF(at + 8);
    out[2] = GF(at + 4);
}

// seconds of play the wind has blown, held while paused
float WindSeconds() {
    using Clock = std::chrono::steady_clock;
    static Clock::time_point last = Clock::now();
    static double seconds = 0;
    Clock::time_point now = Clock::now();
    double step = std::min(std::chrono::duration<double>(now - last).count(), 0.1);
    last = now;
    if (int32_t(R32(SYM_PauseDepth)) <= 0) seconds += step;
    return float(seconds);
}

// the colour the sky gives the sun, from the three float3 Sky_Colours writes on the stack
void SunColour(PPCContext& ctx, float out[3]) {
    constexpr uint32_t kOut = 16;
    constexpr uint32_t kFrame = kOut * 4;
    uint64_t sp = ctx.r[1];
    ctx.r[1] = sp - kFrame;
    uint32_t at = uint32_t(ctx.r[1]) + kOut;
    CallGuest(ctx, SYM_Sky_Colours, {at, at + kOut, at + kOut * 2});
    for (uint32_t i = 0; i < 3; i++) out[i] = GF(at + kOut + i * 4);
    ctx.r[1] = sp;
}

void ReadView(PPCContext& ctx, uint32_t state, gpu::CloudView& v) {
    for (uint32_t row = 0; row < 3; row++) ZUp(state + kStateRows + row * kRowBytes, v.to_world + row * 4);
    ZUp(SYM_SkyLight, v.sun);
    SunColour(ctx, v.sun_colour);
    ZUp(state + kStatePosition, v.sky);
    v.sky[3] = WindSeconds();
    for (uint32_t i = 0; i < 3; i++) v.haze[i] = GF(SYM_FogColour + i * 4);
}

}  // namespace

// the base pass once replayed, the sky still to draw
void SkyDrawn(PPCContext& ctx, uint8_t*) {
    if (!sr::Get().volumetric_clouds) return;
    gpu::OcclusionArgs a;
    uint32_t state = uint32_t(CallGuest(ctx, SYM_RenderState, {}));
    if (!state || !sr::ReadProjection(state, a)) return;
    gpu::CloudView v;
    ReadView(ctx, state, v);
    d3d::VolumetricClouds(sr::ThreadDevice(ctx), a, v);
}
