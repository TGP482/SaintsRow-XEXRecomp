// Sun shadow cascades past 1x SHADOWS draw distance. Sharper maps are drawn first at 1x, 2x and 4x the stock reach
// while below the distance, each from the casters within its reach into its own resolve. The game's own run comes
// last, so its matrices stay the receivers', which the renderer reprojects into the sharper maps.
// The 1x map keeps the game's fit to its trees, up to the 32 it takes. That fit follows the view, the trees and the
// sun, which made the coarse texels of the far maps crawl over distant trees. So those are fixed in size, move in
// whole texels and turn only once the sun has moved far enough.
#include <algorithm>
#include <bit>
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
constexpr uint32_t kCasterCasts = 20;  // bit 0
// a caster object's type and world box
constexpr uint32_t kObjectType = 4;
constexpr uint32_t kTree = 4;
constexpr uint32_t kObjectBoxMin = 0x3C;
constexpr uint32_t kObjectBoxMax = 0x48;
// the thread block r13 points at: its render context, whose sun map uv matrix ShadowMap_Fit writes
constexpr uint32_t kThreadContext = 0x1E0C;
constexpr uint32_t kContextSunMatrix = 0x1370;
constexpr uint32_t kMatrixBytes = 64;
constexpr uint32_t kDepthBiasBytes = 8;
constexpr uint32_t kTextureBytes = 0x34;
constexpr uint32_t kFetchBase = 4;  // the texture's fetch constant dword 1, the base from bit 12
constexpr uint32_t kBaseMask = 0xFFFFF000;
constexpr float kStockReach = 60;  // R_tree_shadow_dist
constexpr uint32_t kFitTrees = 32;  // ShadowMap_Fit merges the rest in an order that changes between frames
constexpr uint32_t kMaxCascades = gpu::kSunCascades;

// the far maps, in metres
constexpr float kDistanceScale = 0.7697514f;  // on every distance the game measures (821287B0)
constexpr float kCasterRoom = 40;  // around the reach, for a step and the casters across its edge
constexpr float kDepth = 16000;  // the half used reaches past everything in view
constexpr float kSelfShadow = 6;  // a far tree's own depth, which would speckle it
constexpr float kSnap = 32;  // steps across a map, each whole texels at every SHADOW RESOLUTION
constexpr float kSunHeld = 0.99996f;  // cosine of half a degree

struct Vec {
    float x = 0;
    float y = 0;
    float z = 0;
};

Vec GV(uint32_t va) { return {GF(va), GF(va + 4), GF(va + 8)}; }

float Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec Cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

Vec Unit(Vec a) {
    float length = std::sqrt(Dot(a, a));
    return {a.x / length, a.y / length, a.z / length};
}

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

uint32_t g_resolve_to = 0;  // the texture a cascade's run resolves to, 0 for the game's own
Vec g_sun = {0, 1, 0};  // toward the sun, as the far maps hold it

// leaves out the casters whose box lies further than reach across the sun from the eye; their flags go in hidden.
// The trees still cast are counted
uint32_t HideBeyond(float reach, Vec eye, Vec sun, std::vector<Hidden>& hidden) {
    uint32_t count = R32(SYM_ShadowCasterCount);
    uint32_t trees = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t entry = SYM_ShadowCasters + i * kCasterSize;
        uint32_t object = R32(entry);
        Vec lo = GV(object + kObjectBoxMin);
        Vec hi = GV(object + kObjectBoxMax);
        Vec half = {(hi.x - lo.x) / 2, (hi.y - lo.y) / 2, (hi.z - lo.z) / 2};
        Vec to = Sub({lo.x + half.x, lo.y + half.y, lo.z + half.z}, eye);
        float along = Dot(to, sun);
        float across = std::sqrt(std::max(Dot(to, to) - along * along, 0.0f));
        uint32_t flags = R32(entry + kCasterSkip);
        if (across <= reach + std::sqrt(Dot(half, half))) {
            trees += R32(object + kObjectType) == kTree && (R32(entry + kCasterCasts) & 1) && !(flags & 1);
            continue;
        }
        hidden.push_back({entry, flags});
        W32(entry + kCasterSkip, flags | 1);
    }
    return trees;
}

void ShowAgain(const std::vector<Hidden>& hidden) {
    for (const Hidden& h : hidden) W32(h.entry + kCasterSkip, h.flags);
}

void ReadMatrix(uint32_t va, float (&out)[16]) {
    for (uint32_t i = 0; i < 16; i++) out[i] = GF(va + i * 4);
}

