// The streamed city's chunks and the detail of them in use (streaming.cpp, city_lods.cpp, draw_distance.cpp,
// occlusion.cpp)
#pragma once
#include <algorithm>
#include <vector>

#include "common/settings.h"
#include "xdk/hle.h"

namespace sr::city {

using namespace kernel;

constexpr float kDistanceScale = 0.7697514f;  // on every distance the game measures (821287B0)
constexpr uint32_t kThreadContext = 0x1E0C;
constexpr uint32_t kEyeToFrustum = 0x30;  // the view frustum follows the eye in the context

// a streamed chunk
constexpr uint32_t kChunkId = 0x08;
constexpr uint32_t kChunkStandInChunk = 0x09;  // u8, the always loaded chunk its stand ins are in, 0xFF none
constexpr uint32_t kChunkName = 0x10;
constexpr uint32_t kChunkFlags = 0x14;
constexpr uint32_t kChunkGroups = 0xD0;
constexpr uint32_t kChunkObjectCount = 0xD4;
constexpr uint32_t kChunkObjects = 0xD8;
constexpr uint32_t kChunkTreeCount = 0x194;
constexpr uint32_t kChunkTrees = 0x198;
constexpr uint32_t kChunkTreeRuntimes = 0x19C;
constexpr uint32_t kChunkStandInCount = 0x21C;
constexpr uint32_t kChunkStandIns = 0x220;
constexpr uint32_t kChunkDrawnBytes = 8;

// kChunkFlags
constexpr uint8_t kAlwaysLoaded = 0x80;
constexpr uint8_t kInterior = 0x40;
constexpr uint8_t kReady = 0x10;
constexpr uint8_t kStandInsShown = 0x04;  // in place of its detail

// its objects, the box's min first
constexpr uint32_t kObjectBytes = 0x50;
constexpr uint32_t kObjectReach = 0x1C;
constexpr uint32_t kObjectFlags = 0x20;
constexpr uint32_t kObjectGroup = 0x32;
constexpr uint32_t kObjectHidden = 0x4C;  // u16, not drawn unless 0
constexpr uint32_t kNeverDrawn = 0x40388020;
constexpr uint32_t kGrouped = 0x200;

constexpr uint32_t kBoxMax = 0x10;  // from a box's min

constexpr uint32_t kTreeBytes = 0x60;
constexpr uint32_t kTreePosition = 0x0C;
constexpr uint32_t kTreeSize = 0x3C;
constexpr uint32_t kTreeReach = 0x50;
constexpr uint32_t kRuntimeBytes = 0x14;
constexpr uint32_t kRuntimeModel = 0x00;
constexpr uint32_t kRuntimeBody = 0x04;
constexpr uint32_t kRuntimeShape = 0x08;
constexpr uint32_t kRuntimeVisible = 0x0C;
constexpr uint32_t kRuntimeFrame = 0x10;

// An object to draw, as City_QueueObject takes it
struct CityObject {
    uint32_t chunk;  // its place in the loaded chunks
    uint32_t index;
};

inline const char* GuestText(uint32_t text) { return static_cast<const char*>(HostPtr(text)); }

inline uint32_t ChunkAt(uint32_t place) { return R32(SYM_Chunks + place * 4); }

inline uint32_t ChunkObject(uint32_t chunk, uint64_t index) {
    return R32(chunk + kChunkObjects) + uint32_t(index) * kObjectBytes;
}

inline uint32_t ViewFrustum(PPCContext& ctx) {
    return R32(R32(uint32_t(ctx.r[13])) + kThreadContext) + XDK_Context_Frustum;
}

inline float DistanceSquared(uint32_t lo, uint32_t hi, uint32_t eye) {
    float sum = 0;
    for (uint32_t i = 0; i < 12; i += 4) {
        float e = GF(eye + i);
        float d = std::max({GF(lo + i) - e, e - GF(hi + i), 0.0f}) * kDistanceScale;
        sum += d * d;
    }
    return sum;
}

inline float SizeSquared(uint32_t lo, uint32_t hi) {
    float sum = 0;
    for (uint32_t i = 0; i < 12; i += 4) {
        float side = GF(hi + i) - GF(lo + i);
        sum += side * side;
    }
    return sum;
}

// as 824A00D0: out once the corner deepest inside a plane is outside it
inline bool InView(uint32_t frustum, uint32_t lo, uint32_t hi, float margin = 0) {
    uint32_t plane = frustum + XDK_Frustum_Planes;
    for (uint32_t count = R32(frustum); count; count--, plane += 16) {
        float d = GF(plane + 12);
        for (uint32_t i = 0; i < 12; i += 4) {
            float n = GF(plane + i);
            d += n * GF((n < 0 ? hi : lo) + i);
        }
        if (d >= margin) return false;
    }
    return true;
}

// WORLD CULLING is on streaming, in the single player city
bool Streaming();
// one of the chunks that come and go, with Streaming
bool Streamed(uint32_t chunk);
// the camera cell's baked list holds the chunk's objects
bool CellShows(uint32_t chunk);

// the objects in view the hidden stand_in covers, when the baked list has only the stand in, each once in a walk of it
const std::vector<CityObject>& DetailBehind(uint32_t stand_in, uint32_t frustum, uint32_t walk);

// With every chunk's detail swapped out: what the streamed chunks hold in place of others counts from 0 again, as
// the game's own load order left some of it off by one
void ForgetHeldStandIns();

// a building stands between the camera and the whole box
bool Hidden(uint32_t lo, uint32_t hi);

}  // namespace sr::city
