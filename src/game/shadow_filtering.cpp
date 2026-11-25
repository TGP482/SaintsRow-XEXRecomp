// SHADOW FILTERING on the stencil volumes' shadows (characters, vehicles): 821929C8 or 82192850 fills their mask
// (82240810) and resolves it for the scene (82182960, 82647618); between the two the renderer filters it, marching
// toward the time of day's light for PCSS
#include <cstdint>

#include "common/settings.h"
#include "game/render_state.h"

using namespace kernel;

namespace {

// render state (RenderState): the camera's rows (right, up, forward) from +0xC, three floats each
constexpr uint32_t kStateRows = 0xC;
constexpr uint32_t kRowBytes = 12;

float Dot(uint32_t a, uint32_t b) { return GF(a) * GF(b) + GF(a + 4) * GF(b + 4) + GF(a + 8) * GF(b + 8); }

}  // namespace

void ShadowMaskDrawn(PPCContext& ctx, uint8_t*) {
    if (sr::Get().shadow_filter == sr::kFilterSharp) return;
    gpu::OcclusionArgs a;
    uint32_t state = uint32_t(CallGuest(ctx, SYM_RenderState, {}));
    if (!state || !sr::ReadProjection(state, a)) return;
    gpu::CloudView v;
    for (uint32_t row = 0; row < 3; row++) v.sun[row] = Dot(state + kStateRows + row * kRowBytes, SYM_SkyLight);
    d3d::ShadowMask(sr::ThreadDevice(ctx), a, v);
}
