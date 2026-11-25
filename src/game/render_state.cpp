#include "game/render_state.h"

using namespace kernel;

namespace {

// render state (RenderState): the projection's rows at +0x90, built by 82630868
constexpr uint32_t kStateProjection = 0x90;
// the thread block r13 points at: the device the thread draws with, a command buffer's while recording
constexpr uint32_t kThreadDevice = 0x1E08;

}  // namespace

namespace sr {

uint32_t ThreadDevice(const PPCContext& ctx) { return R32(R32(uint32_t(ctx.r[13])) + kThreadDevice); }

// row vectors: ndc x = m00 * x / z + m20, ndc depth = m22 + m32 / z with w = z
bool ReadProjection(uint32_t state, gpu::OcclusionArgs& a) {
    auto m = [&](uint32_t row, uint32_t col) { return GF(state + kStateProjection + (row * 4 + col) * 4); };
    if (m(0, 0) == 0 || m(1, 1) == 0 || m(2, 3) != 1 || m(3, 3) != 0) return false;
    a.proj[0] = 1 / m(0, 0);
    a.proj[1] = 1 / m(1, 1);
    a.proj[2] = m(2, 0);
    a.proj[3] = m(2, 1);
    a.m22 = -m(2, 2);
    a.m32 = m(3, 2);
    return true;
}

}  // namespace sr
