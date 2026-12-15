// Sun shadow cascades past 1x SHADOWS draw distance. The sun map is fitted to every shadow caster in view out to the draw
// distance, so far ones resize it as the view turns. Sharper maps are drawn first at 1x, 2x and 4x the stock reach
// while below the distance: each run leaves out the casters further across the sun than its reach, fits the map to
// the rest and draws them into its own resolve. The game's own run comes last, so its matrices stay the receivers',
// which the renderer reprojects into the sharper maps. Each map past the first is drawn at half the last's side.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "common/settings.h"
#include "game/render_state.h"
#include "kernel/memory.h"
#include "xdk/hle.h"
#include "xdk/layout.h"

using namespace kernel;

namespace {

// ShadowCasters entries: the object, then flags whose bit 0 leaves it out of the sun map
constexpr uint32_t kCasterSize = 36;
constexpr uint32_t kCasterSkip = 8;
// a caster object's world box
constexpr uint32_t kObjectBoxMin = 0x3C;
constexpr uint32_t kObjectBoxMax = 0x48;
// the thread block r13 points at: its render context, whose sun map uv matrix ShadowMap_Fit writes
constexpr uint32_t kThreadContext = 0x1E0C;
constexpr uint32_t kContextSunMatrix = 0x1370;
constexpr uint32_t kMatrixBytes = 64;
constexpr uint32_t kDepthRangeBytes = 8;
constexpr uint32_t kTextureBytes = 0x34;
constexpr uint32_t kFetchBase = 4;  // the texture's fetch constant dword 1, the base from bit 12
constexpr uint32_t kBaseMask = 0xFFFFF000;
constexpr float kStockReach = 60;  // R_tree_shadow_dist
constexpr uint32_t kMaxCascades = gpu::kSunCascades;
constexpr uint32_t kMapBytes = 960 * 960 * 4;

struct Vec {
    float x = 0;
    float y = 0;
    float z = 0;
};

Vec GV(uint32_t va) { return {GF(va), GF(va + 4), GF(va + 8)}; }

float Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec Sub(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }

// a guest span copied out and put back
struct Saved {
    uint32_t va = 0;
    std::vector<uint8_t> bytes;

    Saved(uint8_t* base, uint32_t at, uint32_t size) : va(at), bytes(base + at, base + at + size) {}
    void Restore(uint8_t* base) const { std::memcpy(base + va, bytes.data(), bytes.size()); }
};

// a caster left out of a cascade and its flags before
struct Hidden {
    uint32_t entry = 0;
    uint32_t flags = 0;
};

uint32_t g_bases[kMaxCascades] = {};  // each cascade's resolve, physical
uint32_t g_resolve_to = 0;  // the texture a cascade's run resolves to, 0 for the game's own

// leaves out the casters whose box lies further than reach across the sun from the eye; their flags go in hidden
void HideBeyond(float reach, Vec eye, Vec sun, std::vector<Hidden>& hidden) {
    uint32_t count = R32(SYM_ShadowCasterCount);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t entry = SYM_ShadowCasters + i * kCasterSize;
        uint32_t object = R32(entry);
        Vec lo = GV(object + kObjectBoxMin);
        Vec hi = GV(object + kObjectBoxMax);
        Vec half = {(hi.x - lo.x) / 2, (hi.y - lo.y) / 2, (hi.z - lo.z) / 2};
        Vec to = Sub({lo.x + half.x, lo.y + half.y, lo.z + half.z}, eye);
        float along = Dot(to, sun);
        float across = std::sqrt(std::max(Dot(to, to) - along * along, 0.0f));
        if (across <= reach + std::sqrt(Dot(half, half))) continue;
        uint32_t flags = R32(entry + kCasterSkip);
        hidden.push_back({entry, flags});
        W32(entry + kCasterSkip, flags | 1);
    }
}

void ShowAgain(const std::vector<Hidden>& hidden) {
    for (const Hidden& h : hidden) W32(h.entry + kCasterSkip, h.flags);
}

void ReadMatrix(uint32_t va, float (&out)[16]) {
    for (uint32_t i = 0; i < 16; i++) out[i] = GF(va + i * 4);
}

uint32_t CascadeBase(uint32_t i) {
    if (!g_bases[i]) g_bases[i] = mem::PhysicalFromVirtual(mem::AllocPhysical(kMapBytes, 0, 0, 0xFFFFFFFF, 4096));
    return g_bases[i];
}

// the game's sun map texture copied with its base at a cascade's resolve. The game's own stays as it is, base pass
// jobs bind it while the cascades draw
uint32_t CascadeTexture(uint32_t at) {
    static const uint32_t copy = mem::AllocSystem(kTextureBytes);
    std::memcpy(HostPtr(copy), HostPtr(R32(SYM_SunMapTexture)), kTextureBytes);
    uint32_t fetch = copy + XDK_Texture_FetchConstant + kFetchBase;
    W32(fetch, (R32(fetch) & ~kBaseMask) | at);
    return copy;
}

}  // namespace

// r6 the sun map's texture, before its resolve
void SunMapResolve(PPCContext& ctx, uint8_t*) {
    if (g_resolve_to) ctx.r[6] = g_resolve_to;
}

PPC_EXTERN_FUNC(GUEST_ORIG(ShadowMap_Draw));

PPC_FUNC(GUEST(ShadowMap_Draw)) {
    uint32_t mult = sr::Get().shadow_distance;
    uint32_t context = R32(R32(uint32_t(ctx.r[13])) + kThreadContext);
    uint32_t state = uint32_t(CallGuest(ctx, SYM_RenderState, {}));
    Vec eye = GV(state);
    Vec sun = GV(SYM_SunLightDir);
    float length = std::sqrt(Dot(sun, sun));
    gpu::SunCascades drawn;
    if (mult > 1 && length > 0) {
        sun = {sun.x / length, sun.y / length, sun.z / length};
        Saved camera(base, SYM_SunCamera, kMatrixBytes);
        Saved matrix(base, context + kContextSunMatrix, kMatrixBytes);
        Saved range(base, SYM_SunDepthRange, kDepthRangeBytes);
        for (uint32_t i = 0, reach = 1; reach < mult && i < kMaxCascades; i++, reach *= 2) {
            uint32_t at = CascadeBase(i);
            if (!at) break;
            std::vector<Hidden> hidden;
            HideBeyond(kStockReach * float(reach), eye, sun, hidden);
            CallGuest(ctx, SYM_ShadowMap_Fit, {});
            g_resolve_to = CascadeTexture(at);
            d3d::SunMapRun(sr::ThreadDevice(ctx), i);
            GUEST_ORIG(ShadowMap_Draw)(ctx, base);
            g_resolve_to = 0;
            ShowAgain(hidden);
            ReadMatrix(context + kContextSunMatrix, drawn.uv[i]);
            drawn.bases[i] = at;
            drawn.count = i + 1;
        }
        camera.Restore(base);
        matrix.Restore(base);
        range.Restore(base);
        ReadMatrix(context + kContextSunMatrix, drawn.uv[kMaxCascades]);
    }
    d3d::SunCascadesDrawn(sr::ThreadDevice(ctx), drawn);
    d3d::SunMapRun(sr::ThreadDevice(ctx), drawn.count);
    GUEST_ORIG(ShadowMap_Draw)(ctx, base);
}
