// HLSL of the renderers' own passes
#pragma once

namespace gpu {

inline constexpr char kResolveHlsl[] = R"(
cbuffer R : register(b0) { float4 src_rect; float4 opts; float4 colour[3]; };
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    float2 t = float2(id & 1, id >> 1);
    o.p = float4(t.x * 2 - 1, 1 - t.y * 2, 0, 1);
    o.uv = src_rect.xy + t * src_rect.zw;
    return o;
}
#if MS
Texture2DMS<float4> img : register(t0);
#else
Texture2D<float4> img : register(t0);
SamplerState ls : register(s0);
#endif
#if FILTER
// the title's gamma ramp, read between its 256 entries
Texture2D<float4> ramp : register(t1);
float3 Ramp(float3 c) {
    float3 u = (saturate(c) * 255 + 0.5) / 256;
    float r = ramp.SampleLevel(ls, float2(u.r, 0.5), 0).r;
    float g = ramp.SampleLevel(ls, float2(u.g, 0.5), 0).g;
    float b = ramp.SampleLevel(ls, float2(u.b, 0.5), 0).b;
    return float3(r, g, b);
}
#endif
float4 ps(O i) : SV_Target {
    int2 at = int2(i.uv);
#if MS
    float4 c = 0;
    for (uint s = 0; s < uint(opts.x); s++) c += img.Load(at, s);
    c /= opts.x;
#elif FILTER
    float2 size;
    img.GetDimensions(size.x, size.y);
    float4 c = img.SampleLevel(ls, i.uv / size, 0);
#else
    float4 c = img.Load(int3(at, 0));
#endif
    // depth is held reversed
    c = opts.y != 0 ? 1 - c.xxxx : c;
    c.rgb *= opts.z != 0 ? opts.z : 1;
    c *= opts.w != 0 ? opts.w : 1;
#if FILTER
    if (colour[1].w > 0) c.rgb = Ramp(c.rgb);
#endif
    // colour[0].w: the rows hold a colour matrix, applied to linear colour
    if (colour[0].w > 0) {
        float3x3 m = float3x3(colour[0].xyz, colour[1].xyz, colour[2].xyz);
        c.rgb = pow(saturate(mul(m, pow(saturate(c.rgb), 2.2))), 1 / 2.2);
    }
    return c;
}
)";

// HDR10 output: the frame with the panel over it, its highlights stretched towards the display's peak
inline constexpr char kHdrHlsl[] = R"(
cbuffer P : register(b1) { float4 p0; float4 p1; };
Texture2D frame : register(t0);
Texture2D ui : register(t1);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = t;
    return o;
}
static const float3 kLum = float3(0.2126, 0.7152, 0.0722);
static const float3x3 k709To2020 = {0.6274, 0.3293, 0.0433, 0.0691, 0.9195, 0.0114, 0.0164, 0.0880, 0.8956};
// gamma 2.2 as SDR monitors show it; sRGB's linear toe lifts the darks, Windows decodes SDR with it (p0.z)
float3 to_linear(float3 c) {
    if (p0.z <= 0) return pow(c, 2.2);
    return lerp(c / 12.92, pow((c + 0.055) / 1.055, 2.4), step(0.04045, c));
}
// inverse Reinhard on luminance so hues keep: the brighter, the more it gains, white reaches most
float3 expand(float3 c, float most) {
    return c / (1 - dot(c, kLum) * (1 - 1 / most));
}
float3 pq(float3 nits) {
    float3 y = pow(saturate(nits / 10000), 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * y) / (1 + 18.6875 * y), 78.84375);
}
// p0: SDR white nits, peak nits, SDR output
float4 hdr10(O i) : SV_Target {
    int3 px = int3(i.p.xy, 0);
    float3 f = min(expand(to_linear(frame.Load(px).rgb), max(p0.y / p0.x, 1)) * p0.x, p0.y);
    float4 u = ui.Load(px);
    float3 panel = to_linear(u.a > 0 ? u.rgb / u.a : 0) * p0.x;
    return float4(pq(mul(k709To2020, lerp(f, panel, u.a))), 1);
}
)";

inline constexpr char kSmaaConfig[] = R"(
cbuffer P : register(b1) { float4 metrics; };
#define SMAA_RT_METRICS metrics
#define SMAA_CUSTOM_SL
#define SMAA_THRESHOLD 0.05
#define SMAA_MAX_SEARCH_STEPS 16
#define SMAA_MAX_SEARCH_STEPS_DIAG 8
#define SMAA_CORNER_ROUNDING 25
SamplerState LinearSampler : register(s0);
SamplerState PointSampler : register(s1);
#define SMAATexture2D(tex) Texture2D tex
#define SMAATexturePass2D(tex) tex
#define SMAASampleLevelZero(tex, coord) tex.SampleLevel(LinearSampler, coord, 0)
#define SMAASampleLevelZeroPoint(tex, coord) tex.SampleLevel(PointSampler, coord, 0)
#define SMAASampleLevelZeroOffset(tex, coord, offset) tex.SampleLevel(LinearSampler, coord, 0, offset)
#define SMAASample(tex, coord) tex.Sample(LinearSampler, coord)
#define SMAASamplePoint(tex, coord) tex.Sample(PointSampler, coord)
#define SMAASampleOffset(tex, coord, offset) tex.Sample(LinearSampler, coord, offset)
#define SMAAGather(tex, coord) tex.Gather(LinearSampler, coord, 0)
#define SMAA_FLATTEN [flatten]
#define SMAA_BRANCH [branch]
)";

// after kSmaaHlsl: edges from the frame's luma, blend weights from edges, area and search, then the frame blended
inline constexpr char kSmaaPasses[] = R"(
Texture2D tex0 : register(t0);
Texture2D tex1 : register(t1);
Texture2D tex2 : register(t2);
struct SmaaEdgeV { float4 p : SV_Position; float2 uv : TEXCOORD0; float4 o[3] : TEXCOORD1; };
struct SmaaWeightV { float4 p : SV_Position; float2 uv : TEXCOORD0; float2 pix : TEXCOORD1; float4 o[3] : TEXCOORD2; };
struct SmaaBlendV { float4 p : SV_Position; float2 uv : TEXCOORD0; float4 o : TEXCOORD1; };
float4 corner(uint id, out float2 uv) {
    uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
SmaaEdgeV vs_edges(uint id : SV_VertexID) {
    SmaaEdgeV o;
    o.p = corner(id, o.uv);
    SMAAEdgeDetectionVS(o.uv, o.o);
    return o;
}
SmaaWeightV vs_weights(uint id : SV_VertexID) {
    SmaaWeightV o;
    o.p = corner(id, o.uv);
    SMAABlendingWeightCalculationVS(o.uv, o.pix, o.o);
    return o;
}
SmaaBlendV vs_blend(uint id : SV_VertexID) {
    SmaaBlendV o;
    o.p = corner(id, o.uv);
    SMAANeighborhoodBlendingVS(o.uv, o.o);
    return o;
}
float4 smaa_edges(SmaaEdgeV i) : SV_Target { return float4(SMAALumaEdgeDetectionPS(i.uv, i.o, tex0), 0, 0); }
float4 smaa_weights(SmaaWeightV i) : SV_Target { return SMAABlendingWeightCalculationPS(i.uv, i.pix, i.o, tex0, tex1, tex2, 0); }
float4 smaa_blend(SmaaBlendV i) : SV_Target { return SMAANeighborhoodBlendingPS(i.uv, i.o, tex0, tex1); }
)";

