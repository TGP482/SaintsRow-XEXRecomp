// AMBIENT OCCLUSION over the world only. The base pass (82191328, recorded into a command buffer on a job thread) walks
// the opaque list once; with occlusion on its loop walks it twice: first without the characters (the human items
// 82195330 builds), then the occlusion goes in over the world's depth, then the characters alone. They and every later
// pass (the lights' and the translucent list) land on top. Running the whole pass twice cleared the stencil the world
// wrote, which the later passes mask by. The fog is linear over view distance, as 8218CDE8 hands it to the shaders.
#include <algorithm>
#include <cstdint>

#include "common/settings.h"
#include "d3d/occlusion.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// opaque list entry, as the base pass loop walks it from its flags at +8
constexpr uint32_t kEntryItemBack = 8;
constexpr uint32_t kFirstEntryFlags = 0x838BFED0;  // the list at 0x838BFEC8, its count OpaqueCount
constexpr uint32_t kHumanVtable = 0x8205C070;  // the human item, built only by 82195330
// render state (RenderState): the projection's rows at +0x90, built by 82630868
constexpr uint32_t kStateProjection = 0x90;
// the thread block r13 points at: the device the thread draws with, a command buffer's while recording
constexpr uint32_t kThreadDevice = 0x1E08;

enum class Phase { All, World, Characters };
thread_local Phase t_phase = Phase::All;

uint32_t Rgb(float r, float g, float b) {
    auto byte = [](float v) { return uint32_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return byte(r) << 16 | byte(g) << 8 | byte(b);
}

// fogged share = strength * saturate((distance - start) / (end - start)), the strength folded into the colour
void ReadFog(gpu::OcclusionArgs& a) {
    if (!R8(SYM_FogOn)) return;
    float start = GF(SYM_FogStart);
    float range = GF(SYM_FogEnd) - start;
    if (range <= 0) return;
    float strength = GF(SYM_FogStrength);
    a.fog_scale = 1 / range;
    a.fog_bias = -start / range;
    float r = GF(SYM_FogColour) * strength;
    float g = GF(SYM_FogColour + 4) * strength;
    float b = GF(SYM_FogColour + 8) * strength;
    a.fog_colour = Rgb(r, g, b);
}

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

void MarkOcclusion(PPCContext& ctx, uint32_t method) {
    gpu::OcclusionArgs a;
    a.method = method;
    uint32_t state = uint32_t(CallGuest(ctx, SYM_RenderState, {}));
    if (!state || !ReadProjection(state, a)) return;
    ReadFog(a);
    d3d::Occlusion(R32(R32(uint32_t(ctx.r[13])) + kThreadDevice), a);
}

}  // namespace

// before the base pass loop
void BasePassStart(PPCContext&, uint8_t*) {
    t_phase = sr::Get().ambient_occlusion == gpu::kAoOff ? Phase::All : Phase::World;
}

// after the base pass loop: true walks the list again from its first entry, r31 the index and r28 its flags
bool BasePassEnd(PPCContext& ctx, uint8_t*) {
    if (t_phase != Phase::World) {
        t_phase = Phase::All;
        return false;
    }
    MarkOcclusion(ctx, sr::Get().ambient_occlusion);
    if (int32_t(R32(SYM_OpaqueCount)) <= 0) {
        t_phase = Phase::All;
        return false;
    }
    t_phase = Phase::Characters;
    ctx.r[31] = 0;
    ctx.r[28] = kFirstEntryFlags;
    return true;
}

// the base pass loop's head, r28 the entry's flags: false skips the entry
bool BasePassEntry(PPCContext& ctx, uint8_t*) {
    if (t_phase == Phase::All) return true;
    uint32_t item = R32(uint32_t(ctx.r[28]) - kEntryItemBack);
    bool human = item && R32(item) == kHumanVtable;
    return human == (t_phase == Phase::Characters);
}
