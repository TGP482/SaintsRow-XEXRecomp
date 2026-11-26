// Motion vectors for TAA. The base pass (82191328, recorded into a command buffer on a job thread) hands over its
// camera as it starts; the scene ends before 82515DC0 draws the distortion and particles over it and resolves it, so
// TAA runs over the opaque, lit and translucent scene.
#include <cstdint>

#include "common/settings.h"
#include "d3d/motion.h"
#include "game/render_state.h"

using namespace kernel;

namespace {

// render state (RenderState): the view at +0x50 (82630768), the projection at +0x90 (82630868), 4x4 each
constexpr uint32_t kStateView = 0x50;
constexpr uint32_t kStateProjection = 0x90;

void ReadMatrix(uint32_t at, float out[16]) {
    for (uint32_t i = 0; i < 16; i++) out[i] = GF(at + i * 4);
}

}  // namespace

// the base pass with its fog range set, before its list
void MotionPassStart(PPCContext& ctx, uint8_t*) {
    if (!sr::Motion()) return;
    uint32_t state = uint32_t(CallGuest(ctx, SYM_RenderState, {}));
    if (!state) return;
    gpu::MotionCamera c;
    ReadMatrix(state + kStateView, c.view);
    ReadMatrix(state + kStateProjection, c.proj);
    d3d::MotionBegin(sr::ThreadDevice(ctx), c);
}

// the scene before 82515DC0
void MotionSceneEnd(PPCContext& ctx, uint8_t*) {
    if (sr::Motion()) d3d::SceneEnd(sr::ThreadDevice(ctx));
}