// Context::Blit: taps per axis averaged, colour times mul, sRGB encoded when asked
inline constexpr char kBlitHlsl[] = R"(
cbuffer P : register(b1) { float4 uvrect; float4 opts; };
Texture2D<float4> img : register(t0);
SamplerState ls : register(s0);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = uvrect.xy + t * uvrect.zw;
    return o;
}
float4 blit(O i) : SV_Target {
    int n = max(int(opts.z), 1);
    float2 px = fwidth(i.uv);
    float4 c = 0;
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) c += img.SampleLevel(ls, i.uv + px * ((float2(x, y) + 0.5) / n - 0.5), 0);
    c /= n * n;
    c.rgb *= opts.w;
    float3 l = saturate(c.rgb);
    if (opts.x > 0) c.rgb = lerp(1.055 * pow(l, 1 / 2.4) - 0.055, l * 12.92, step(l, 0.0031308));
    return float4(c.rgb, opts.y > 0 ? c.a : 1);
}
)";

// RTAO's records' host clip positions into the view space kViewHlsl's View() makes, a vertex a thread: x and y scaled
// and offset by w, the distance, taken from w itself as the host's reversed z holds almost none of it far away
inline constexpr char kDivideHlsl[] = R"(
RWByteAddressBuffer records : register(u0);
cbuffer C : register(b0) {
    uint first;
    uint count;
    float2 scale;
    float2 offset;
};
[numthreads(64, 1, 1)]
void main(uint id : SV_DispatchThreadID) {
    if (id >= count) return;
    uint at = (first + id) * 32;
    float4 p = asfloat(records.Load4(at));
    records.Store3(at, asuint(float3(p.xy * scale + offset * p.w, p.w)));
}
)";

// the scene's view space from its depth, shared by ambient occlusion and the volumetric clouds
inline constexpr char kViewHlsl[] = R"(
cbuffer A : register(b1) {
    float4 proj;
    float4 zp;
    float4 ndc;
    float4 vp;
    float4 opt;
    float4 fog;
    float4 fogcolor;
    float4 world[3];  // the clouds' CloudView
    float4 sun;
    float4 suncolour;
    float4 sky;
    float4 haze;
};
#ifdef MS
Texture2DMS<float> depth : register(t0);
float Raw(int2 p) { return depth.Load(p, 0); }
#else
Texture2D<float> depth : register(t0);
float Raw(int2 p) { return depth.Load(int3(p, 0)); }
#endif
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 t = float2((id << 1) & 2, id & 2);
    return float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
}
// view space position of a pixel, z the view distance. proj: 1 / scale xy, centre xy; zp: z = x / (raw - y) of the
// host's depth; ndc: a pixel centre to the title's ndc; vp: the scissor in pixels
float3 View(float2 px) {
    int2 p = clamp(int2(px), int2(vp.xy), int2(vp.xy + vp.zw) - 1);
    float z = zp.x / (Raw(p) - zp.y);
    // infinite far plane: cleared depth would be inf, which turns the blur NaN
    if (abs(z) > 1e6) z = 1e6;
    float2 n = (p + 0.5) * ndc.xy + ndc.zw;
    return float3((n - proj.zw) * proj.xy * z, z);
}
// pixels a world radius spans at view distance z
float2 Span(float z) { return opt.x / (proj.xy * z * abs(ndc.xy)); }
// normal from the nearer neighbour each way: no bend over depth edges
float3 Normal(float2 pos, float3 c) {
    float3 l = View(pos - float2(1, 0));
    float3 r = View(pos + float2(1, 0));
    float3 u = View(pos - float2(0, 1));
    float3 d = View(pos + float2(0, 1));
    float3 dx = abs(r.z - c.z) < abs(c.z - l.z) ? r - c : c - l;
    float3 dy = abs(d.z - c.z) < abs(c.z - u.z) ? d - c : c - u;
    return normalize(cross(dx, dy));
}
static const float kDither[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
)";

// SHADOW FILTERING on the stencil volumes' mask (t1, then the first pass's), a disc of it on the receiver's surface.
// opt.x the soft radius, opt.y 1 for PCSS: the caster's distance marched toward the light (sun, in view space) through
// the depth, the disc widening with the mean distance of the casters around
inline constexpr char kShadowMaskHlsl[] = R"(
Texture2D<float4> src : register(t1);
#ifdef MS
Texture2DMS<float4> src_ms : register(t2);  // a multisampled mask, for mask_caster
#endif
static const float kSpread = 0.02;    // penumbra radius per unit of distance to the caster
static const float kMinRadius = 0.02;
static const float kMaxRadius = 0.3;
static const float kReach = 8;        // the farthest caster marched to
static const float kThickness = 1.5;  // a caster's depth behind its front surface
static const int kSteps = 16;

float Turn(float2 p) { return 6.2831853 * frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))); }
float2 DiscTap(int i, float radius, float turn) {
    float angle = i * 2.39996323 + turn;
    return sqrt((i + 0.5) / 16) * radius * float2(cos(angle), sin(angle));
}
// pixels a world radius r spans at view distance z, and the pixel a view position lands on
float Pixels(float r, float z) { return r / (max(proj.x, proj.y) * z * max(abs(ndc.x), abs(ndc.y))); }
float2 Pixel(float3 v) { return (v.xy / (proj.xy * v.z) + proj.zw - ndc.zw) / ndc.xy; }
bool Inside(float2 q) { return all(q >= vp.xy) && all(q < vp.xy + vp.zw); }

// distance toward the light to the first surface in front of the ray, 0 none
float Caster(float3 c, float turn) {
    float lead = 0.05 + 0.005 * c.z;
    [loop] for (int i = 0; i < kSteps; i++) {
        float t = lead + kReach * (i + frac(turn)) / kSteps;
        float3 p = c + sun.xyz * t;
        float2 q = Pixel(p);
        if (p.z <= 0 || !Inside(q)) return 0;
        float d = p.z - View(q).z;
        if (d > 0.02 + 0.002 * p.z && d < kThickness) return t;
    }
    return 0;
}

// the stencil volumes' mask, a multisampled one's samples averaged
float CasterMask(int2 p) {
#ifdef MS
    uint w;
    uint h;
    uint samples;
    src_ms.GetDimensions(w, h, samples);
    float m = 0;
    for (uint s = 0; s < samples; s++) m += src_ms.Load(p, s).x;
    return m / samples;
#else
    return src.Load(int3(p, 0)).x;
#endif
}

