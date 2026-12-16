// The DRAW DISTANCE settings, multipliers on how far the game draws objects and keeps their detail. A streamed
// chunk's object draws while its squared distance from the camera is within its own (82129550), or its group's for
// grouped clutter such as fences and cones (821268B8). A render item takes the first of its LOD distances that holds
// its view depth (82233E70, every item's vtable), and a tree fades through its LODs over a range scaled by
// Tree_lod_scale (8251A260).
// A small vehicle part draws within Component_distance_cull_distance (82566ED8).
// The city draws from a list baked per camera cell (825C4030, trees 825C43D8), made at the stock distances, so whatever
// is past its stock distance is added here, as much as the render lists hold.
#include <algorithm>
#include <utility>
#include <vector>

#include "common/settings.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr uint32_t kThreadContext = 0x1E0C;
constexpr uint32_t kEyeToFrustum = 0x30;  // the view frustum follows the eye in the context
constexpr float kDistanceScale = 0.7697514f;  // on every distance the game measures (821287B0)

// a streamed chunk
constexpr uint32_t kChunkId = 0x08;
constexpr uint32_t kChunkGroups = 0xD0;
constexpr uint32_t kChunkObjectCount = 0xD4;
constexpr uint32_t kChunkObjects = 0xD8;
constexpr uint32_t kChunkTreeCount = 0x194;
constexpr uint32_t kChunkTrees = 0x198;
constexpr uint32_t kChunkTreeRuntimes = 0x19C;
constexpr uint32_t kChunkDrawnBytes = 8;

// its objects, the box's min first
constexpr uint32_t kObjectBytes = 0x50;
constexpr uint32_t kObjectReach = 0x1C;
constexpr uint32_t kObjectFlags = 0x20;
constexpr uint32_t kObjectGroup = 0x32;
constexpr uint32_t kNeverDrawn = 0x40388020;
constexpr uint32_t kGrouped = 0x200;

// its groups of clutter
constexpr uint32_t kGroupBytes = 0x30;
constexpr uint32_t kGroupBox = 0x10;
constexpr uint32_t kGroupReach = 0x2C;

constexpr uint32_t kBoxMax = 0x10;  // from a box's min

constexpr uint32_t kTreeBytes = 0x60;
constexpr uint32_t kTreePosition = 0x0C;
constexpr uint32_t kTreeSize = 0x3C;
constexpr uint32_t kTreeReach = 0x50;
constexpr uint32_t kRuntimeBytes = 0x14;
constexpr uint32_t kRuntimeVisible = 0x0C;
constexpr uint32_t kRuntimeFrame = 0x10;

// the render items' pool, emptied each frame
constexpr uint32_t kPoolMemory = 0x04;
constexpr uint32_t kPoolSize = 0x38;
constexpr uint32_t kItemBytes = 0x400000;  // the game's 1,000,000 runs out

constexpr int kListEntries = 1900;  // of the opaque list's 2500, the rest for people, cars and shadow casters
constexpr int kFarTrees = 300;
constexpr float kTooSmall = 12500;  // squared distance over squared size, about 8 pixels at 1080p

struct Far {
    float rank;  // squared distance over a tree's squared stock distance, or an object's squared size
    uint32_t chunk;
    uint32_t index;  // the object, or the tree's runtime
};

int g_room = 0;  // the entries trees leave to the city
int g_baked = 0;  // the entries the baked list takes of them
std::vector<uint32_t> g_far_trees;  // runtimes, sorted

double Squared(uint32_t multiplier) { return double(multiplier) * multiplier; }

float DistanceSquared(uint32_t lo, uint32_t hi, uint32_t eye) {
    float sum = 0;
    for (uint32_t i = 0; i < 12; i += 4) {
        float e = GF(eye + i);
        float d = std::max({GF(lo + i) - e, e - GF(hi + i), 0.0f}) * kDistanceScale;
        sum += d * d;
    }
    return sum;
}

