// Occlusion culling. The city's buildings have boxes inside them that hide what is behind. The game tests trees, cars,
// people and movers against the 32 nearest (8218D0C8), and leaves the city's objects to its baked lists. Here every
// box in view counts, for the city's objects and their shadows too. The lights find those on their own, so a hidden one
// still casts a shadow that is in sight.
#include <algorithm>
#include <vector>

#include "game/city.h"
#include "kernel/memory.h"

using namespace sr::city;

namespace {

// a chunk's occluders, boxes turned any way
constexpr uint32_t kChunkOccluderCount = 0x34;
constexpr uint32_t kChunkOccluders = 0x38;
constexpr uint32_t kOccluderBytes = 0xC8;
constexpr uint32_t kOccluderMin = 0xAC;
constexpr uint32_t kOccluderMax = 0xB8;
constexpr uint32_t kOccluderFlags = 0xC4;  // u16

// kOccluderFlags, each with its ShownSides byte
constexpr uint16_t kInside = 1;
constexpr uint16_t kOutside = 2;
constexpr uint16_t kLeftOut = 4;
constexpr uint32_t kOutsideShows = 1;
constexpr uint32_t kLeavesOut = 6;

constexpr uint32_t kShaftBytes = 0x150;
constexpr uint32_t kMostPlanes = 10;
constexpr uint32_t kMostShafts = 256;  // about 40 are left of a street's

// what one occluder hides: all inside its planes
struct Shaft {
    uint32_t planes;
    float plane[kMostPlanes][4];
};

struct Occluder {
    float rank;  // squared distance over squared size
    uint32_t address;
};

Shaft g_shafts[kMostShafts];
uint32_t g_shaft_count = 0;

bool Inside(const Shaft& shaft, const float* lo, const float* hi) {
    for (uint32_t i = 0; i < shaft.planes; i++) {
        const float* p = shaft.plane[i];
        float farthest = p[3];
        for (int axis = 0; axis < 3; axis++) farthest += p[axis] * (p[axis] < 0 ? lo : hi)[axis];
        if (farthest >= 0) return false;
    }
    return true;
}

bool Shows(uint32_t occluder) {
    uint16_t flags = R16(occluder + kOccluderFlags);
    if (flags & kLeftOut && R8(SYM_ShownSides + kLeavesOut)) return false;
    return (flags & kInside && R8(SYM_ShownSides)) || (flags & kOutside && R8(SYM_ShownSides + kOutsideShows));
}

void AddShaft(PPCContext& ctx, uint32_t eye, uint32_t occluder) {
    static const uint32_t built = mem::AllocSystem(kShaftBytes);
    W32(built, 0);  // stays with the eye inside the occluder
    CallGuest(ctx, SYM_Occluder_Shaft, {built, eye, occluder, 0});
    Shaft shaft;
    shaft.planes = std::min(R32(built), kMostPlanes);
    if (!shaft.planes) return;
    for (uint32_t i = 0; i < shaft.planes * 4; i++) {
        shaft.plane[i / 4][i % 4] = GF(built + XDK_Frustum_Planes + i * 4);
    }
    g_shafts[g_shaft_count++] = shaft;
}

// the largest on screen first, the ones they hide have nothing to add
void FindShafts(PPCContext& ctx) {
    static std::vector<Occluder> occluders;
    g_shaft_count = 0;
    uint32_t frustum = ViewFrustum(ctx);
    uint32_t eye = frustum - kEyeToFrustum;
    occluders.clear();
    for (uint32_t c = 0; c < R32(SYM_ChunkCount); c++) {
        uint32_t chunk = ChunkAt(c);
        if (!(R8(chunk + kChunkFlags) & kReady)) continue;
        for (uint32_t i = 0; i < R32(chunk + kChunkOccluderCount); i++) {
            uint32_t occluder = R32(chunk + kChunkOccluders) + i * kOccluderBytes;
            uint32_t lo = occluder + kOccluderMin;
            uint32_t hi = occluder + kOccluderMax;
            if (!Shows(occluder) || !InView(frustum, lo, hi)) continue;
            occluders.push_back({DistanceSquared(lo, hi, eye) / SizeSquared(lo, hi), occluder});
        }
    }
    std::sort(occluders.begin(), occluders.end(),
              [](const Occluder& a, const Occluder& b) { return a.rank < b.rank; });
    for (const Occluder& o : occluders) {
        if (g_shaft_count == kMostShafts) break;
        if (!Hidden(o.address + kOccluderMin, o.address + kOccluderMax)) AddShaft(ctx, eye, o.address);
    }
}

}  // namespace

namespace sr::city {

bool Hidden(uint32_t lo, uint32_t hi) {
    float box_lo[3];
    float box_hi[3];
    for (uint32_t i = 0; i < 3; i++) {
        box_lo[i] = GF(lo + i * 4);
        box_hi[i] = GF(hi + i * 4);
    }
    return std::any_of(g_shafts, g_shafts + g_shaft_count,
                       [&](const Shaft& shaft) { return Inside(shaft, box_lo, box_hi); });
}

}  // namespace sr::city

PPC_EXTERN_FUNC(GUEST_ORIG(View_Prepare));

PPC_FUNC(GUEST(View_Prepare)) {
    GUEST_ORIG(View_Prepare)(ctx, base);
    FindShafts(ctx);
}

// in City_CastsShadow, whose stack holds the object's box swept to where its shadow ends
bool CityShadowHidden(PPCContext& ctx, uint8_t*) {
    constexpr uint32_t kSweptMin = 0x50;
    constexpr uint32_t kSweptMax = 0x60;
    uint32_t stack = uint32_t(ctx.r[1]);
    return Hidden(stack + kSweptMin, stack + kSweptMax);
}

PPC_EXTERN_FUNC(GUEST_ORIG(Occluders_Miss));

// (box min, box max, occluders, count) 1 when none hides the box
PPC_FUNC(GUEST(Occluders_Miss)) {
    if (!g_shaft_count || uint32_t(ctx.r[5]) != SYM_ViewOccluders) {
        GUEST_ORIG(Occluders_Miss)(ctx, base);
        return;
    }
    ctx.r[3] = !Hidden(uint32_t(ctx.r[3]), uint32_t(ctx.r[4]));
}
