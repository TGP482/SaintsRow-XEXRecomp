// The HUD is laid out for a 16:9 or 4:3 frame. Each of its 2D draws is narrowed by as much as the frame is wider than
// that, or widened by as much as it is narrower, about the frame side its nearest cluster sits against, so every part
// keeps its shape and its offset from the screen edge. Clusters are the layout's groups, placed from the 2D centre.
#include "common/hud_layout.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <mutex>
#include <vector>

#include "common/aspect.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr uint32_t kVertexStride = 0x1C;  // x, y, z, w, colour, u, v

// the s32 offsets from the 2D centre a cluster is drawn at, as user_interface.xtbl's ClusterOffset for the mode gave
struct Cluster {
    uint32_t x;
    uint32_t y;
};
std::mutex g_clusters_lock;
std::vector<Cluster> g_clusters;
uint32_t g_last_x = 0;

struct Place {
    float x, y;
    float anchor;  // 0 left, 0.5 centre, 1 right
};

struct Batch {
    uint32_t vertices;
    uint32_t count;
};

struct Fit {
    bool on = false;
    bool recorded = false;  // 2D draws are recorded for the render frame, so a draw's batches are placed together
    float k = 1.0f;
    float width = 0.0f;
    std::vector<Place> places;
};
thread_local Fit g_fit;

// the batches of the draw in progress, from its first Begin to its End; the first placed decides its anchor
thread_local std::vector<Batch> g_draw;
thread_local size_t g_placed = 0;
thread_local float g_anchor = -1.0f;

bool GuestStringIs(uint32_t s, const char* text) {
    if (!s) return false;
    for (;; s++, text++) {
        uint8_t c = R8(s);
        if (c != uint8_t(*text)) return false;
        if (!c) return true;
    }
}

float SideOf(float x, float width) {
    if (x < width / 3.0f) return 0.0f;
    if (x > width * 2.0f / 3.0f) return 1.0f;
    return 0.5f;
}

float AnchorNear(float x, float y) {
    float best = std::numeric_limits<float>::max();
    float anchor = SideOf(x, g_fit.width);
    for (const Place& p : g_fit.places) {
        float d = (p.x - x) * (p.x - x) + (p.y - y) * (p.y - y);
        if (d >= best) continue;
        best = d;
        anchor = p.anchor;
    }
    return anchor;
}

// the middle of every batch of the draw so far
void DrawCentre(float& x, float& y) {
    float lo_x = std::numeric_limits<float>::max();
    float hi_x = std::numeric_limits<float>::lowest();
    float lo_y = lo_x;
    float hi_y = hi_x;
    for (const Batch& b : g_draw) {
        for (uint32_t i = 0; i < b.count; i++) {
            uint32_t v = b.vertices + i * kVertexStride;
            lo_x = std::min(lo_x, GF(v));
            hi_x = std::max(hi_x, GF(v));
            lo_y = std::min(lo_y, GF(v + 4));
            hi_y = std::max(hi_y, GF(v + 4));
        }
    }
    x = (lo_x + hi_x) * 0.5f;
    y = (lo_y + hi_y) * 0.5f;
}

void PlaceDraw() {
    if (g_placed == g_draw.size()) return;
    if (g_anchor < 0.0f) {
        float x;
        float y;
        DrawCentre(x, y);
        g_anchor = AnchorNear(x, y);
    }
    float k = g_fit.k;
    float shift = g_anchor * (1.0f - k) * g_fit.width;
    for (size_t b = g_placed; b < g_draw.size(); b++) {
        for (uint32_t i = 0; i < g_draw[b].count; i++) {
            uint32_t v = g_draw[b].vertices + i * kVertexStride;
            W32(v, std::bit_cast<uint32_t>((GF(v) + 0.5f) * k + shift - 0.5f));
        }
    }
    g_placed = g_draw.size();
}

void EndDraw() {
    PlaceDraw();
    g_draw.clear();
    g_placed = 0;
    g_anchor = -1.0f;
}

}  // namespace