// as 824A00D0: out once the corner deepest inside a plane is outside it
bool InView(uint32_t frustum, uint32_t lo, uint32_t hi, float margin = 0) {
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

uint32_t ViewFrustum(PPCContext& ctx) {
    return R32(R32(uint32_t(ctx.r[13])) + kThreadContext) + XDK_Context_Frustum;
}

bool ChunkDrawn(uint32_t chunk) { return R8(SYM_ChunkDrawn + R8(chunk + kChunkId) * kChunkDrawnBytes); }

// with too many, the lowest ranks
void Keep(std::vector<Far>& list, int room) {
    size_t count = std::min(list.size(), size_t(std::max(room, 0)));
    std::nth_element(list.begin(), list.begin() + count, list.end(),
                     [](const Far& a, const Far& b) { return a.rank < b.rank; });
    list.resize(count);
}

// an object's squared distance and squared stock distance, its group's for clutter
struct Distances {
    float now;
    float stock;
};

Distances ObjectDistances(uint32_t chunk, uint32_t object, uint32_t eye) {
    uint32_t box = object;
    uint32_t reach = object + kObjectReach;
    if (R32(object + kObjectFlags) & kGrouped) {
        uint32_t group = R32(chunk + kChunkGroups) + R16(object + kObjectGroup) * kGroupBytes;
        box = group + kGroupBox;
        reach = group + kGroupReach;
    }
    return {DistanceSquared(box, box + kBoxMax, eye), GF(reach)};
}

float SizeSquared(uint32_t lo, uint32_t hi) {
    float sum = 0;
    for (uint32_t i = 0; i < 12; i += 4) {
        float side = GF(hi + i) - GF(lo + i);
        sum += side * side;
    }
    return sum;
}

uint32_t ChunkObject(uint32_t chunk, uint64_t index) {
    return R32(chunk + kChunkObjects) + uint32_t(index) * kObjectBytes;
}

}  // namespace

// f2 the object's squared draw distance, before the compare with f1 its squared distance from the camera
void ObjectDrawDistance(PPCContext& ctx, uint8_t*) { ctx.f[2] *= Squared(sr::Get().object_distance); }

// f31 the group's squared draw distance, before the compare with f1 the group's squared distance from the camera
void GroupDrawDistance(PPCContext& ctx, uint8_t*) { ctx.f[31] *= Squared(sr::Get().object_distance); }

// f0 the item's view depth, before the walk over its LOD distances
void ItemLodDepth(PPCContext& ctx, uint8_t*) { ctx.f[0] /= sr::Get().detail_distance; }

// f13 Tree_lod_scale, just loaded
void TreeLodScale(PPCContext& ctx, uint8_t*) { ctx.f[13] *= sr::Get().detail_distance; }

// f0 Component_distance_cull_distance, before the compare with f1 the vehicle part's view depth
void VehiclePartDistance(PPCContext& ctx, uint8_t*) { ctx.f[0] *= sr::Get().detail_distance; }

// f29 the squared draw distance of trees without their own, after the baked list marked its trees visible. Marks the
// far ones in view the same way.
void FindFarTrees(PPCContext& ctx, uint8_t*) {
    static std::vector<Far> far_trees;
    g_far_trees.clear();
    const sr::Settings& s = sr::Get();
    if (s.detail_distance <= 1 && s.object_distance <= 1) return;
    float most = float(Squared(s.detail_distance));
    static const uint32_t pool = mem::AllocSystem(kItemBytes);
    W32(SYM_RenderItems + kPoolMemory, pool);  // first, jobs read the size before it
    W32(SYM_RenderItems + kPoolSize, kItemBytes);
    uint32_t frustum = ViewFrustum(ctx);
    g_room = kListEntries;
    far_trees.clear();
    for (uint32_t c = 0; c < R32(SYM_ChunkCount); c++) {
        uint32_t chunk = R32(SYM_Chunks + c * 4);
        if (!ChunkDrawn(chunk)) continue;
        for (uint32_t i = 0; i < R32(chunk + kChunkTreeCount); i++) {
            uint32_t tree = R32(chunk + kChunkTrees) + i * kTreeBytes;
            uint32_t at = tree + kTreePosition;
            float own = GF(tree + kTreeReach);
            float over = DistanceSquared(at, at, frustum - kEyeToFrustum) / (own ? own : float(ctx.f[29]));
            if (!(over <= most) || !InView(frustum, at, at, GF(tree + kTreeSize))) continue;
            if (over > 1) far_trees.push_back({over, c, R32(chunk + kChunkTreeRuntimes) + i * kRuntimeBytes});
            else g_room--;
        }
    }
    Keep(far_trees, kFarTrees);
    g_room -= int(far_trees.size());
    for (const Far& t : far_trees) {
        W8(t.index + kRuntimeVisible, 1);
        W32(t.index + kRuntimeFrame, R32(SYM_FrameCount));
        g_far_trees.push_back(t.index);
    }
    std::sort(g_far_trees.begin(), g_far_trees.end());
}