// x the mask, y its caster's distance where it is shadowed
float2 mask_caster(float4 pos : SV_Position) : SV_Target {
    float m = CasterMask(int2(pos.xy));
    if (opt.y == 0 || m >= 1) return float2(m, 0);
    return float2(m, Caster(View(pos.xy), Turn(pos.xy)));
}

float4 mask_soft(float4 pos : SV_Position) : SV_Target {
    float m = src.Load(int3(pos.xy, 0)).x;
    float3 c = View(pos.xy);
    float turn = Turn(pos.xy);
    float radius = opt.x;
    if (opt.y != 0) {
        float reach = Pixels(kMaxRadius, c.z);
        float sum = 0;
        float count = 0;
        [unroll] for (int i = 0; i < 16; i++) {
            float2 b = src.Load(int3(pos.xy + DiscTap(i, reach, turn), 0)).xy;
            if (b.y > 0) {
                sum += b.y;
                count++;
            }
        }
        if (count > 0) radius = clamp(sum / count * kSpread, kMinRadius, kMaxRadius);
    }
    float span = Pixels(radius, c.z);
    if (span < 0.5) return m.xxxx;
    float3 n = Normal(pos.xy, c);
    float limit = radius + 0.01 * c.z;
    float sum = m;
    float weight = 1;
    [unroll] for (int k = 0; k < 16; k++) {
        float2 q = pos.xy + DiscTap(k, span, turn);
        if (!Inside(q) || abs(dot(View(q) - c, n)) > limit) continue;
        sum += src.Load(int3(q, 0)).x;
        weight++;
    }
    return (sum / weight).xxxx;
}
)";

// Ambient occlusion from the scene's depth: occlusion pass, then a blur across and one down that multiplies it into
// the colour. The sky is far: a pixel's samples there span less than one pixel and it stays lit
inline constexpr char kAoHlsl[] = R"(
Texture2D<float2> ao : register(t1);
static const float kStrength = 0.6;  // share of the occlusion that darkens the scene
// opt: world radius, most pixels it may span; out: occlusion, view distance
float2 occlusion(float4 pos : SV_Position) : SV_Target {
    float3 c = View(pos.xy);
    float2 rad = Span(c.z);
    float span = max(rad.x, rad.y);
    if (span < 1) return float2(1, c.z);
    float3 n = Normal(pos.xy, c);
    float k = min(1, opt.y / span);
    float R = opt.x * k;
    int2 cell = int2(pos.xy) & 3;
    float turn = kDither[cell.y * 4 + cell.x] * (6.2831853 / 16);
    float a = 0;
    for (int i = 0; i < 16; i++) {
        float f = (i + 0.5) / 16;
        float t = i * 2.3999632 + turn;
        float3 v = (View(pos.xy + float2(cos(t), sin(t)) * rad * (k * f)) - c) / R;
        float vv = dot(v, v);
        float w = max(1 - vv, 0);
        a += w * w * w * max((dot(v, n) - 0.05) / (vv + 0.01), 0);
    }
    return float2(max(1 - a * 0.25, 0), c.z);
}
static const float kHalfPi = 1.5707963;
// GTAO (Jimenez 2016) at XeGTAO's high preset: 3 slices, 3 steps a side, squared step spread, falloff over the outer
// 61.5% of the radius, power 2.2. Per slice the highest horizon each side, the visible arc between integrated against
// the normal projected into the slice
float2 gtao(float4 pos : SV_Position) : SV_Target {
    float3 c = View(pos.xy);
    float2 rad = Span(c.z);
    float span = max(rad.x, rad.y);
    if (span < 1) return float2(1, c.z);
    float3 n = Normal(pos.xy, c);
    float3 v = normalize(-c);
    float k = min(1, opt.y / span);
    float R = opt.x * k;
    int2 cell = int2(pos.xy) & 3;
    float slice_noise = kDither[cell.y * 4 + cell.x] / 16;
    float step_noise = kDither[cell.x * 4 + cell.y] / 16;
    float vis = 0;
    for (int s = 0; s < 3; s++) {
        float phi = (s + slice_noise) * (kHalfPi * 2 / 3);
        float3 dir = float3(cos(phi), sin(phi), 0);
        // in pixels; screen y runs down, view y up
        float2 omega = float2(dir.x, -dir.y) * rad * k;
        float3 ortho = dir - dot(dir, v) * v;
        float3 axis = normalize(cross(ortho, v));
        float3 pn = n - axis * dot(n, axis);
        float pn_len = max(length(pn), 1e-4);
        float cos_n = saturate(dot(pn, v) / pn_len);
        float an = sign(dot(ortho, pn)) * acos(cos_n);
        // x: the +omega side, y: the -omega side; lowest is flat along the slice's tangent
        float2 low = float2(cos(an + kHalfPi), cos(an - kHalfPi));
        float2 hc = low;
        for (int j = 0; j < 3; j++) {
            float f = (j + step_noise) / 3;
            // at least 1.3 pixels out, off the centre pixel
            float2 off = omega * (f * f + 1.3 / length(omega));
            float3 d0 = View(pos.xy + off) - c;
            float3 d1 = View(pos.xy - off) - c;
            float2 len = max(float2(length(d0), length(d1)), 1e-4);
            float2 w = saturate((R - len) / (R * 0.615));
            float2 sc = float2(dot(d0, v), dot(d1, v)) / len;
            hc = max(hc, lerp(low, sc, w));
        }
        float h0 = an + clamp(-acos(hc.y) - an, -kHalfPi, kHalfPi);
        float h1 = an + clamp(acos(hc.x) - an, -kHalfPi, kHalfPi);
        float sin_n = sin(an);
        float arc0 = (cos_n + 2 * h0 * sin_n - cos(2 * h0 - an)) / 4;
        float arc1 = (cos_n + 2 * h1 * sin_n - cos(2 * h1 - an)) / 4;
        vis += pn_len * (arc0 + arc1);
    }
    return float2(pow(saturate(vis / 3), 2.2), c.z);
}
#ifdef RT
// RTAO: 4 cosine weighted rays a pixel, turned and spread by the 4x4 dither, through the world's draws as they streamed
// out, alpha tested ones through their test; falloff and power as gtao's. opt.x the ray length
RaytracingAccelerationStructure scene : register(t2);
ByteAddressBuffer casters : register(t3);  // a draw's first record, alpha view, reference, compare and uv components
ByteAddressBuffer records : register(t4);  // a vertex's clip position, then the interpolator its alpha test reads
Texture2D<float4> t_heap[] : register(t0, space3);
SamplerState s_heap : register(s0, space3);
// an alpha tested draw's test where the ray crosses its triangle prim
bool CasterHit(uint caster, uint prim, float2 bary) {
    uint4 c = casters.Load4(caster * 16);
    uint at = (c.x + prim * 3) * 32 + 16;
    float4 a = asfloat(records.Load4(at));
    float4 b = asfloat(records.Load4(at + 32));
    float4 d = asfloat(records.Load4(at + 64));
    float4 tex = a + (b - a) * bary.x + (d - a) * bary.y;
    float2 uv = float2(tex[c.w >> 4 & 3], tex[c.w >> 6 & 3]);
    float alpha = t_heap[NonUniformResourceIndex(c.y)].SampleLevel(s_heap, uv, 0).a;
    float ref = asfloat(c.z);
    switch (c.w & 7) {
        case 0: return false;
        case 1: return alpha < ref;
        case 2: return alpha == ref;
        case 3: return alpha <= ref;
        case 4: return alpha > ref;
        case 5: return alpha != ref;
        case 6: return alpha >= ref;
    }
    return true;
}
// corner k of a draw's triangle prim in view space
float3 Corner(uint caster, uint prim, uint k) {
    uint first = casters.Load(caster * 16);
    return asfloat(records.Load3((first + prim * 3 + k) * 32));
}
// the surface pixel c shows as the scene holds it, within 2% of the depth's distance: its exact point and face normal,
// where the depth's normal and its pixel wide offset miss far away. n keeps the depth's normal without one; span is the
// pixels the ray length covers there
float3 Surface(float3 c, float span, inout float3 n) {
    RayDesc eye;
    eye.Origin = 0;
    eye.Direction = c / c.z;  // t is the distance
    eye.TMin = c.z * 0.98;
    eye.TMax = c.z * 1.02;
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, 0xFF, eye);
    while (q.Proceed()) {
        float2 bary = q.CandidateTriangleBarycentrics();
        if (CasterHit(q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(), bary)) q.CommitNonOpaqueTriangleHit();
    }
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return c + n * (opt.x / span + 0.01);
    uint caster = q.CommittedGeometryIndex();
    uint prim = q.CommittedPrimitiveIndex();
    float3 a = Corner(caster, prim, 0);
    float3 face = normalize(cross(Corner(caster, prim, 1) - a, Corner(caster, prim, 2) - a));
    n = dot(face, c) > 0 ? -face : face;
    // past float error at the hit's distance
    return eye.Direction * q.CommittedRayT() + n * (0.002 + q.CommittedRayT() * 2e-4);
}
float2 rtao(float4 pos : SV_Position) : SV_Target {
    float3 c = View(pos.xy);
    float2 rad = Span(c.z);
    float span = max(rad.x, rad.y);
    if (span < 1) return float2(1, c.z);
    float3 n = Normal(pos.xy, c);
    if (dot(n, c) > 0) n = -n;
    float3 origin = Surface(c, span, n);
    float3 t = normalize(cross(n, abs(n.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0)));
    float3 b = cross(n, t);
    int2 cell = int2(pos.xy) & 3;
    float turn = kDither[cell.y * 4 + cell.x] * (6.2831853 / 16);
    float spread = kDither[cell.x * 4 + cell.y] / 16;
    RayDesc ray;
    ray.Origin = origin;
    ray.TMin = 0;
    ray.TMax = opt.x;
    float occluded = 0;
    for (int i = 0; i < 4; i++) {
        float u = (i + spread) / 4;
        float phi = i * 2.3999632 + turn;
        float r = sqrt(u);
        ray.Direction = t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(1 - u);
        RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
        q.TraceRayInline(scene, RAY_FLAG_NONE, 0xFF, ray);
        while (q.Proceed()) {
            float2 bary = q.CandidateTriangleBarycentrics();
            if (CasterHit(q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(), bary)) q.CommitNonOpaqueTriangleHit();
        }
        float hit = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? q.CommittedRayT() : opt.x;
        occluded += saturate((opt.x - hit) / (opt.x * 0.615));
    }
    return float2(pow(1 - occluded / 4, 2.2), c.z);
}
#endif
// opt.zw: step; 5 taps average the 4 pixel dither, depth edges left out
float Smooth(float2 pos, out float z) {
    int2 p = int2(pos);
    int2 lo = int2(vp.xy);
    int2 hi = int2(vp.xy + vp.zw) - 1;
    z = ao.Load(int3(p, 0)).y;
    float sum = 0;
    float n = 0;
    for (int i = -2; i <= 2; i++) {
        float2 s = ao.Load(int3(clamp(p + i * int2(opt.zw), lo, hi), 0));
        float w = (abs(i) == 2 ? 0.5 : 1) * saturate(2 - abs(s.y - z) / (z * 0.02));
        sum += s.x * w;
        n += w;
    }
    return sum / n;
}
float2 occlusion_blur(float4 pos : SV_Position) : SV_Target {
    float z;
    float a = Smooth(pos.xy, z);
    return float2(a, z);
}
// the fog is already drawn: only the scene share under it is occluded, blended as colour * a + rgb
float4 occlusion_apply(float4 pos : SV_Position) : SV_Target {
    float z;
    float a = lerp(1, Smooth(pos.xy, z), kStrength);
    float fogged = saturate(fog.x * z + fog.y);
    return float4(fogcolor.rgb * fogged * (1 - a), a);
}
)";

