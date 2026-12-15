#pragma once
#include <bit>
#include <cstdint>

#include "gpu/state.h"

// Ambient occlusion and the volumetric clouds reach the renderer as a clear with a flag no D3DCLEAR value uses, so they
// stay in order with the draws, recorded command buffers included; their arguments ride in the clear's colour, depth,
// stencil and rect
namespace gpu {

constexpr uint32_t kClearOcclusion = 0x100;
constexpr uint32_t kClearOcclusionScene = 0x200;  // RTAO traces the world drawn from here to the occlusion
// volumetric clouds over the sky drawn so far, its method the CloudViewAt slot
constexpr uint32_t kClearClouds = 0x800000;
// SHADOW FILTERING on the bound stencil volume mask, its method the CloudViewAt slot whose sun is in view space
constexpr uint32_t kClearShadowMask = 0x400000;
// the sun shadow cascades of the SunCascadesAt slot its method names: the sun map's receivers read them from here
constexpr uint32_t kClearSunCascades = 0x200000;
// a sun map run begins, its method 1 past the first, which holds its edge lower
constexpr uint32_t kClearSunMapRun = 0x100000;

// the AMBIENT OCCLUSION setting
enum : uint32_t { kAoOff = 0, kAoSsao = 1, kAoGtao = 2, kAoRtao = 3 };

struct OcclusionArgs {
    float proj[4] = {};  // 1 / x scale, 1 / y scale, x and y centre: view x = (ndc x - centre) / scale * distance
    float m22 = 0;       // view distance = m32 / (ndc depth + m22)
    float m32 = 0;
    float fog_scale = 0;  // the fogged share = saturate(scale * view distance + bias)
    float fog_bias = 0;
    uint32_t fog_colour = 0;  // 0xRRGGBB, times the fog's strength
    uint32_t method = 0;      // kAo*
};

// volumetric clouds, from the renderer's view space; their world's z is up
struct CloudView {
    float to_world[12] = {};  // rows taking a view direction into the world, three floats each and one unused
    float sun[4] = {};        // toward the sun in the world, at night the moon
    float sun_colour[4] = {};
    float sky[4] = {};        // the camera's x, y and height in the world, the wind's seconds
    float haze[4] = {};       // the game's fog colour, the sky around them
};
// render thread: the view a kClearClouds marker names
CloudView CloudViewAt(uint32_t slot);

constexpr uint32_t kSunCascades = 3;
// the sharper sun maps drawn before the game's own, sharpest first
struct SunCascades {
    uint32_t count = 0;
    uint32_t bases[kSunCascades] = {};  // each map's resolve
    float uv[kSunCascades + 1][16] = {};  // each map's uv matrix as the game keeps it, the game's own map last
};
// render thread: the cascades a kClearSunCascades marker names
SunCascades SunCascadesAt(uint32_t slot);

inline void PackOcclusion(const OcclusionArgs& a, float color[4], float& z, uint32_t& stencil, Rect& r) {
    for (int i = 0; i < 4; i++) color[i] = a.proj[i];
    z = a.m32;
    stencil = std::bit_cast<uint32_t>(a.m22);
    r = {std::bit_cast<int32_t>(a.fog_scale), std::bit_cast<int32_t>(a.fog_bias), int32_t(a.fog_colour),
         int32_t(a.method)};
}

inline OcclusionArgs UnpackOcclusion(const float color[4], float z, uint32_t stencil, const Rect& r) {
    OcclusionArgs a;
    for (int i = 0; i < 4; i++) a.proj[i] = color[i];
    a.m32 = z;
    a.m22 = std::bit_cast<float>(stencil);
    a.fog_scale = std::bit_cast<float>(r.x1);
    a.fog_bias = std::bit_cast<float>(r.y1);
    a.fog_colour = uint32_t(r.x2);
    a.method = uint32_t(r.y2);
    return a;
}

}  // namespace gpu

namespace d3d {
// on the title's thread between the draws it goes after, over dev's bound colour and depth targets
void Occlusion(uint32_t dev, const gpu::OcclusionArgs& a);
// on the title's thread before the world's draws RTAO traces
void OcclusionScene(uint32_t dev);
// on the title's thread after the sky's draws
void VolumetricClouds(uint32_t dev, const gpu::OcclusionArgs& a, const gpu::CloudView& v);
// on the title's thread once the stencil volumes' mask is filled, before its resolve; only v.sun is read
void ShadowMask(uint32_t dev, const gpu::OcclusionArgs& a, const gpu::CloudView& v);
// on the title's thread once the cascades are resolved, before the game's own sun map
void SunCascadesDrawn(uint32_t dev, const gpu::SunCascades& c);
// on the title's thread before a sun map run binds its target
void SunMapRun(uint32_t dev, uint32_t level);
}  // namespace d3d
