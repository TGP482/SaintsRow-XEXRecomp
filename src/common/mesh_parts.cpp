#include "common/mesh_parts.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <unordered_map>

#include "kernel/kernel.h"

using namespace kernel;

namespace sr {

LoosePart g_steering_wheel;
LoosePart g_gun_pump;

namespace {

// a mesh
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

constexpr float kWeld = 1000.0f;  // corners within a millimetre are one
constexpr uint32_t kMostDraws = 256;

// where a moved part draws and for what
thread_local uint32_t g_moved_place = 0;
thread_local uint32_t g_moved_object = 0;

uint64_t WeldKey(Vec v) {
    auto part = [](float x) { return uint64_t(std::lround(x * kWeld)) & 0x1FFFFF; };
    return part(v.x) << 42 | part(v.y) << 21 | part(v.z);
}

// takes one of a mesh's draws apart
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

uint32_t NearestDetail(uint32_t mesh) { return R32(R32(mesh + kMeshInfo) + kDetails); }

// draws a mesh's draws again without the part's strips, then those alone where it is moved to
bool DrawApart(PPCContext& ctx, uint8_t* base, PPCFunc* draw, const LoosePart& part) {
    uint32_t mesh = uint32_t(ctx.r[3]);
    uint32_t detail = R32(mesh + kDrawDetail);
    uint32_t count = R16(detail + kDrawCount);
    bool has_it = part.object && R32(mesh + kDrawPlace) == part.object + kObjectPlace;
    if (!has_it || R32(detail + kBuffers) != part.buffers || !count) return false;
    if (count + 2 * part.strips.size() > kMostDraws) return false;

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
    List moved{body.draws + kListSize, body.overrides + kListSize};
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
        for (const Strip& strip : part.strips) {
            if (strip.first < first || strip.last + 3 > end) continue;
            add(body, at, strip.first + 2);
            add(moved, strip.first - ((strip.first - first) & 1), strip.last + 3);
            at = strip.last + 1;
            at += (at - first) & 1;
        }
        add(body, at, end);
    }
    if (!moved.count) return false;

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
    WritePlace(scratch, scratch + 12, ReadPlace(place, rows) * part.moved);
    W32(mesh + kDrawPlace, scratch);
    W32(mesh + kDrawRows, scratch + 12);
    g_moved_place = scratch;
    g_moved_object = part.object;
    draw_these(moved);
    g_moved_place = 0;
    W32(mesh + kDrawPlace, place);
    W32(mesh + kDrawRows, rows);
    W32(mesh + kDrawDetail, detail);
    W32(mesh + kDrawOverrides, overrides);
    return true;
}

}  // namespace

MeshKey KeyOf(uint32_t mesh) {
    uint32_t buffers = R32(NearestDetail(mesh) + kBuffers);
    return {buffers, R32(buffers + kVertexCount)};
}

Vec MeshPieces::Corner(uint32_t at) const {
    return corners[std::min(size_t(R16(indices + at * 2)), corners.size() - 1)];
}

MeshPieces TakeApart(uint32_t mesh, const Place& off) {
    uint32_t detail = NearestDetail(mesh);
    uint32_t buffers = R32(detail + kBuffers);
    uint32_t vertices = R32(buffers + kVertices);
    uint32_t index_count = R16(buffers + kIndexCount);
    uint32_t stride = R16(buffers + kStride);
    MeshPieces parts;
    parts.indices = R32(buffers + kIndices);
    if (!vertices || !parts.indices) return parts;
    parts.corners.resize(R16(buffers + kVertexCount));
    for (uint32_t i = 0; i < parts.corners.size(); i++) {
        parts.corners[i] = Unturned(off, ReadVec(vertices + i * stride) - off.at);
    }
    for (uint32_t i = 0; i < R16(detail + kDrawCount); i++) {
        uint32_t draw = R32(detail + kDraws) + i * kDrawSize;
        uint32_t first = R32(draw);
        AddPieces(parts.pieces, parts.corners, parts.indices, first, std::min(first + R16(draw + 4), index_count));
    }
    return parts;
}

bool DrawParts(PPCContext& ctx, uint8_t* base, PPCFunc* draw) {
    return DrawApart(ctx, base, draw, g_steering_wheel) || DrawApart(ctx, base, draw, g_gun_pump);
}

uint32_t ObjectAt(uint32_t place) { return place == g_moved_place ? g_moved_object : place - kObjectPlace; }

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(Mesh_Draw));
PPC_EXTERN_FUNC(GUEST_ORIG(Mesh_DrawDepth));

// r3 what to draw and where, on a render thread
PPC_FUNC(GUEST(Mesh_Draw)) {
    if (!sr::DrawParts(ctx, base, GUEST_ORIG(Mesh_Draw))) GUEST_ORIG(Mesh_Draw)(ctx, base);
}

PPC_FUNC(GUEST(Mesh_DrawDepth)) {
    if (!sr::DrawParts(ctx, base, GUEST_ORIG(Mesh_DrawDepth))) GUEST_ORIG(Mesh_DrawDepth)(ctx, base);
}