// f31 the distance to the tree whose runtime is r29, f0 its squared draw distance
void TreeDistance(PPCContext& ctx, uint8_t*) {
    if (std::binary_search(g_far_trees.begin(), g_far_trees.end(), uint32_t(ctx.r[29]))) {
        ctx.f[31] /= sr::Get().detail_distance;
    }
}

PPC_EXTERN_FUNC(GUEST_ORIG(City_QueueObject));

// (chunk, object, frustum, job group)
PPC_FUNC(GUEST(City_QueueObject)) {
    uint32_t object = ChunkObject(R32(SYM_Chunks + uint32_t(ctx.r[3]) * 4), ctx.r[4]);
    if (InView(ViewFrustum(ctx), object, object + kBoxMax)) g_baked++;
    GUEST_ORIG(City_QueueObject)(ctx, base);
}

// with the camera cell's baked list queued and its last batch not sent yet
void QueueFarObjects(PPCContext& ctx, uint8_t*) {
    static std::vector<Far> far_objects;
    int room = g_room - std::exchange(g_baked, 0);
    float most = float(Squared(sr::Get().object_distance));
    if (most <= 1) return;
    uint32_t frustum = ViewFrustum(ctx);
    far_objects.clear();
    for (uint32_t c = 0; c < R32(SYM_ChunkCount); c++) {
        uint32_t chunk = R32(SYM_Chunks + c * 4);
        if (!ChunkDrawn(chunk)) continue;
        for (uint32_t i = 0; i < R32(chunk + kChunkObjectCount); i++) {
            uint32_t object = ChunkObject(chunk, i);
            if (R32(object + kObjectFlags) & kNeverDrawn) continue;
            Distances d = ObjectDistances(chunk, object, frustum - kEyeToFrustum);
            if (d.now <= d.stock || !(d.now <= d.stock * most)) continue;
            float rank = d.now / SizeSquared(object, object + kBoxMax);
            if (rank < kTooSmall && InView(frustum, object, object + kBoxMax)) far_objects.push_back({rank, c, i});
        }
    }
    Keep(far_objects, room);
    for (const Far& o : far_objects)
        CallGuest(ctx, SYM_City_QueueObject, {o.chunk, o.index, frustum, R32(SYM_CityJobs)});
    g_baked = 0;
}

PPC_EXTERN_FUNC(GUEST_ORIG(City_CastsShadow));

// No stencil shadow past the stock distance: the lights ask for objects left out too, whose shadow then draws alone.
PPC_FUNC(GUEST(City_CastsShadow)) {
    uint32_t chunk = R32(SYM_Chunks + uint32_t(ctx.r[3]) * 4);
    Distances d = ObjectDistances(chunk, ChunkObject(chunk, ctx.r[4]), ViewFrustum(ctx) - kEyeToFrustum);
    if (d.now > d.stock) {
        ctx.r[3] = 0;
        return;
    }
    GUEST_ORIG(City_CastsShadow)(ctx, base);
}