// Where a cascade resolves to, physical. The renderers hold resolves by address and never write one to memory, so it
// takes none: a page of the game's own sun map, where no other texture begins.
uint32_t CascadeBase(uint32_t i) {
    uint32_t own = R32(R32(SYM_SunMapTexture) + XDK_Texture_FetchConstant + kFetchBase) & kBaseMask;
    return mem::PhysicalFromVirtual(own) + (i + 1) * mem::kPage;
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

uint32_t ThreadContext(PPCContext& ctx) { return R32(R32(uint32_t(ctx.r[13])) + kThreadContext); }

void WriteMatrix(uint32_t va, const float (&m)[4][4]) {
    for (uint32_t i = 0; i < 16; i++) W32(va + i * 4, std::bit_cast<uint32_t>(m[i / 4][i % 4]));
}

// in place of ShadowMap_Fit: a square around the eye across the held sun, in steps of whole texels
void FitAround(PPCContext& ctx, Vec eye, float reach) {
    float half = reach + kCasterRoom;
    Vec z = {-g_sun.x, -g_sun.y, -g_sun.z};
    Vec up = std::abs(z.y) < 0.99f ? Vec{0, 1, 0} : Vec{1, 0, 0};
    Vec x = Unit(Cross(up, z));
    Vec y = Cross(z, x);
    float step = 2 * half / kSnap;
    auto snapped = [&](Vec axis) { return std::round(Dot(eye, axis) / step) * step; };
    const float camera[4][4] = {
        {x.x / half, y.x / half, z.x / kDepth, 0},
        {x.y / half, y.y / half, z.y / kDepth, 0},
        {x.z / half, y.z / half, z.z / kDepth, 0},
        {-snapped(x) / half, -snapped(y) / half, 0.25f - Dot(eye, z) / kDepth, 1},
    };
    // clip to uv, the depth growing toward the sun, over the 0.5 some materials raise a receiver to
    float uv[4][4];
    for (int r = 0; r < 4; r++) {
        float w = camera[r][3];
        uv[r][0] = (w + camera[r][0]) / 2;
        uv[r][1] = (w - camera[r][1]) / 2;
        uv[r][2] = w - camera[r][2];
        uv[r][3] = w;
    }
    uv[3][2] += kSelfShadow / kDepth;
    WriteMatrix(SYM_SunCamera, camera);
    WriteMatrix(ThreadContext(ctx) + kContextSunMatrix, uv);
    W32(SYM_SunDepthBias, 0);
    W32(SYM_SunDepthBias + 4, 0);
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(ShadowMap_Fit));

// the render thread, before the recorders take the receivers' matrix
PPC_FUNC(GUEST(ShadowMap_Fit)) {
    uint32_t mult = sr::Get().shadow_distance;
    Vec sun = GV(SYM_SunLightDir);
    if (mult <= 1 || Dot(sun, sun) <= 0) {
        GUEST_ORIG(ShadowMap_Fit)(ctx, base);
        return;
    }
    sun = Unit(sun);
    if (Dot(sun, g_sun) < kSunHeld) g_sun = sun;
    FitAround(ctx, GV(uint32_t(CallGuest(ctx, SYM_RenderState, {}))), kStockReach * float(mult) / kDistanceScale);
}

// r6 the sun map's texture, before its resolve
void SunMapResolve(PPCContext& ctx, uint8_t*) {
    if (g_resolve_to) ctx.r[6] = g_resolve_to;
}

PPC_EXTERN_FUNC(GUEST_ORIG(ShadowMap_Draw));

PPC_FUNC(GUEST(ShadowMap_Draw)) {
    uint32_t mult = sr::Get().shadow_distance;
    uint32_t context = ThreadContext(ctx);
    uint32_t state = uint32_t(CallGuest(ctx, SYM_RenderState, {}));
    Vec eye = GV(state);
    Vec sun = GV(SYM_SunLightDir);
    gpu::SunCascades drawn;
    if (mult > 1 && Dot(sun, sun) > 0) {
        sun = Unit(sun);
        Saved camera(base, SYM_SunCamera, kMatrixBytes);
        Saved matrix(base, context + kContextSunMatrix, kMatrixBytes);
        Saved bias(base, SYM_SunDepthBias, kDepthBiasBytes);
        for (uint32_t i = 0, reach = 1; reach < mult && i < kMaxCascades; i++, reach *= 2) {
            uint32_t at = CascadeBase(i);
            std::vector<Hidden> hidden;
            uint32_t trees = HideBeyond(kStockReach * float(reach), eye, sun, hidden);
            FitAround(ctx, eye, kStockReach * float(reach));
            if (i == 0 && trees <= kFitTrees) GUEST_ORIG(ShadowMap_Fit)(ctx, base);  // keeps it without trees
            g_resolve_to = CascadeTexture(at);
            d3d::SunMapRun(sr::ThreadDevice(ctx), std::min(i, 1u));
            GUEST_ORIG(ShadowMap_Draw)(ctx, base);
            g_resolve_to = 0;
            ShowAgain(hidden);
            ReadMatrix(context + kContextSunMatrix, drawn.uv[i]);
            drawn.bases[i] = at;
            drawn.count = i + 1;
        }
        camera.Restore(base);
        matrix.Restore(base);
        bias.Restore(base);
        ReadMatrix(context + kContextSunMatrix, drawn.uv[kMaxCascades]);
    }
    d3d::SunCascadesDrawn(sr::ThreadDevice(ctx), drawn);
    d3d::SunMapRun(sr::ThreadDevice(ctx), std::min(drawn.count, 1u));
    GUEST_ORIG(ShadowMap_Draw)(ctx, base);
}
