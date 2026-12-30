// The wheel is part of the car's body. Two tags on the mesh say roughly where it is, so its rim and what lies within
// that are looked up there once for each car and then drawn on their own, turned
#include "common/steering_wheel.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>
#include <unordered_map>
#include <vector>

#include "common/first_person.h"
#include "common/head_view.h"
#include "common/lean_out.h"
#include "kernel/kernel.h"

using namespace kernel;

namespace sr {
namespace {

// human
constexpr uint32_t kAction = 0x2F4;  // the one it plays, -1 for none
constexpr uint32_t kFirstFire = 0x8F;  // of a driver
constexpr uint32_t kLastFire = 0x92;
constexpr uint32_t kObjectSize = 0x10;  // of Objects

// vehicle
constexpr uint32_t kPosition = 0x14;
constexpr uint32_t kRows = 0x20;
constexpr uint32_t kPartCount = 0xF8;
constexpr uint32_t kParts = 0xFC;
constexpr uint32_t kMiddleTag = 0xB5B4;  // of its body's mesh, -1 for none
constexpr uint32_t kTopTag = 0xB5B8;
constexpr uint32_t kIsBuilt = 0xC47C;  // u8
constexpr uint32_t kKind = 0xC494;
// a part
constexpr uint32_t kPartSize = 0x2B0;
constexpr uint32_t kPartType = 0x68;
constexpr uint32_t kFrontWheel = 2;  // a kPartType
constexpr uint32_t kPartFlags = 0x6C;
constexpr uint32_t kGone = 0xE0000;
constexpr uint32_t kPartRows = 0x280;
// a kind of vehicle
constexpr uint32_t kBody = 0x10;
constexpr uint32_t kBodyMesh = 0x3C;
constexpr uint32_t kBodyLoaded = 0x5C;  // u8

// a mesh
constexpr uint32_t kTags = 0x10;
constexpr uint32_t kTagSize = 0x60;
constexpr uint32_t kTagPlace = 0x44;
constexpr uint32_t kMeshInfo = 0x30;
constexpr uint32_t kDetails = 0x20;  // of kMeshInfo, the nearest first
// one of kDetails, and what Mesh_Draw is given
constexpr uint32_t kDrawCount = 2;  // u16
constexpr uint32_t kDraws = 4;      // u32 first index, u16 how many, u16 material
constexpr uint32_t kBuffers = 8;
constexpr uint32_t kDetailSize = 0x10;
constexpr uint32_t kDrawSize = 8;
// kBuffers
constexpr uint32_t kVertices = 4;
constexpr uint32_t kIndices = 8;
constexpr uint32_t kVertexCount = 0xC;  // u16, then the indices'
constexpr uint32_t kIndexCount = 0xE;
constexpr uint32_t kStride = 0x10;  // u16, the place comes first
// what Mesh_Draw takes
constexpr uint32_t kDrawPlace = 8;
constexpr uint32_t kDrawRows = 0xC;
constexpr uint32_t kDrawDetail = 0x18;
constexpr uint32_t kDrawOverrides = 0x3C;  // the car's own colours and textures by draw, 0 for none
constexpr uint32_t kOverrideSize = 0x54;
constexpr uint32_t kObjectPlace = 8;       // of the object it draws

// a rim, in metres: its size, how far off the tags' middle and how thick with its tilt
constexpr float kSmallest = 0.24f;
constexpr float kLargest = 0.6f;
constexpr float kMostOff = 0.12f;
constexpr float kFlat = 0.2f;
constexpr float kRound = 0.3f;  // of its size, that it is wider than high at most
constexpr uint32_t kFewest = 40;  // triangles
constexpr float kThickness = 0.4f;  // of the rim, from its edge to its middle
constexpr float kInnermost = 0.75f;  // of its edge, further in are the spokes
constexpr float kUsualThickness = 0.039f;
constexpr float kUneven = 0.08f;  // of its size, a rim of flat pieces at most
constexpr uint32_t kCuts = 72;
// the rest of the wheel: past the rim's edge, towards the driver and down the column
constexpr float kPastRim = 0.02f;
constexpr float kNearer = -0.06f;
constexpr float kFurther = 0.13f;
constexpr float kWeld = 1000.0f;  // corners within a millimetre are one

constexpr float kDegree = std::numbers::pi_v<float> / 180.0f;
constexpr float kTurn = 360 * kDegree;
constexpr float kGear = 2.2f;  // the wheel's turn for that of the tyres, at their usual 35 degrees one hand can follow
constexpr float kMostTurned = 80 * kDegree;
constexpr float kHoldSeconds = 0.35f;
constexpr float kLongestFrame = 0.1f;

constexpr uint32_t kMostDraws = 256;

// triangles of a strip, by the index each starts at
struct Strip {
    uint32_t first, last;
};

struct Model {
    uint32_t mesh = 0, buffers = 0, counts = 0;
    Vec tag{};
    Place middle;  // of the wheel, off the car
    float rim = 0.0f;  // metres from the middle to that of the rim, roughly
    std::vector<Vec> ring;  // the rim's triangles, off the middle
    float thick = kUsualThickness;
    float depth = 0.0f;  // of the rim's middle, down the column
    std::vector<Strip> strips;
};

Model g_model;
SteeringWheel g_wheel;
uint32_t g_car = 0;     // the one he is in, 0 for none with a wheel
Place g_turn;           // of the wheel on its car
uint32_t g_object = 0;  // draws that car's body this frame

// triangles that touch, off the tags
struct Piece {
    std::vector<Strip> strips;
    std::vector<Vec> corners;
    uint32_t triangles = 0;
};

struct Box {
    Vec low, high;

