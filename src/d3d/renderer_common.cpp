#include "d3d/renderer_common.h"

#include <wrl/client.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "common/settings.h"
#include "d3d/pass_hlsl.h"

namespace gpu {

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kSdrWhiteUnit = 0.08f;  // Windows' SDR white level: 1000 is 80 nits
constexpr float kMaxTextureEdge = 16384;  // Direct3D 12's and 11's

// Colour blind modes: Machado 2009 simulation at full severity, then Fidaner's daltonize, which moves the difference
// the eye loses into channels it still sees. Rows of protanopia, deuteranopia, tritanopia.
constexpr float kColourBlindSimulate[3][9] = {
    {0.152286f, 1.052583f, -0.204868f, 0.114503f, 0.786281f, 0.099216f, -0.003882f, -0.048116f, 1.051998f},
    {0.367322f, 0.860646f, -0.227968f, 0.280085f, 0.672501f, 0.047413f, -0.011820f, 0.042940f, 0.968881f},
    {1.255528f, -0.076749f, -0.178779f, -0.078411f, 0.930809f, 0.147602f, 0.004733f, 0.691367f, 0.303900f},
};
constexpr float kColourBlindShift[3][9] = {
    {0, 0, 0, 0.7f, 1, 0, 0.7f, 0, 1},
    {0, 0, 0, 0.7f, 1, 0, 0.7f, 0, 1},
    {1, 0, 0.7f, 0, 1, 0.7f, 0, 0, 0},
};

float Channel(uint32_t rgb, uint32_t shift) { return float(rgb >> shift & 0xFF) / 255.0f; }

// the game's 2x2 compare (getWeights, four half texel taps, set greater equal against its receiver) gives the
// filter's lit share in every component, which the game's blend by the weights then keeps
struct ShadowHooks final : ShaderHooks {
    std::string Compare(const CompareSite& c) const override {
        uint8_t mode = c.flags & (kShadowSoft | kShadowPcss);
        if (!mode && !(c.flags & kShadowCascades)) return {};
        std::string at = c.coords + ".xy, " + c.value + ", ShadowSlope(float3(" + c.coords + ".xy, " + c.value + "))";
        char lit[320];
        if (mode == kShadowPcss) {
            std::snprintf(lit, sizeof(lit), "ShadowPcss(t%u, %s, %s, %.9g, float2(%.9g, %.9g))", c.texture,
                          c.sampler.c_str(), at.c_str(), kPcssSpread, kPcssMin, kPcssMax);
        } else if (mode == kShadowSoft) {
            std::snprintf(lit, sizeof(lit), "ShadowSoft(t%u, %s, %s, %.9g, 0)", c.texture, c.sampler.c_str(),
                          at.c_str(), kSoftRadius);
        } else {
            std::snprintf(lit, sizeof(lit), "ShadowPcf(t%u, %s, %s.xy, %s)", c.texture, c.sampler.c_str(),
                          c.coords.c_str(), c.value.c_str());
        }
        if (!(c.flags & kShadowCascades)) return std::string(lit) + ".xxxx";
        uint32_t code = mode == kShadowPcss ? 2 : mode == kShadowSoft ? 1 : 0;
        double r[3] = {kSoftRadius, 0, 0};
        if (code == 2) {
            r[0] = kPcssSpread;
            r[1] = kPcssMin;
            r[2] = kPcssMax;
        }
        std::snprintf(lit, sizeof(lit), "SunCascades(t%u, %s, %s, %s, %u, float3(%.9g, %.9g, %.9g)).xxxx", c.texture,
                      c.sampler.c_str(), c.coords.c_str(), c.value.c_str(), code, r[0], r[1], r[2]);
        return lit;
    }
    std::string Helpers() const override { return kShadowHlsl; }
};
const ShadowHooks g_shadow_hooks;

}  // namespace

bool FindOutput(IDXGIFactory4* factory, HMONITOR mon, DXGI_OUTPUT_DESC1& desc) {
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; a++) {
        ComPtr<IDXGIOutput> output;
        for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; o++) {
            ComPtr<IDXGIOutput6> output6;
            if (FAILED(output.As(&output6)) || FAILED(output6->GetDesc1(&desc))) continue;
            if (desc.Monitor == mon) return true;
        }
    }
    return false;
}

float SdrWhiteNits(HMONITOR mon) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    UINT32 path_count = 0;
    UINT32 mode_count = 0;
    if (!GetMonitorInfoW(mon, &info)) return kDefaultPaperNits;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS) {
        return kDefaultPaperNits;
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
    LONG queried = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(),
                                      nullptr);
    if (queried != ERROR_SUCCESS) return kDefaultPaperNits;
    for (UINT32 i = 0; i < path_count; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = paths[i].sourceInfo.adapterId;
        source.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
        if (std::wcscmp(source.viewGdiDeviceName, info.szDevice) != 0) continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
        white.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        white.header.size = sizeof(white);
        white.header.adapterId = paths[i].targetInfo.adapterId;
        white.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&white.header) != ERROR_SUCCESS) break;
        return float(white.SDRWhiteLevel) * kSdrWhiteUnit;
    }
    return kDefaultPaperNits;
}

