// MINIMAP SIZE: the minimap and all Minimap_Draw draws with it (blips, notoriety) shrink about the corner of the map's
// square nearest the screen's corner, so it keeps its margin there. Each 2D batch is scaled once the game filled it,
// and its clip rects with it.
#include "common/minimap.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iterator>
#include <vector>

#include "common/settings.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr uint32_t kVertexStride = 0x1C;  // x, y first
constexpr uint32_t kBitmapEntry = 0x14;   // BitmapSizes: u32 width, height
constexpr uint32_t kMostBitmaps = 0x4000;
constexpr uint32_t kMostSide = 4096;  // texels; past it the bitmap is not loaded
// large as the game, medium halfway, small, very small one more step
constexpr float kScales[] = {1.0f, 0.93636364f, 0.87272727f, 0.80909091f};

struct Batch {
    uint32_t vertices;
    uint32_t count;
};

struct Scaling {
    bool on = false;
    float x = 0.0f;  // the anchor
    float y = 0.0f;
    float k = 1.0f;
};

thread_local Scaling g_scaling;
thread_local std::vector<Batch> g_filled;

// as Minimap_Draw rounds a 2D offset or size it scaled
int32_t Round(float v) { return int32_t(v < 0.0f ? v - 0.5f : v + 0.5f); }

float Scale(float v, float anchor) { return anchor + (v - anchor) * g_scaling.k; }

// the corner of the square Minimap_Draw clips the map to (822ECDB0) nearest the screen's; false while not loaded
bool LatchAnchor() {
    uint32_t bitmap = R32(SYM_MinimapBitmap);
    if (bitmap >= kMostBitmaps) return false;
    uint32_t width = R32(SYM_BitmapSizes + bitmap * kBitmapEntry);
    uint32_t height = R32(SYM_BitmapSizes + bitmap * kBitmapEntry + 4);
    if (!width || !height || width > kMostSide || height > kMostSide) return false;
    float sx = GF(SYM_UiScaleX);
    float sy = GF(SYM_UiScaleY);
    float s = std::max(sx, sy);
    int32_t cx = int32_t(R32(SYM_UiCentreX));
    int32_t cy = int32_t(R32(SYM_UiCentreY));
    int32_t x = cx + Round(float(int32_t(R32(SYM_MinimapX))) * sx);
    int32_t y = cy + Round(float(int32_t(R32(SYM_MinimapY))) * sy);
    int32_t half_width = Round(float(width) * s) / 2;
    int32_t half_height = Round(float(height) * s) / 2;
    g_scaling.x = float(x < cx ? x - half_width : x + half_width);
    g_scaling.y = float(y < cy ? y - half_height : y + half_height);
    return true;
}

}  // namespace

namespace sr {

void ScaleMinimapBatches() {
    for (const Batch& b : g_filled) {
        for (uint32_t i = 0; i < b.count; i++) {
            uint32_t v = b.vertices + i * kVertexStride;
            W32(v, std::bit_cast<uint32_t>(Scale(GF(v), g_scaling.x)));
            W32(v + 4, std::bit_cast<uint32_t>(Scale(GF(v + 4), g_scaling.y)));
        }
    }
    g_filled.clear();
}

void NoteMinimapBatch(uint32_t vertices, uint32_t count) {
    if (g_scaling.on && vertices) g_filled.push_back({vertices, count});
}

void ScaleMinimapClip(PPCContext& ctx) {
    int32_t left = int32_t(ctx.r[3]);
    int32_t top = int32_t(ctx.r[4]);
    if (!g_scaling.on || (left <= 0 && top <= 0)) return;
    ctx.r[3] = uint32_t(int32_t(std::floor(Scale(float(left), g_scaling.x))));
    ctx.r[4] = uint32_t(int32_t(std::floor(Scale(float(top), g_scaling.y))));
    ctx.r[5] = uint32_t(int32_t(std::ceil(Scale(float(int32_t(ctx.r[5]) + 1), g_scaling.x))) - 1);
    ctx.r[6] = uint32_t(int32_t(std::ceil(Scale(float(int32_t(ctx.r[6]) + 1), g_scaling.y))) - 1);
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(Minimap_Draw));

PPC_FUNC(GUEST(Minimap_Draw)) {
    uint32_t size = std::min<uint32_t>(sr::Get().minimap_size, std::size(kScales) - 1);
    g_scaling.k = kScales[size];
    g_scaling.on = size && LatchAnchor();
    GUEST_ORIG(Minimap_Draw)(ctx, base);
    sr::ScaleMinimapBatches();
    g_scaling.on = false;
}