    Vec Size() const { return high - low; }
    Vec Middle() const { return Mix(low, high, 0.5f); }
};

Box BoxOf(const std::vector<Vec>& corners, const Place& from) {
    constexpr float kFar = 1e6f;
    Box box{{kFar, kFar, kFar}, {-kFar, -kFar, -kFar}};
    for (Vec corner : corners) {
        Vec v = Unturned(from, corner - from.at);
        box.low = {std::min(box.low.x, v.x), std::min(box.low.y, v.y), std::min(box.low.z, v.z)};
        box.high = {std::max(box.high.x, v.x), std::max(box.high.y, v.y), std::max(box.high.z, v.z)};
    }
    return box;
}

uint64_t WeldKey(Vec v) {
    auto part = [](float x) { return uint64_t(std::lround(x * kWeld)) & 0x1FFFFF; };
    return part(v.x) << 42 | part(v.y) << 21 | part(v.z);
}

// takes one of the mesh's draws apart
void AddPieces(std::vector<Piece>& pieces, const std::vector<Vec>& corners, uint32_t indices, uint32_t first,
               uint32_t end) {
    std::vector<uint32_t> parent(corners.size());
    std::iota(parent.begin(), parent.end(), 0);
    auto root = [&](uint32_t i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };
    auto corner = [&](uint32_t at) { return std::min(uint32_t(R16(indices + at * 2)), uint32_t(corners.size() - 1)); };
    auto flat = [&](uint32_t at) {
        uint32_t a = corner(at), b = corner(at + 1), c = corner(at + 2);
        return a == b || b == c || a == c;
    };
    std::unordered_map<uint64_t, uint32_t> welded;
    for (uint32_t at = first; at + 2 < end; at++) {
        if (flat(at)) continue;
        for (uint32_t k = 0; k < 3; k++) {
            uint32_t v = corner(at + k);
            parent[root(v)] = root(welded.try_emplace(WeldKey(corners[v]), v).first->second);
            parent[root(v)] = root(corner(at));
        }
    }
    std::unordered_map<uint32_t, uint32_t> by_root;
    auto piece_of = [&](uint32_t v) -> uint32_t {
        auto [found, added] = by_root.try_emplace(root(v), uint32_t(pieces.size()));
        if (added) pieces.emplace_back();
        return found->second;
    };
    for (const auto& [key, v] : welded) {
        uint32_t piece = piece_of(v);
        pieces[piece].corners.push_back(corners[v]);
    }
    uint32_t last = ~0u;
    for (uint32_t at = first; at + 2 < end; at++) {
        if (flat(at)) continue;
        uint32_t piece = piece_of(corner(at));
        if (piece != last) pieces[piece].strips.push_back({at, at});
        pieces[piece].strips.back().last = at;
        pieces[piece].triangles++;
        last = piece;
    }
}

// upright and level with the rim, which the tags often aren't
Place LevelWith(const Piece& rim) {
    Vec middle{};
    for (Vec v : rim.corners) middle = middle + v * (1.0f / float(rim.corners.size()));
    // the plane that is closest to all of it
    float xx = 0, xy = 0, yy = 0, xz = 0, yz = 0;
    for (Vec v : rim.corners) {
        Vec d = v - middle;
        xx += d.x * d.x, xy += d.x * d.y, yy += d.y * d.y, xz += d.x * d.z, yz += d.y * d.z;
    }
    float whole = xx * yy - xy * xy;
    Place level;
    level.row[2] = Unit({(xy * yz - yy * xz) / whole, (xy * xz - xx * yz) / whole, 1});
    level.row[0] = Unit(Cross({0, 1, 0}, level.row[2]));
    level.row[1] = Cross(level.row[2], level.row[0]);
    level.at = Turned(level, BoxOf(rim.corners, level).Middle());
    return level;
}

// where a half plane to the right of the top cuts the rim: how far out, then down the column
Box CutRing(const Model& model, float right) {
    Vec out = {std::sin(right), std::cos(right), 0};
    Vec along = {-out.y, out.x, 0};
    std::vector<Vec> cuts;
    for (size_t i = 0; i < model.ring.size(); i++) {
        Vec a = model.ring[i];
        Vec b = model.ring[i % 3 == 2 ? i - 2 : i + 1];
        float from = Dot(a, along), to = Dot(b, along);
        if ((from < 0) == (to < 0)) continue;
        Vec cut = Mix(a, b, from / (from - to));
        float far = Dot(cut, out);
        if (far > model.rim * kInnermost) cuts.push_back({far, 0, cut.z});
    }
    return BoxOf(cuts, {});
}

// a spoke makes some of the cuts thicker
void MeasureRim(Model& model) {
    std::vector<float> thick, depth;
    for (uint32_t i = 0; i < kCuts; i++) {
        Box cut = CutRing(model, kTurn * float(i) / kCuts);
        Vec size = cut.Size();
        if (size.x <= 0) continue;
        thick.push_back((size.x + size.z) / 2);
        depth.push_back(cut.Middle().z);
    }
    if (thick.empty()) return;
    auto middle = [](std::vector<float>& of) {
        std::nth_element(of.begin(), of.begin() + of.size() / 2, of.end());
        return of[of.size() / 2];
    };
    model.thick = middle(thick);
    model.depth = middle(depth);
}

// the largest ring about the tags and what lies within it
void FindStrips(Model& model, uint32_t detail) {
    uint32_t vertices = R32(model.buffers + kVertices);
    uint32_t indices = R32(model.buffers + kIndices);
    uint32_t index_count = R16(model.buffers + kIndexCount);
    uint32_t stride = R16(model.buffers + kStride);
    if (!vertices || !indices) return;
    std::vector<Vec> corners(R16(model.buffers + kVertexCount));
    for (uint32_t i = 0; i < corners.size(); i++) {
        corners[i] = Unturned(model.middle, ReadVec(vertices + i * stride) - model.middle.at);
    }
    std::vector<Piece> pieces;
    for (uint32_t i = 0; i < R16(detail + kDrawCount); i++) {
        uint32_t draw = R32(detail + kDraws) + i * kDrawSize;
        uint32_t first = R32(draw);
        AddPieces(pieces, corners, indices, first, std::min(first + R16(draw + 4), index_count));
    }
    const Piece* rim = nullptr;
    float largest = kSmallest;
    for (const Piece& piece : pieces) {
        Box box = BoxOf(piece.corners, {});
        Vec size = box.Size();
        Vec off = box.Middle();
        float across = (size.x + size.y) / 2;
        bool ring = across < kLargest && std::abs(size.x - size.y) < across * kRound && size.z < kFlat;
        bool there = std::hypot(off.x, off.y) < kMostOff && std::abs(off.z) < kMostOff;
        if (!ring || !there || piece.triangles < kFewest || across <= largest) continue;
        largest = across;
        rim = &piece;
    }
    Place level;
    float edge = model.rim;
    if (rim) {
        level = LevelWith(*rim);
        Vec size = BoxOf(rim->corners, level).Size();
        edge = (size.x + size.y) / 4;
        model.rim = edge - size.z * kThickness;
        for (const Strip& strip : rim->strips) {
            for (uint32_t at = strip.first; at <= strip.last; at++) {
                for (uint32_t k = 0; k < 3; k++) {
                    uint32_t corner = std::min(uint32_t(R16(indices + (at + k) * 2)), uint32_t(corners.size() - 1));
                    model.ring.push_back(Unturned(level, corners[corner] - level.at));
                }
            }
        }
        MeasureRim(model);
    }
    for (const Piece& piece : pieces) {
        bool within = std::all_of(piece.corners.begin(), piece.corners.end(), [&](Vec corner) {
            Vec v = Unturned(level, corner - level.at);
            return v.z > kNearer && v.z < kFurther && std::hypot(v.x, v.y) < edge + kPastRim;
        });
        if (within) model.strips.insert(model.strips.end(), piece.strips.begin(), piece.strips.end());
    }
    std::sort(model.strips.begin(), model.strips.end(), [](Strip a, Strip b) { return a.first < b.first; });
    model.middle = model.middle * level;
}

// the car's, looked up again only for another one
bool FindModel(uint32_t car) {
    uint32_t kind = R32(car + kKind);
    if (R8(car + kIsBuilt) != 1 || !kind || R8(kind + kBodyLoaded) != 1) return false;
    int32_t middle_tag = int32_t(R32(car + kMiddleTag));
    int32_t top_tag = int32_t(R32(car + kTopTag));
    uint32_t mesh = R32(R32(kind + kBody) + kBodyMesh);
    if (!mesh || middle_tag < 0 || top_tag < 0) return false;
    uint32_t detail = R32(R32(mesh + kMeshInfo) + kDetails);
    uint32_t tags = R32(mesh + kTags);
    Vec middle = ReadVec(tags + middle_tag * kTagSize + kTagPlace);
    Vec up = ReadVec(tags + top_tag * kTagSize + kTagPlace) - middle;
    Model model;
    model.mesh = mesh;
    model.buffers = R32(detail + kBuffers);
    model.counts = R32(model.buffers + kVertexCount);
    if (model.mesh == g_model.mesh && model.buffers == g_model.buffers && model.counts == g_model.counts &&
        Length(middle - g_model.tag) < 0.001f) {
        return true;
    }
    model.tag = middle;
    model.middle.at = middle;
    model.middle.row[1] = Unit(up);
    model.middle.row[2] = Unit(Cross({1, 0, 0}, model.middle.row[1]));
    model.middle.row[0] = Cross(model.middle.row[1], model.middle.row[2]);
    model.rim = Length(up);
    FindStrips(model, detail);
    g_model = std::move(model);
    return true;
}

// radians the front tyres point to the right of the car. An axle turned right round gives the same
float TyreTurn(uint32_t car, const Place& place) {
    for (uint32_t i = 0; i < R32(car + kPartCount); i++) {
        uint32_t part = car + kParts + i * kPartSize;
        if (R32(part + kPartType) != kFrontWheel || (R32(part + kPartFlags) & kGone)) continue;
        Vec axle = Unturned(place, ReadVec(part + kPartRows));
        return std::abs(axle.x) > 0.1f ? std::atan(-axle.z / axle.x) : 0.0f;
    }
    return 0.0f;
}

// draws a mesh's draws again without the wheel's strips, then those alone with it turned
bool DrawApart(PPCContext& ctx, uint8_t* base, PPCFunc* draw) {
    uint32_t mesh = uint32_t(ctx.r[3]);
    uint32_t detail = R32(mesh + kDrawDetail);
    uint32_t count = R16(detail + kDrawCount);
    bool wheel = g_object && R32(mesh + kDrawPlace) == g_object + kObjectPlace;
    if (!wheel || R32(detail + kBuffers) != g_model.buffers || !count) return false;
    if (count + 2 * g_model.strips.size() > kMostDraws) return false;

    // a place and its rows, a kDetails entry, then both lists of draws and their overrides
    struct List {
        uint32_t draws, overrides;
        uint32_t count = 0;
    };
    constexpr uint32_t kListSize = kMostDraws * (kDrawSize + kOverrideSize);
    thread_local const uint32_t scratch = mem::AllocSystem(0x40 + 2 * kListSize);
    uint32_t own_detail = scratch + 0x30;
    uint32_t overrides = R32(mesh + kDrawOverrides);
    List body{scratch + 0x40, scratch + 0x40 + kMostDraws * kDrawSize};
    List turned{body.draws + kListSize, body.overrides + kListSize};
    for (uint32_t i = 0; i < count; i++) {
        uint32_t from = R32(detail + kDraws) + i * kDrawSize;
        uint32_t first = R32(from);
        uint32_t end = first + R16(from + 4);
        // a strip keeps which way its triangles face by starting an even step in, what it steps over is flat
        auto add = [&](List& list, uint32_t start, uint32_t stop) {
            if (stop < start + 3) return;
            uint32_t at = list.draws + list.count * kDrawSize;
            W32(at, start);
            W32(at + 4, (stop - start) << 16 | R16(from + 6));
            for (uint32_t k = 0; overrides && k < kOverrideSize; k += 4) {
                W32(list.overrides + list.count * kOverrideSize + k, R32(overrides + i * kOverrideSize + k));
            }
            list.count++;
        };
        uint32_t at = first;
        for (const Strip& strip : g_model.strips) {
            if (strip.first < first || strip.last + 3 > end) continue;
            add(body, at, strip.first + 2);
            add(turned, strip.first - ((strip.first - first) & 1), strip.last + 3);
            at = strip.last + 1;
            at += (at - first) & 1;
        }
        add(body, at, end);
    }
    if (!turned.count) return false;

    uint64_t args[] = {ctx.r[3], ctx.r[4], ctx.r[5], ctx.r[6], ctx.r[7]};
    auto draw_these = [&](const List& list) {
        for (uint32_t i = 0; i < kDetailSize; i += 4) W32(own_detail + i, R32(detail + i));
        W32(own_detail, (R32(detail) & 0xFFFF0000) | list.count);
        W32(own_detail + kDraws, list.draws);
        if (overrides) W32(mesh + kDrawOverrides, list.overrides);
        W32(mesh + kDrawDetail, own_detail);
        std::copy(std::begin(args), std::end(args), &ctx.r[3]);
        draw(ctx, base);
    };
    uint32_t place = R32(mesh + kDrawPlace);
    uint32_t rows = R32(mesh + kDrawRows);
    if (body.count) draw_these(body);
    WritePlace(scratch, scratch + 12, ReadPlace(place, rows) * g_turn);
    W32(mesh + kDrawPlace, scratch);
    W32(mesh + kDrawRows, scratch + 12);
    draw_these(turned);
    W32(mesh + kDrawPlace, place);
    W32(mesh + kDrawRows, rows);
    W32(mesh + kDrawDetail, detail);
    W32(mesh + kDrawOverrides, overrides);
    return true;
}

}  // namespace

void TurnSteeringWheel(uint32_t player, bool drives) {
    g_object = 0;
    uint32_t handle = player ? R32(player + XDK_Human_Vehicle) : 0;
    uint32_t car = handle ? R32(SYM_Objects + (handle & 0xFFFF) * kObjectSize) : 0;
    g_car = car && FindModel(car) ? car : 0;
    if (!g_car) {
        g_wheel = {};
        return;
    }
    Place place = ReadPlace(car + kPosition, car + kRows);
    float turned = std::clamp(TyreTurn(car, place) * kGear, -kMostTurned, kMostTurned);
    Place wheel = g_model.middle * TurnedBy(0, 0, turned);
    g_turn = wheel * Inverse(g_model.middle);
    g_wheel.at = place * wheel;
    g_wheel.turned = turned;

    // the game's own animations take the hand off it, but he steers on while he shoots
    float seconds = std::min(GF(SYM_FrameTime), kLongestFrame);
    uint32_t action = R32(player + kAction);
    bool busy = int32_t(action) >= 0 && (action < kFirstFire || action > kLastFire);
    g_wheel.held = std::clamp(g_wheel.held + (drives && !busy ? seconds : -seconds) / kHoldSeconds, 0.0f, 1.0f);
}

const SteeringWheel& WheelInHand() { return g_wheel; }

RimCut CutRim(float right) {
    Vec out = {std::sin(right), std::cos(right), 0};
    Box cut = CutRing(g_model, right);
    float far = cut.Size().x > 0 ? cut.high.x - g_model.thick / 2 : g_model.rim;
    far = std::clamp(far, g_model.rim * (1 - kUneven), g_model.rim * (1 + kUneven));
    return {out * far + Vec{0, 0, g_model.depth}, g_model.thick};
}

void QueuedMesh(uint32_t mesh, uint32_t place, uint32_t entry) {
    if (g_car && entry && mesh == g_model.mesh && place == g_car + kPosition) g_object = R32(entry);
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(Mesh_Draw));
PPC_EXTERN_FUNC(GUEST_ORIG(Mesh_DrawDepth));

// r3 what to draw and where, on a render thread
PPC_FUNC(GUEST(Mesh_Draw)) {
    if (!sr::DrawApart(ctx, base, GUEST_ORIG(Mesh_Draw))) GUEST_ORIG(Mesh_Draw)(ctx, base);
}

PPC_FUNC(GUEST(Mesh_DrawDepth)) {
    if (!sr::DrawApart(ctx, base, GUEST_ORIG(Mesh_DrawDepth))) GUEST_ORIG(Mesh_DrawDepth)(ctx, base);
}