std::array<float, 9> ColourBlindMatrix(uint32_t mode) {
    const float* sim = kColourBlindSimulate[mode - 1];
    const float* shift = kColourBlindShift[mode - 1];
    std::array<float, 9> m{};
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) {
            float lost = 0;
            for (int k = 0; k < 3; k++) lost += shift[r * 3 + k] * (float(k == c) - sim[k * 3 + c]);
            m[r * 3 + c] = float(r == c) + lost;
        }
    }
    return m;
}

void OcclusionConstants(const OcclusionArgs& a, const DrawConstants& d, const RECT& rect, uint32_t w, uint32_t h,
                        float c[kAoConstants]) {
    // a pixel centre's host ndc back through the viewport to the title's
    float nx = 2.0f / float(w) / d.ndc_scale[0];
    float ny = -2.0f / float(h) / d.ndc_scale[1];
    float ox = (-1 - d.ndc_offset[0]) / d.ndc_scale[0];
    float oy = (1 - d.ndc_offset[1]) / d.ndc_scale[1];
    float zs = d.ndc_scale[2];
    float zo = d.ndc_offset[2];
    float vw = float(rect.right - rect.left);
    float vh = float(rect.bottom - rect.top);
    const float out[kAoConstants] = {a.proj[0], a.proj[1], a.proj[2], a.proj[3],
                                     -a.m32 * zs, 1 - zo + a.m22 * zs, 0, 0,
                                     nx, ny, ox, oy,
                                     float(rect.left), float(rect.top), vw, vh,
                                     kAoRadius, kAoMaxSpan * vh, 0, 0,
                                     a.fog_scale, a.fog_bias, 0, 0,
                                     Channel(a.fog_colour, 16), Channel(a.fog_colour, 8), Channel(a.fog_colour, 0), 0};
    std::memcpy(c, out, sizeof(out));
}

const ShaderHooks& ShadowFilterHooks() { return g_shadow_hooks; }

namespace {

// m^-1 by Gauss Jordan, row major; false when singular
bool Invert(const double m[4][4], double out[4][4]) {
    double a[4][8];
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            a[r][c] = m[r][c];
            a[r][c + 4] = r == c ? 1 : 0;
        }
    }
    for (int c = 0; c < 4; c++) {
        int pivot = c;
        for (int r = c + 1; r < 4; r++) {
            if (std::abs(a[r][c]) > std::abs(a[pivot][c])) pivot = r;
        }
        if (std::abs(a[pivot][c]) < 1e-12) return false;
        std::swap(a[c], a[pivot]);
        double inv = 1 / a[c][c];
        for (double& v : a[c]) v *= inv;
        for (int r = 0; r < 4; r++) {
            if (r == c) continue;
            double f = a[r][c];
            for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k];
        }
    }
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) out[r][c] = a[r][c + 4];
    }
    return true;
}

// the game keeps row vector matrices, p * m: the receivers' rows are its columns
void Columns(const float m[16], double out[4][4]) {
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) out[r][c] = m[c * 4 + r];
    }
}

}  // namespace

bool CascadeRows(const SunCascades& c, float rows[kCascadeRows][4]) {
    double own[4][4];
    double inverse[4][4];
    Columns(c.uv[kSunCascades], own);
    if (!Invert(own, inverse)) return false;
    for (uint32_t i = 0; i < kSunCascades; i++) {
        double m[4][4];
        Columns(c.uv[i], m);
        for (int r = 0; r < 4; r++) {
            for (int k = 0; k < 4; k++) {
                double v = 0;
                for (int j = 0; j < 4; j++) v += m[r][j] * inverse[j][k];
                rows[i * 4 + r][k] = float(v);
            }
        }
    }
    rows[kCascadeRows - 1][0] = std::bit_cast<float>(c.count);
    return true;
}

float TargetScale(bool depth, uint32_t width, float scale, uint32_t level) {
    if (!SunMapTarget(depth, width)) return scale;
    float sun = scale * float(sr::Get().shadow_resolution) / float(kSunMapSide) / float(1u << level);
    return std::min(std::max(sun, scale), kMaxTextureEdge / float(kSunMapSide));
}

float Halton(uint32_t i, uint32_t b) {
    float f = 1;
    float r = 0;
    for (; i; i /= b) {
        f /= float(b);
        r += f * float(i % b);
    }
    return r;
}

bool SameViewport(const RayDraw& a, const RayDraw& b) {
    bool scale = std::equal(a.ndc_scale, a.ndc_scale + 2, b.ndc_scale);
    return scale && std::equal(a.ndc_offset, a.ndc_offset + 2, b.ndc_offset);
}

// byte order keeps all ones
uint32_t StripTriangles(const DrawArgs& a, uint32_t count, bool cut) {
    if (!cut || !a.indices) return count > 2 ? count - 2 : 0;
    uint32_t size = a.index32 ? 4 : 2;
    uint32_t triangles = 0;
    uint32_t run = 0;
    for (uint32_t i = 0; i < a.count; i++) {
        const uint8_t* p = a.indices + i * size;
        bool restart = p[0] == 0xFF && p[1] == 0xFF && (size == 2 || (p[2] == 0xFF && p[3] == 0xFF));
        run = restart ? 0 : run + 1;
        if (run >= 3) triangles++;
    }
    return triangles;
}

}  // namespace gpu

bool sr::HdrDisplay() { return gpu::g_hdr_display; }