// Cumulus over the sky, marched at half size along each pixel's view ray through a layer curving with the earth, then
// blended into the pixels nothing but sky covers. They stay put in the world as the camera moves and drift on the wind,
// their shapes slowly forming and fading; lit by the sun, at night the moon, and the haze around them
inline constexpr char kCloudHlsl[] = R"(
Texture2D<float4> march : register(t1);  // in scatter, transmittance in a
static const float kBase = 700;           // the layer over the camera's ground, world units
static const float kTop = 2000;
static const float kEarth = 600000;       // the layer's curve, thinning it toward the horizon
static const float kFar = 30000;          // the farthest a ray enters the layer
static const float kSpan = 8000;          // the most of the layer one ray crosses
static const float kCell = 1100;          // a cloud's size
static const float kLow = 0.15;           // rise a unit along the ray where clouds reach full strength
static const float kBillow = 260;         // the billows eroding its edges
static const float kSigma = 0.02;         // extinction a unit at full density
static const float kFade = 14000;         // distance over which clouds sink into the sky's haze
static const float kSunGain = 0.6;
static const float kCoverage = 0.38;
static const float2 kWind = float2(7, 3);  // units a second
static const float kGrowth = 16;           // units a second the shapes form and fade by
static const float kChurn = 36;            // the same for the billows on their edges
static const int kSteps = 40;
static const int kLightSteps = 4;
float Hash(float3 p) {
    p = frac(p * 0.3183099 + 0.1) * 17;
    return frac(p.x * p.y * p.z * (p.x + p.y + p.z));
}
// value noise, smooth between lattice points
float Noise(float3 p) {
    float3 i = floor(p);
    float3 f = p - i;
    f = f * f * (3 - 2 * f);
    float x00 = lerp(Hash(i), Hash(i + float3(1, 0, 0)), f.x);
    float x10 = lerp(Hash(i + float3(0, 1, 0)), Hash(i + float3(1, 1, 0)), f.x);
    float x01 = lerp(Hash(i + float3(0, 0, 1)), Hash(i + float3(1, 0, 1)), f.x);
    float x11 = lerp(Hash(i + float3(0, 1, 1)), Hash(i + float3(1, 1, 1)), f.x);
    return lerp(lerp(x00, x10, f.y), lerp(x01, x11, f.y), f.z);
}
// Henyey Greenstein, 1 averaged over the sphere
float Phase(float mu, float g) { return (1 - g * g) / pow(1 + g * g - 2 * g * mu, 1.5); }
float3 ToWorld(float3 d) { return d.x * world[0].xyz + d.y * world[1].xyz + d.z * world[2].xyz; }
// distance along a ray rising up a unit to the shell h over the ground, from below it
float Shell(float h, float up) {
    float centre = kEarth + sky.z;
    float b = centre * up;
    float c = (sky.z - h) * (2 * kEarth + sky.z + h);
    return max(sqrt(max(b * b - c, 0)) - b, 0);
}
// height over the ground t along a ray rising up a unit
float Altitude(float t, float up) {
    float along = kEarth + sky.z + t * up;
    return sqrt(along * along + t * t * (1 - up * up)) - kEarth;
}
// 0 at the layer's base, 1 at its top
float Rise(float h) { return (h - kBase) / (kTop - kBase); }
// density at p, p.z over the ground: flat bases, towers narrowing as they rise, billows eating their edges; the
// sunlight's march reads the shape alone
float Density(float3 p, bool billows) {
    float r = Rise(p.z);
    if (r <= 0 || r >= 1) return 0;
    float3 q = float3(p.xy + sky.xy + kWind * sky.w, p.z + kGrowth * sky.w);
    // the finer octave grows against the coarse one, so shapes change rather than scroll
    float3 against = float3(q.xy, q.z - 2.5 * kGrowth * sky.w);
    float need = 1 - kCoverage + 0.3 * r * r;
    float coarse = Noise(q / kCell) * 0.65;
    // the finer octave adds at most 0.35
    if (coarse + 0.35 <= need) return 0;
    float shape = coarse + Noise(against / (kCell * 0.37) + 7.1) * 0.35;
    float d = saturate((shape - need) * 6) * saturate(r * 10);
    if (!billows || d <= 0) return d;
    q.z += kChurn * sky.w;
    float billow = Noise(q / kBillow) * 0.6 + Noise(q / (kBillow * 0.4)) * 0.4;
    return saturate(d - billow * 0.45 * (1 - d));
}
// sunlight left at p past the cloud toward the sun, some of it scattered on through
float SunThrough(float3 p, float3 toward) {
    float depth = 0;
    float stride = 120;
    for (int i = 0; i < kLightSteps; i++) {
        p += toward * stride;
        depth += Density(p, false) * stride;
        stride *= 2;
    }
    float tau = depth * kSigma;
    return max(exp(-tau), 0.3 * exp(-0.25 * tau));
}
// 1 where the sky draws: sky_mask drawn with its stencil test, 0, which a faded player's depth doesn't change
#ifdef MS
Texture2DMS<float> mask : register(t2);
bool Sky(int2 p) { return mask.Load(p, 0) > 0.5; }
#else
Texture2D<float> mask : register(t2);
bool Sky(int2 p) { return mask.Load(int3(p, 0)) > 0.5; }
#endif
float4 sky_mask(float4 pos : SV_Position) : SV_Target { return 1; }
// true when sky shows in the march's texel p or right beside it
bool SkyNear(int2 p) {
    for (int y = -1; y <= 2; y++) {
        for (int x = -1; x <= 2; x++) {
            if (Sky(clamp(p * 2 + int2(x, y), int2(vp.xy), int2(vp.xy + vp.zw) - 1))) return true;
        }
    }
    return false;
}
float4 cloud_march(float4 pos : SV_Position) : SV_Target {
    if (!SkyNear(int2(pos.xy))) return float4(0, 0, 0, -1);  // cloud_apply skips it
    float2 n = pos.xy * 2 * ndc.xy + ndc.zw;
    float3 dir = normalize(ToWorld(float3((n - proj.zw) * proj.xy, 1)));
    if (dir.z <= 0.005) return float4(0, 0, 0, 1);
    float t0 = Shell(kBase, dir.z);
    if (t0 >= kFar) return float4(0, 0, 0, 1);
    float t1 = min(Shell(kTop, dir.z), t0 + kSpan);
    float3 toward = sun.xyz;
    float mu = dot(dir, toward);
    float3 sunlight = suncolour.rgb * kSunGain * (0.8 * Phase(mu, 0.55) + 0.2 * Phase(mu, -0.2));
    float dt = (t1 - t0) / kSteps;
    int2 cell = int2(pos.xy) & 3;
    float jitter = (kDither[cell.y * 4 + cell.x] + 0.5) / 16;
    float3 light = 0;
    float trans = 1;
    for (int i = 0; i < kSteps && trans > 0.02; i++) {
        float t = t0 + (i + jitter) * dt;
        float3 p = float3(dir.xy * t, Altitude(t, dir.z));
        float d = Density(p, true);
        if (d <= 0) continue;
        float absorbed = 1 - exp(-d * kSigma * dt);
        float3 lit = sunlight * SunThrough(p, toward) + haze.rgb * (0.6 + 0.6 * saturate(Rise(p.z)));
        light += trans * absorbed * lit;
        trans *= 1 - absorbed;
    }
    // the sky overhead carries them, the horizon only thinly
    float fade = exp(-t0 / kFade) * smoothstep(0, kLow, dir.z);
    return float4(light * fade, lerp(1, trans, fade));
}
// the march's texel at p, held to its size
float4 Marched(int2 p) { return march.Load(int3(clamp(p, 0, int2(opt.xy) - 1), 0)); }
// four texels each way hold every offset of kDither once, so their mean hides the steps
float4 cloud_apply(float4 pos : SV_Position) : SV_Target {
    if (!Sky(int2(pos.xy))) return float4(0, 0, 0, 1);
    float2 at = pos.xy * 0.5 - 1;
    int2 i = int2(floor(at));
    float2 f = at - i;
    float4 sum = 0;
    float n = 0;
    for (int y = -1; y <= 3; y++) {
        for (int x = -1; x <= 3; x++) {
            float4 texel = Marched(i + int2(x, y));
            if (texel.a < 0) continue;
            float w = (x < 0 ? 1 - f.x : x > 2 ? f.x : 1) * (y < 0 ? 1 - f.y : y > 2 ? f.y : 1);
            sum += texel * w;
            n += w;
        }
    }
    return sum / n;
}
)";

