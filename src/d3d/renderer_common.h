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
// three of the map's 960 texels: the same world size at every render scale
constexpr double kSoftRadius = 3.0 / 960;
// PCSS: penumbra uv per unit of depth past the blockers (sun radius times the map's ~1.25 uv per depth), 1 to 12 texels
constexpr double kPcssSpread = 0.02 * 1.25;
constexpr double kPcssMin = 1.0 / 960;
constexpr double kPcssMax = 12.0 / 960;
// the soft and PCSS filters in place of the game's compare on a fetch flagged kShadowSoft or kShadowPcss
const ShaderHooks& ShadowFilterHooks();

constexpr float kNoMotion = 32768;  // the drawn motion's clear, and an unmatched draw's: the depth is reprojected there
constexpr uint32_t kJitterPhases = 8;  // Halton 2 and 3, per output pixel a scene pixel covers

// Direct3D 11's and Vulkan's shader models, for their draws and the recorded pipelines they compile ahead
inline const wchar_t* DxbcProfile(ShaderStage stage) { return stage == ShaderStage::Vertex ? L"vs_5_0" : L"ps_5_0"; }
inline const wchar_t* SpirvProfile(ShaderStage stage) { return stage == ShaderStage::Vertex ? L"vs_6_0" : L"ps_6_0"; }

// the radical inverse of i in base b, 0 to 1
float Halton(uint32_t i, uint32_t b);

// b5 of a motion draw
struct MotionConstants {
    float reproject[16];
    // 0 left to the depth's reprojection, 1 run over the previous constants, 2 its position held still in the world,
    // 3 held still on screen
    uint32_t prev;
    uint32_t unused[3];
};

}  // namespace gpu