namespace sr {

void BeginHudFit(PPCContext& ctx) {
    g_fit.on = false;
    float cx = float(int32_t(R32(SYM_UiCentreX)));
    float cy = float(int32_t(R32(SYM_UiCentreY)));
    if (cx <= 0.0f || cy <= 0.0f) return;
    float k = cx / cy / DisplayAspect();
    if (std::fabs(k - 1.0f) < 0.002f) return;
    // as 82641418 decides: off the render frame, the default screen's draws are recorded
    uint32_t screen = uint32_t(CallGuest(ctx, SYM_Screen_Size, {}));
    g_fit.recorded = !R8(SYM_Draw2DImmediate) && screen == SYM_Screen;
    g_fit.k = k;
    g_fit.width = cx * 2.0f;
    g_fit.places.clear();
    float sx = GF(SYM_UiScaleX);
    float sy = GF(SYM_UiScaleY);
    std::lock_guard lock(g_clusters_lock);
    for (const Cluster& c : g_clusters) {
        float x = cx + float(int32_t(R32(c.x))) * sx;
        float y = c.y ? cy + float(int32_t(R32(c.y))) * sy : cy;
        g_fit.places.push_back({x, y, SideOf(x, g_fit.width)});
    }
    g_fit.on = true;
}

void EndHudFit() {
    if (g_fit.on) EndDraw();
    g_fit.on = false;
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(Xtbl_ReadInt));
PPC_EXTERN_FUNC(GUEST_ORIG(Draw2D_Begin));
PPC_EXTERN_FUNC(GUEST_ORIG(Draw2D_End));
PPC_EXTERN_FUNC(GUEST_ORIG(Draw2D_Clip));

// the HUD layout loader (822DC7F0) reads every cluster's XOffset then YOffset from its mode's ClusterOffset node
PPC_FUNC(GUEST(Xtbl_ReadInt)) {
    uint32_t out = uint32_t(ctx.r[3]);
    uint32_t node = uint32_t(ctx.r[4]);
    uint32_t tag = uint32_t(ctx.r[5]);
    GUEST_ORIG(Xtbl_ReadInt)(ctx, base);
    if (!uint32_t(ctx.r[3]) || !node || !GuestStringIs(R32(node), "ClusterOffset")) return;
    std::lock_guard lock(g_clusters_lock);
    if (GuestStringIs(tag, "XOffset")) {
        g_last_x = out;
        for (const Cluster& c : g_clusters) {
            if (c.x == out) return;
        }
        g_clusters.push_back({out, 0});
        return;
    }
    if (!GuestStringIs(tag, "YOffset")) return;
    for (Cluster& c : g_clusters) {
        if (c.x == g_last_x) c.y = out;
    }
}

// r3 the vertex count; drawn at once, the guest draws the batch before at the next Begin
PPC_FUNC(GUEST(Draw2D_Begin)) {
    uint32_t count = uint32_t(ctx.r[3]);
    if (g_fit.on && !g_fit.recorded) PlaceDraw();
    GUEST_ORIG(Draw2D_Begin)(ctx, base);
    if (g_fit.on && uint32_t(ctx.r[3])) g_draw.push_back({uint32_t(ctx.r[3]), count});
}

PPC_FUNC(GUEST(Draw2D_End)) {
    if (g_fit.on) EndDraw();
    GUEST_ORIG(Draw2D_End)(ctx, base);
}

// a part clipped to its own rect (the minimap) has the rect moved with it; the whole screen stays whole
PPC_FUNC(GUEST(Draw2D_Clip)) {
    int32_t left = int32_t(ctx.r[3]);
    int32_t top = int32_t(ctx.r[4]);
    int32_t right = int32_t(ctx.r[5]);
    int32_t bottom = int32_t(ctx.r[6]);
    bool whole = left <= 0 && right >= int32_t(g_fit.width) - 1;
    if (g_fit.on && !whole && left <= right) {
        float k = g_fit.k;
        float anchor = AnchorNear((left + right + 1) * 0.5f, (top + bottom + 1) * 0.5f);
        float shift = anchor * (1.0f - k) * g_fit.width;
        ctx.r[3] = uint32_t(int32_t(std::floor(left * k + shift)));
        ctx.r[5] = uint32_t(int32_t(std::ceil((right + 1) * k + shift)) - 1);
    }
    GUEST_ORIG(Draw2D_Clip)(ctx, base);
}