inline constexpr char kShadowHlsl[] = R"(
// the pixel, which turns PCSS's discs: interleaved gradient noise
float PixelTurn() { return 6.2831853 * frac(52.9829189 * frac(dot(g_pixel, float2(0.06711056, 0.00583715)))); }

// the receiver plane's depth per map uv, from its screen derivatives
float2 ShadowSlope(float3 p) {
    float3 dx = ddx(p);
    float3 dy = ddy(p);
    float det = dx.x * dy.y - dx.y * dy.x;
    float2 slope = float2(dx.z * dy.y - dx.y * dy.z, dx.x * dy.z - dy.x * dx.z) / det;
    return all(isfinite(slope)) ? slope : 0;
}

// a tap's receiver on the plane, its bias never taking it below the map's clear value 0 unless it already is
float Receiver(float z, float2 slope, float2 off) { return max(z + dot(slope, off), min(z, 0)); }

// gathered depths growing toward the sun, cleared to 0; flip for a map whose depth grows away from it
float4 GatherDepth(Texture2D<float4> map, SamplerState s, float2 uv, bool flip) {
    float4 d = map.GatherRed(s, uv);
    return flip ? 1 - d : d;
}

// a tap of a golden angle disc turned by turn, the same area per tap
float2 DiscTap(int i, float radius, float turn) {
    float angle = i * 2.39996323 + turn;
    return sqrt((i + 0.5) / 16) * radius * float2(cos(angle), sin(angle));
}

