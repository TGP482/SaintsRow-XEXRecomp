// what Saints Row's renderers share that no graphics API holds
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi1_6.h>

#include <array>
#include <atomic>
#include <cstdint>

#include "d3d/occlusion.h"
#include "gpu/shaders.h"
#include "gpu/state.h"

namespace gpu {

constexpr float kDefaultPaperNits = 200.0f;
constexpr float kDefaultPeakNits = 1000.0f;
constexpr float kMaxPeakNits = 4000.0f;  // brighter is a display without calibration reporting PQ's 10000

// the window's display shows HDR10, as the live renderer last found
inline std::atomic<bool> g_hdr_display{false};
// the DXGI output on monitor mon
bool FindOutput(IDXGIFactory4* factory, HMONITOR mon, DXGI_OUTPUT_DESC1& desc);
// Windows' SDR content brightness on monitor mon, in nits
float SdrWhiteNits(HMONITOR mon);

// mode 1 to 3: identity + shift * (identity - simulate)
std::array<float, 9> ColourBlindMatrix(uint32_t mode);

// alpha to mask: the console dithers it over 2x2 title pixels by the offsets in RB_COLORCONTROL bits 24 to 31, which
// host alpha to coverage leaves out, so the shader writes the coverage over the host samples (bits 9 to 12) itself.
// Bits for DrawConstants::alpha_func, 0 when off
constexpr uint32_t kAlphaDither = 0x100;
constexpr uint32_t kAlphaEdge = 0x4000;  // the coverage comes from the alpha test's edge

// a draw cut out by its alpha test alone, such as trees, which MSAA leaves jagged
inline bool AlphaCutout(const State& s) {
    constexpr float kCutoutRef = 3.5f / 255;  // the rest of the world is tested at 3 (82191328)
    uint32_t cc = s.Reg(kRbColorControl);
    uint32_t func = cc & 7;
    bool greater = func == 4 || func == 6;
    return (cc & 8) && greater && s.RegF(kRbAlphaRef) > kCutoutRef;
}

inline uint32_t AlphaDither(const State& s, uint32_t host_samples) {
    uint32_t cc = s.Reg(kRbColorControl);
    bool to_mask = (cc & 0x10) != 0;
    bool edge = !to_mask && host_samples > 1 && AlphaCutout(s);
    if (!to_mask && !edge) return 0;
    uint32_t dither = kAlphaDither | host_samples << 9 | (cc >> 24) << 16;
    return edge ? dither | kAlphaEdge : dither;
}

// HDR RENDERING's half float scene: colour not under 0 and alpha in 0 to 1, as the title's 8 bit target clamps them
constexpr uint32_t kAlphaFuncClamp = 0x80000000;

// under TAA's jitter the dither goes over host pixels and marks the motion target, so TAA averages each 2x2 quad back
constexpr uint32_t kAlphaDitherMarked = 0x2000;
inline uint32_t MarkAlphaDither(uint32_t alpha_func) {
    return alpha_func & kAlphaDither ? alpha_func | kAlphaDitherMarked : alpha_func;
}

// host pixels a screen pass reads its inputs back by to copy exactly; depth or stencil tested draws read where they
// cover, as the shadow mask they look up was drawn
inline float InputShift(const State& s, float scale) {
    bool whole_centres = !(s.Reg(kPaSuVtxCntl) & 1);
    bool tested = (s.Reg(kRbDepthControl) & 3) != 0;
    return whole_centres && !tested ? (scale - 1) / 2 : 0;
}

constexpr int kAoConstants = 56;  // kViewHlsl's b1
constexpr int kCloudConstantsAt = 28;  // where its CloudView starts
static_assert(kCloudConstantsAt + sizeof(CloudView) / sizeof(float) == kAoConstants, "kViewHlsl's CloudView");
constexpr float kAoRadius = 0.8f;    // world units, the engine's are metres
constexpr float kAoMaxSpan = 0.15f;  // of the view's height, the most one pixel's samples may cover

// kViewHlsl's b1: the draws map the title's ndc over the whole w x h target as d says, rect is the scissor; the host
// holds depth reversed, 1 - (ndc depth * zs + zo)
void OcclusionConstants(const OcclusionArgs& a, const DrawConstants& d, const RECT& rect, uint32_t w, uint32_t h,
                        float c[kAoConstants]);

constexpr float kMaskSoftRadius = 0.1f;  // world units, SHADOW FILTERING's soft and PCSS's without a caster found

// SHADOW FILTERING: tex_flags on a pixel shader's fetch of a depth resolve, which the sun's shadow map is
constexpr uint8_t kShadowSoft = 1;
constexpr uint8_t kShadowPcss = 2;
constexpr uint8_t kShadowCascades = 4;  // the sun map's receivers read the sharper maps too
// radii in uv, the same world size at every resolution: metres over the map's 960 texels of about 6.5 cm by the player
constexpr double kMetresToUv = 1 / (0.065 * 960);
constexpr double kSoftRadius = 0.022 * kMetresToUv;
// PCSS: penumbra uv per unit of depth past the blockers (sun radius times the map's ~1.25 uv per depth), 0.75 to 9 cm
constexpr double kPcssSpread = 0.02 * 1.25;
constexpr double kPcssMin = 0.0075 * kMetresToUv;
constexpr double kPcssMax = 0.09 * kMetresToUv;
// the soft and PCSS filters in place of the game's compare on a fetch flagged kShadowSoft or kShadowPcss
const ShaderHooks& ShadowFilterHooks();

// the sun shadow map's side, the game's only depth surface this wide (82186038)
constexpr uint32_t kSunMapSide = 960;
// SHADOW RESOLUTION: a target's host scale, the sun map's raised to the chosen side, its edge held lower past level 0
float TargetScale(bool depth, uint32_t width, float scale, uint32_t level = 0);
// the sun map's target, one per level
inline bool SunMapTarget(bool depth, uint32_t width) { return depth && width == kSunMapSide; }

// sun shadow cascades in the pixel shader's views: kShadowHlsl's rows, then a map per cascade
constexpr uint32_t kCascadeSlot = 28;
constexpr uint32_t kCascadeRows = kSunCascades * 4 + 1;  // four per cascade, then the count
static_assert(kSunCascades == 3 && kCascadeRows == 13, "kShadowHlsl's cascades");
// per cascade the rows taking the game's own map's uv, depth and 1 to its own, w last; false when it has no inverse
bool CascadeRows(const SunCascades& c, float rows[kCascadeRows][4]);

constexpr float kNoMotion = 32768;  // the drawn motion's clear, and an unmatched draw's: the depth is reprojected there
constexpr uint32_t kJitterPhases = 8;  // Halton 2 and 3, per output pixel a scene pixel covers

// Direct3D 11's and Vulkan's shader models, for their draws and the recorded pipelines they compile ahead
inline const wchar_t* DxbcProfile(ShaderStage stage) { return stage == ShaderStage::Vertex ? L"vs_5_0" : L"ps_5_0"; }
inline const wchar_t* SpirvProfile(ShaderStage stage) { return stage == ShaderStage::Vertex ? L"vs_6_0" : L"ps_6_0"; }

// the radical inverse of i in base b, 0 to 1
float Halton(uint32_t i, uint32_t b);

// RTAO: the world's triangles streamed out of its draws as host clip positions, each with the interpolator its alpha
// test reads, built into one scene a frame
inline std::atomic<bool> g_ray_tracing{false};
constexpr uint32_t kRayStride = 32;
constexpr uint64_t kRayVertices = 6ull << 20;  // 2M triangles, 192 MB
constexpr uint32_t kRayDraws = 4096;
constexpr uint32_t kDivideChunk = 65535 * 64;  // records one dispatch divides at most, one a thread
constexpr uint32_t kCasterBytes = 16;     // RayDraw::caster, as kAoHlsl's CasterHit reads it
constexpr uint32_t kStreamPosition = 1;  // RayDraw::stream, then kStreamPosition + 1 + n with interpolator n

// a draw RTAO streams out: its records, the viewport FillDrawConstants gave it and its caster: first record, the view
// of the texture its alpha test reads, the test's reference and compare, uv components from bit 4; always passes
// without a test
struct RayDraw {
    uint32_t count = 0;
    uint32_t stream = 0;
    bool alpha = false;
    float ndc_scale[3] = {};
    float ndc_offset[3] = {};
    uint32_t caster[4] = {0, 0, 0, 7};
};

// kDivideHlsl's b0
struct DivideConstants {
    uint32_t first;
    uint32_t count;
    float scale[2];
    float offset[2];
};
constexpr uint32_t kDivideConstants = sizeof(DivideConstants) / 4;

// draws whose records the same divide turns into view space
bool SameViewport(const RayDraw& a, const RayDraw& b);
// triangles a strip of count indices draws, restarting at all ones indices when cut
uint32_t StripTriangles(const DrawArgs& a, uint32_t count, bool cut);

// b5 of a motion draw
struct MotionConstants {
    float reproject[16];
    // 0 left to the depth's reprojection, 1 run over the previous constants, 2 its position held still in the world,
    // 3 held still on screen
    uint32_t prev;
    uint32_t unused[3];
};

}  // namespace gpu