// the share of a disc of bilinear depth compares lit, at or below the receiver plane, radius in uv
float ShadowSoft(Texture2D<float4> map, SamplerState s, float2 uv, float z, float2 slope, float radius, float turn,
                 bool flip) {
    float2 size;
    map.GetDimensions(size.x, size.y);
    float lit = 0;
    [unroll] for (int i = 0; i < 16; i++) {
        float2 off = DiscTap(i, radius, turn);
        float2 at = uv + off;
        // gathered texels (0, 1), (1, 1), (1, 0), (0, 0)
        float4 c = float4(GatherDepth(map, s, at, flip) <= Receiver(z, slope, off));
        float2 f = frac(at * size - 0.5);
        lit += lerp(lerp(c.w, c.z, f.x), lerp(c.x, c.y, f.x), f.y);
    }
    return lit / 16;
}

// PCSS's blocker search over a disc: the mean depth of the texels nearer the sun than the receiver plane, and their
// count
float2 Blockers(Texture2D<float4> map, SamplerState s, float2 uv, float z, float2 slope, float radius, float turn,
                bool flip) {
    float sum = 0;
    float count = 0;
    [unroll] for (int i = 0; i < 16; i++) {
        float2 off = DiscTap(i, radius, turn);
        float4 d = GatherDepth(map, s, uv + off, flip);
        float4 blocker = float4(d > Receiver(z, slope, off));
        sum += dot(d, blocker);
        count += dot(blocker, 1);
    }
    return float2(count > 0 ? sum / count : 0, count);
}

// PCSS: the blockers' depth past the receiver sets the penumbra. Its discs turn per pixel, so their wide taps blur
// into grain instead of showing as copies of the shadow
float ShadowPcss(Texture2D<float4> map, SamplerState s, float2 uv, float z, float2 slope, float spread, float2 radii,
                 bool flip) {
    float turn = PixelTurn();
    float2 b = Blockers(map, s, uv, z, slope, radii.y, turn, flip);
    if (b.y == 0) return 1;
    float radius = clamp((b.x - z) * spread, radii.x, radii.y);
    return ShadowSoft(map, s, uv, z, slope, radius, turn, flip);
}

// the share of a bilinear depth compare lit
float ShadowPcf(Texture2D<float4> map, SamplerState s, float2 uv, float z, bool flip) {
    float2 size;
    map.GetDimensions(size.x, size.y);
    float4 c = float4(GatherDepth(map, s, uv, flip) <= z);
    float2 f = frac(uv * size - 0.5);
    return lerp(lerp(c.w, c.z, f.x), lerp(c.x, c.y, f.x), f.y);
}

// sun shadow cascades at kCascadeSlot: per cascade four rows taking the game's own map's uv, depth and 1 to its own,
// then the count
#ifdef __spirv__
Texture2D<float4> t_cascade_rows : register(t28, space2);
Texture2D<float4> t_cascades[3] : register(t29, space2);
float4 CascadeRow(int i) { return t_cascade_rows.Load(int3(i, 0, 0)); }
#else
StructuredBuffer<float4> t_cascade_rows : register(t28);
Texture2D<float4> t_cascades[3] : register(t29);
float4 CascadeRow(int i) { return t_cascade_rows[i]; }
#endif

// SHADOW FILTERING in one map: mode 0 the bilinear compare, 1 soft with radius r.x, 2 PCSS with spread r.x and radii
// r.yz
float ShadowIn(Texture2D<float4> map, SamplerState s, float2 uv, float z, float2 slope, uint mode, float3 r) {
    if (mode == 1) return ShadowSoft(map, s, uv, z, slope, r.x, 0, false);
    if (mode == 2) return ShadowPcss(map, s, uv, z, slope, r.x, r.yz, false);
    return ShadowPcf(map, s, uv, z, false);
}

// r for a map with k.x uv and k.y depth per the 1x cascade's
float3 CascadeRadii(float3 r, uint mode, float2 k) { return mode == 2 ? float3(r.x * k.x / k.y, r.yz * k.x) : r * k.x; }

// one cascade's share of lit; left is what the sharper ones left over
void AddCascade(Texture2D<float4> map, SamplerState s, float3 at, float2 slope, float2 scale, float inside, uint mode,
                float3 r, inout float lit, inout float left) {
    if (inside > 0) {
        lit += left * inside * ShadowIn(map, s, at.xy, at.z, slope, mode, CascadeRadii(r, mode, scale));
        left *= 1 - inside;
    }
}

// lit from the sharpest cascade holding the receiver, faded into the next over its outer tenth, then the game's own
// map; z the compared depth, r the filter's radii in the 1x cascade
float SunCascades(Texture2D<float4> map, SamplerState s, float3 tc, float z, uint mode, float3 r) {
    uint count = asuint(CascadeRow(12).x);
    float4 p = float4(tc, 1);
    float4 q = float4(tc.xy, z, 1);
    float3 at[3];
    float2 slope[3];
    float2 scale[3];  // uv and depth per the game's own map's
    float inside[3];
    [unroll] for (int i = 0; i < 3; i++) {
        float4 x = CascadeRow(i * 4);
        float4 y = CascadeRow(i * 4 + 1);
        float4 d = CascadeRow(i * 4 + 2);
        float4 w = CascadeRow(i * 4 + 3);
        float pw = dot(w, p);
        float2 uv = float2(dot(x, p), dot(y, p)) / pw;
        float4 across = p + float4(1e-3, 0, 0, 0);
        float4 along = p + float4(0, 0, 1e-3, 0);
        float2 moved = float2(dot(x, across), dot(y, across)) / dot(w, across);
        float deeper = dot(d, along) / dot(w, along) - dot(d, p) / pw;
        scale[i] = float2(length(moved - uv), abs(deeper)) * 1e3;
        // a receiver past the cascade's far plane compares as its clear value, lit
        at[i] = float3(uv, max(dot(d, q) / dot(w, q), 0));
        slope[i] = ShadowSlope(at[i]);
        float2 edge = abs(uv - 0.5) * 2;
        inside[i] = uint(i) < count && pw > 0 ? saturate((1 - max(edge.x, edge.y)) * 10) : 0;
    }
    float2 own_slope = ShadowSlope(float3(tc.xy, z));
    float lit = 0;
    float left = 1;
    // no loop: the D3D11 compiler takes only a literal index here
    AddCascade(t_cascades[0], s, at[0], slope[0], 1, inside[0], mode, r, lit, left);
    AddCascade(t_cascades[1], s, at[1], slope[1], scale[1] / scale[0], inside[1], mode, r, lit, left);
    AddCascade(t_cascades[2], s, at[2], slope[2], scale[2] / scale[0], inside[2], mode, r, lit, left);
    if (left > 0) lit += left * ShadowIn(map, s, tc.xy, z, own_slope, mode, CascadeRadii(r, mode, 1 / scale[0]));
    return lit;
}
)";

// the motion vectors the scene's draws left, with the depth reprojected from last frame's camera where none did.
// reproject: a title clip position to last frame's; ndc: a pixel centre to the title's ndc; zuv: z = (raw - y) / x,
// then the title's ndc to the target's uv
inline constexpr char kMotionHlsl[] = R"(
cbuffer M : register(b1) {
    row_major float4x4 reproject;
    float4 ndc;
    float4 zuv;
};
Texture2D<float> depth : register(t0);
Texture2D<float4> drawn : register(t1);
// a multisampled scene's, read at sample 0
Texture2DMS<float> depth_ms : register(t2);
Texture2DMS<float4> drawn_ms : register(t3);
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 t = float2((id << 1) & 2, id & 2);
    return float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
}
float2 complete(float4 pos, float2 m, float z) {
    if (m.x < 16384) return m;
    float2 n = pos.xy * ndc.xy + ndc.zw;
    float4 last = mul(float4(n, (z - zuv.y) / zuv.x, 1), reproject);
    float2 mv = (last.xy / last.w - n) * zuv.zw;
    return last.w > 0 ? clamp(mv, -2, 2) : 2;
}
// z: a dither mark anywhere in the pixel's 2x2 quad, 1 where the dither covered the pixel itself, 0.75 elsewhere
float4 motion(float4 pos : SV_Position) : SV_Target {
    int3 p = int3(pos.xy, 0);
    int2 q = int2(pos.xy) & ~1;
    float mark = 0;
    for (int i = 0; i < 4; i++) mark = max(mark, drawn.Load(int3(q + int2(i & 1, i >> 1), 0)).z);
    float own = drawn.Load(p).z > 0.5 ? 1 : 0.75;
    return float4(complete(pos, drawn.Load(p).xy, depth.Load(p)), mark > 0.5 ? own : 0, 0);
}
float4 motion_ms(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy);
    return float4(complete(pos, drawn_ms.Load(p, 0).xy, depth_ms.Load(p, 0)), 0, 0);
}
float depth_resolve(float4 pos : SV_Position) : SV_Target {
    return depth_ms.Load(int2(pos.xy), 0);
}
)";

// the scene's depth over a larger target, each pixel the scene pixel it covers; p0.xy the scene's size over its
inline constexpr char kDepthCopyHlsl[] = R"(
cbuffer P : register(b1) { float4 p0; float4 p1; };
Texture2D<float> depth : register(t0);
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 t = float2((id << 1) & 2, id & 2);
    return float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
}
float copy(float4 pos : SV_Position) : SV_Depth { return depth.Load(int3(pos.xy * p0.xy, 0)); }
)";

// TAA: the scene blended into its history where its motion carries it back, the history clipped to the scene around
inline constexpr char kTaaHlsl[] = R"(
cbuffer P : register(b1) { float4 p0; float4 p1; };
Texture2D scene : register(t0);
Texture2D history : register(t1);
Texture2D<float4> motion : register(t2);
SamplerState ls : register(s0);
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 t = float2((id << 1) & 2, id & 2);
    return float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
}
float3 ycocg(float3 c) {
    return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25)));
}
float3 rgb(float3 c) {
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}
// Catmull Rom from nine bilinear taps, so the history stays sharp as it moves
float3 history_at(float2 uv, float2 size) {
    float2 p = uv * size - 0.5;
    float2 f = frac(p);
    float2 c = (floor(p) + 0.5) / size;
    float2 w0 = f * (-0.5 + f * (1 - 0.5 * f));
    float2 w1 = 1 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2 - 1.5 * f));
    float2 w3 = f * f * (-0.5 + 0.5 * f);
    float2 at[3] = {c - 1 / size, c + w2 / (w1 + w2) / size, c + 2 / size};
    float2 w[3] = {w0, w1 + w2, w3};
    float3 r = 0;
    for (int y = 0; y < 3; y++) {
        for (int x = 0; x < 3; x++) r += history.SampleLevel(ls, float2(at[x].x, at[y].y), 0).rgb * w[x].x * w[y].y;
    }
    return max(r, 0);
}
// a pixel of the scene; one the dither marked is its 2x2 quad's average, as MSAA averages samples
float3 scene_at(int2 p, int2 size) {
    p = clamp(p, 0, size - 1);
    if (motion.Load(int3(p, 0)).z < 0.5) return scene.Load(int3(p, 0)).rgb;
    int2 q = p & ~1;
    float3 c = 0;
    for (int i = 0; i < 4; i++) c += scene.Load(int3(min(q + int2(i & 1, i >> 1), size - 1), 0)).rgb;
    return c / 4;
}
// p0.xy the jitter in uv, p0.z 1 when the history holds nothing
float4 taa(float4 pos : SV_Position) : SV_Target {
    int2 px = int2(pos.xy);
    float2 size;
    scene.GetDimensions(size.x, size.y);
    float2 uv = pos.xy / size;
    // alpha is the scene's own, unjittered
    float alpha = scene.SampleLevel(ls, uv + p0.xy, 0).a;
    float3 c = ycocg(scene_at(px, int2(size)));
    float3 sum = 0;
    float3 sq = 0;
    for (int y = -1; y <= 1; y++) {
        for (int x = -1; x <= 1; x++) {
            float3 n = ycocg(scene_at(px + int2(x, y), int2(size)));
            sum += n;
            sq += n * n;
        }
    }
    float2 mv = motion.Load(int3(px, 0)).xy;
    float2 last = uv + mv;
    if (p0.z > 0 || any(abs(mv) >= 2) || any(last != saturate(last))) return float4(rgb(c), alpha);
    float3 mean = sum / 9;
    float3 spread = sqrt(max(sq / 9 - mean * mean, 0)) * 1.25 + 1e-5;
    float3 h = ycocg(history_at(last, size));
    float3 v = abs(h - mean) / spread;
    float out_by = max(v.x, max(v.y, v.z));
    if (out_by > 1) h = mean + (h - mean) / out_by;
    // weighted by inverse luma so bright specks don't flicker
    float wc = 0.1 / (1 + c.x);
    float wh = 0.9 / (1 + h.x);
    return float4(rgb((c * wc + h * wh) / (wc + wh)), alpha);
}
// the scene without TAA: a dithered surface and what shows through it keep their own pixels, each filled in from
// the neighbours that hold it and mixed by the quad's coverage
float4 undither(float4 pos : SV_Position) : SV_Target {
    int2 px = int2(pos.xy);
    float2 extent;
    scene.GetDimensions(extent.x, extent.y);
    int2 size = int2(extent);
    float4 own = scene.Load(int3(px, 0));
    float mark = motion.Load(int3(px, 0)).z;
    if (mark < 0.5) return own;
    bool covered = mark > 0.9;
    int2 q = px & ~1;
    float share = 0;
    for (int i = 0; i < 4; i++) {
        int2 at = min(q + int2(i & 1, i >> 1), size - 1);
        if (motion.Load(int3(at, 0)).z > 0.9) share += 0.25;
    }
    float3 other = 0;
    float count = 0;
    for (int y = -1; y <= 1; y++) {
        for (int x = -1; x <= 1; x++) {
            int2 at = clamp(px + int2(x, y), 0, size - 1);
            if ((motion.Load(int3(at, 0)).z > 0.9) == covered) continue;
            other += scene.Load(int3(at, 0)).rgb;
            count++;
        }
    }
    if (count == 0) return own;
    other /= count;
    return float4(covered ? lerp(other, own.rgb, share) : lerp(own.rgb, other, share), own.a);
}
// the scene for FSR, its dither averaged back as TAA reads it
float4 dither(float4 pos : SV_Position) : SV_Target {
    int2 px = int2(pos.xy);
    float2 size;
    scene.GetDimensions(size.x, size.y);
    return float4(scene_at(px, int2(size)), scene.Load(int3(px, 0)).a);
}
)";

// MOTION BLUR: each pixel averaged with the scene along its motion both ways; p0.x the uv it reaches per uv of motion,
// p0.y the farthest
inline constexpr char kMotionBlurHlsl[] = R"(
cbuffer P : register(b1) { float4 p0; float4 p1; };
Texture2D scene : register(t0);
Texture2D<float4> motion : register(t1);
SamplerState ls : register(s0);
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 t = float2((id << 1) & 2, id & 2);
    return float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
}
float3 both_ways(float2 uv, float2 step) {
    return scene.SampleLevel(ls, uv + step, 0).rgb + scene.SampleLevel(ls, uv - step, 0).rgb;
}
float4 blur(float4 pos : SV_Position) : SV_Target {
    float2 size;
    float2 motion_size;
    scene.GetDimensions(size.x, size.y);
    motion.GetDimensions(motion_size.x, motion_size.y);
    float2 uv = pos.xy / size;
    float4 c = scene.Load(int3(pos.xy, 0));
    float2 mv = motion.Load(int3(uv * motion_size, 0)).xy;
    float moved = length(mv);
    float reach = min(moved * p0.x, p0.y);
    // 2 marks a pixel without one; under half a pixel shows nothing
    if (any(abs(mv) >= 2) || reach * size.y < 0.5) return c;
    float2 step = mv / moved * reach;
    float3 sum = c.rgb * 0.2;
    sum += both_ways(uv, step / 3) * 0.15;
    sum += both_ways(uv, step * 2 / 3) * 0.15;
    sum += both_ways(uv, step) * 0.1;
    return float4(sum, c.a);
}
)";

// HDR RENDERING: the scene less three quarters of its brightness at a quarter size, spread both ways, added back over
// it and graded, clamped as the title's targets would. p0.yz a spread tap's step in uv; for lit p0.x saturation, p0.y
// contrast, p0.z added brightness, p0.w the glow's share, p1.rgb the tint
inline constexpr char kBloomHlsl[] = R"(
cbuffer P : register(b1) { float4 p0; float4 p1; };
Texture2D img : register(t0);
Texture2D glow : register(t1);
SamplerState ls : register(s0);
static const float kBrightest = 8;  // past what a light reaches, so a shader's overflow can't flood the glow
static const float3 kLuma = float3(0.299, 0.587, 0.114);
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 t = float2((id << 1) & 2, id & 2);
    return float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 bright(float4 pos : SV_Position) : SV_Target {
    float2 size;
    img.GetDimensions(size.x, size.y);
    // four filtered taps over the 4x4 pixels under this one
    float3 c = 0;
    for (int i = 0; i < 4; i++) {
        float2 at = pos.xy * 4 + float2(i & 1, i >> 1) * 2 - 1;
        c += clamp(img.SampleLevel(ls, at / size, 0).rgb, 0, kBrightest);
    }
    c /= 4;
    return float4(max(c - dot(c, kLuma) * 0.75, 0), 1);
}
float4 spread(float4 pos : SV_Position) : SV_Target {
    float2 size;
    img.GetDimensions(size.x, size.y);
    float2 uv = pos.xy / size;
    float3 sum = 0;
    float total = 0;
    for (int i = -4; i <= 4; i++) {
        float w = exp(-i * i / 8.0);
        sum += img.SampleLevel(ls, uv + p0.yz * i, 0).rgb * w;
        total += w;
    }
    return float4(sum / total, 1);
}
float4 lit(float4 pos : SV_Position) : SV_Target {
    float2 size;
    img.GetDimensions(size.x, size.y);
    float4 c = img.Load(int3(pos.xy, 0));
    float3 g = c.rgb + glow.SampleLevel(ls, pos.xy / size, 0).rgb * p0.w;
    g = lerp(dot(g, kLuma), g, p0.x);
    g = (g - 0.5) * p0.y + 0.5 + p0.z;
    return saturate(float4(g * p1.rgb, c.a));
}
)";

// AMD CAS around ffx_a.h and ffx_cas.h: TAA's frame sharpened into the scene, a pixel each
inline constexpr char kCasDefines[] = "#define A_GPU 1\n#define A_HLSL 1\n";

inline constexpr char kCasLoad[] = R"(
cbuffer P : register(b1) { uint4 const1; float4 alpha_shift; };
Texture2D img : register(t0);
Texture2D scene : register(t1);
SamplerState ls : register(s0);
AF3 CasLoad(ASU2 p) { return img.Load(int3(p, 0)).rgb; }
void CasInput(inout AF1 r, inout AF1 g, inout AF1 b) {}
)";

inline constexpr char kCasPass[] = R"(
struct O { float4 p : SV_Position; };
O vs(uint id : SV_VertexID) {
    O o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 cas(O i) : SV_Target {
    AF3 c;
    // sharpening only reads no scaling constants
    CasFilter(c.r, c.g, c.b, AU2(i.p.xy), AU4(0, 0, 0, 0), const1, true);
    float2 size;
    img.GetDimensions(size.x, size.y);
    return float4(c, scene.SampleLevel(ls, i.p.xy / size + alpha_shift.xy, 0).a);
}
)";

}  // namespace gpu
