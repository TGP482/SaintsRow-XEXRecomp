// The HUD is laid out for a 16:9 or 4:3 frame. Each of its 2D draws is narrowed by as much as the frame is wider than
// that, or widened by as much as it is narrower, about the frame side its nearest cluster sits against, so every part
// keeps its shape and its offset from the screen edge. Clusters are the layout's groups, placed from the 2D centre.
// Every other 2D draw to the screen fits itself: with the HUD up as the HUD does (the cash, messages), else about the
// frame's centre (menus, the map, the main menu, loading screens), each about its own centre on a frame narrower
// than the game's shape so the layout keeps its places. Fades and bars across the whole frame stay whole,
// but bars over the menu background movie keep its shape; a whole image across it is narrowed. A tagged line's runs (a
// coloured word) and a plain line's glyphs anchor by the line, as a box's backdrop and border pieces do by the box;
// drawn lines move their ends as a draw would. Off the render frame the game records 2D as commands drawn later, so the
// fit state goes into that list with them. The loading, legal, mission start, complete, failed and unlock screens are
// clamped: all of them about the centre, black at the sides. The confirm box sits at the centre, also in play. A draw
// inside a clip narrower than the screen (the minimap, the map) is placed as its clip is, never left whole.
#include "common/hud_layout.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <mutex>
#include <vector>

#include "common/aspect.h"
#include "common/minimap.h"
#include "common/mouse.h"
#include "common/prompts.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr uint32_t kVertexStride = 0x1C;  // x, y, z, w, colour, u, v
constexpr uint32_t kVertexColour = 0x10;  // ARGB
constexpr uint32_t kVertexU = 0x14;
constexpr float kSliver = 0.25f;  // of a texture's width: a bar or line stretched across the frame, not an image
constexpr uint32_t kMenuBackground = 1;  // MovieMode's menu loop
constexpr uint32_t kScreenInfoSize = 0xB0;  // the render thread's screen info follows Screen
constexpr uint32_t kScreenTextWidth = 0x24;  // the width Text_DrawTagged centres a line in (8251D54C)
constexpr uint32_t kCentredX = 0x8000;  // Text_DrawTagged's x for a centred line
constexpr uint32_t kScreenHeight = 4;  // Screen_Size returns {s32 width, s32 height}
constexpr uint32_t kBackBufferWidth = 8;  // the screen's own size, while 82647408 sets the size to a render target's
constexpr uint32_t kBackBufferHeight = 0xC;

// a Draw2D_Record clip rect whose left edge is kPinMagic carries Pinned instead: flags, line x, line y
constexpr uint32_t kClipCommand = 1;
constexpr uint32_t kPinMagic = 0x7F50494E;
constexpr uint32_t kPinCentred = 1;
constexpr uint32_t kPinLine = 2;
constexpr uint32_t kPinHeld = 4;
constexpr uint32_t kPinClamped = 8;
constexpr uint32_t kPinLeft = 16;
constexpr uint32_t kReplaySkip = 2;  // Draw2D_ReplayClip's mode that reads a record and does nothing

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
    bool centred = false;  // about the frame's centre, out of play
    float k = 1.0f;
    float width = 0.0f;
    std::vector<Place> places;
};
thread_local Fit g_fit;

// the batches of the draw in progress, from its first Begin to its End; the first placed decides its anchor
thread_local std::vector<Batch> g_draw;
thread_local size_t g_placed = 0;
thread_local bool g_decided = false;  // the draw's g_about and g_k are set
thread_local float g_k = 1.0f;  // the fit's, 1 for a draw across the whole frame
thread_local float g_about = 0.0f;  // the x the draw is widened or narrowed about
thread_local bool g_own_fit = false;  // a fit begun by a 2D draw outside Hud_Draw, ended with it
thread_local int g_replaying = 0;  // recorded 2D going to the device, placed when it was recorded
thread_local uint32_t g_measure = 0;  // Text_MeasureTagged's {width, height}

// the fit state a 2D draw keeps from where it was recorded to where it is drawn
struct Pinned {
    int centred = 0;  // our own 2D: fitted about the frame's centre, in play too
    int held = 0;  // not fitted, to the frame's edges
    int clamped = 0;  // inside a clamped screen's draw
    int left = 0;  // our own 2D: keeps its offset from the frame's left edge, as the HUD does
    bool line = false;  // inside a tagged line: its runs anchor by the line's centre
    float line_x = 0.0f;
    float line_y = 0.0f;
};
thread_local Pinned g_pin;

// the clip rect while it covers less than the screen's width, and its centre
struct ClipPart {
    bool on = false;
    float x = 0.0f;
    float y = 0.0f;
};
thread_local ClipPart g_clip;

// the 2D centre's shape over the frame's: k narrows x about the centre of a 2D width; false at the game's own shape
bool FitShape(float& k, float& width) {
    float cx = float(int32_t(R32(SYM_UiCentreX)));
    float cy = float(int32_t(R32(SYM_UiCentreY)));
    if (cx <= 0.0f || cy <= 0.0f) return false;
    k = cx / cy / sr::DisplayAspect();
    width = cx * 2.0f;
    return std::fabs(k - 1.0f) >= 0.002f;
}

void LatchClip(int32_t left, int32_t top, int32_t right, int32_t bottom) {
    float k;
    float width;
    g_clip.on = FitShape(k, width) && left <= right && (left > 0 || right < int32_t(width) - 1);
    g_clip.x = float(left + right + 1) * 0.5f;
    g_clip.y = float(top + bottom + 1) * 0.5f;
}

// where a draw is placed from: its line's centre, else the part it is clipped to, else its own centre
void PlaceFrom(float& x, float& y) {
    if (g_pin.line) {
        x = g_pin.line_x;
        y = g_pin.line_y;
    } else if (g_clip.on) {
        x = g_clip.x;
        y = g_clip.y;
    }
}

// a 2D draw's target is the screen, not a render target the game draws into
bool OnScreen(uint32_t screen) {
    if (screen != SYM_Screen && screen != SYM_Screen + kScreenInfoSize) return false;
    bool same_width = R32(screen) == R32(screen + kBackBufferWidth);
    return same_width && R32(screen + kScreenHeight) == R32(screen + kBackBufferHeight);
}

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
    if (g_pin.left) return 0.0f;
    if (g_fit.centred) return 0.5f;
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

struct Span {
    float lo_x, hi_x, lo_y, hi_y;
    float lo_u, hi_u;
};

// what every batch of the draw so far covers
Span DrawSpan() {
    float lo_x = std::numeric_limits<float>::max();
    float hi_x = std::numeric_limits<float>::lowest();
    float lo_y = lo_x;
    float hi_y = hi_x;
    float lo_u = lo_x;
    float hi_u = hi_x;
    for (const Batch& b : g_draw) {
        for (uint32_t i = 0; i < b.count; i++) {
            uint32_t v = b.vertices + i * kVertexStride;
            lo_x = std::min(lo_x, GF(v));
            hi_x = std::max(hi_x, GF(v));
            lo_y = std::min(lo_y, GF(v + 4));
            hi_y = std::max(hi_y, GF(v + 4));
            lo_u = std::min(lo_u, GF(v + kVertexU));
            hi_u = std::max(hi_u, GF(v + kVertexU));
        }
    }
    return {lo_x, hi_x, lo_y, hi_y, lo_u, hi_u};
}

// across the whole frame in play, or out of play as a fade (black) or a sliver of its texture stretched (bars, lines)
// unless the menu background movie is showing
bool StaysWhole(const Span& s) {
    if (g_pin.clamped || g_clip.on) return false;
    if (s.lo_x > 0.0f || s.hi_x < g_fit.width - 1.0f) return false;
    if (!g_fit.centred) return true;
    bool black = (R32(g_draw[0].vertices + kVertexColour) & 0xFFFFFF) == 0;
    bool menu_movie = R32(SYM_MovieHandle) && R32(SYM_MovieMode) == kMenuBackground;
    return black || (!menu_movie && s.hi_u - s.lo_u < kSliver);
}

// a menu, our own centred 2D or a clamped screen on a frame narrower than the game's shape: each draw is widened about
// its own centre, else about the side it sits against
bool OwnCentre() { return g_fit.k > 1.0f && (g_fit.centred || g_pin.clamped) && !g_pin.left; }

void PlaceDraw() {
    if (g_placed == g_draw.size()) return;
    if (!g_decided) {
        Span s = DrawSpan();
        float x = (s.lo_x + s.hi_x) * 0.5f;
        float y = (s.lo_y + s.hi_y) * 0.5f;
        PlaceFrom(x, y);
        g_decided = true;
        g_about = OwnCentre() ? x + 0.5f : AnchorNear(x, y) * g_fit.width;
        bool whole = StaysWhole(s);
        g_k = whole ? 1.0f : g_fit.k;
    }
    float k = g_k;
    for (size_t b = g_placed; b < g_draw.size(); b++) {
        for (uint32_t i = 0; i < g_draw[b].count; i++) {
            uint32_t v = g_draw[b].vertices + i * kVertexStride;
            W32(v, std::bit_cast<uint32_t>(g_about + (GF(v) + 0.5f - g_about) * k - 0.5f));
        }
    }
    g_placed = g_draw.size();
}

void EndDraw() {
    PlaceDraw();
    g_draw.clear();
    g_placed = 0;
    g_decided = false;
}

// the 2D draws after it narrowed to the game's shape: the HUD's about its clusters' sides, a menu's about the centre;
// a draw's own fit only on the screen, never a render target
void BeginFit(PPCContext& ctx, bool centred, bool own) {
    g_fit.on = false;
    float k;
    float width;
    if (!FitShape(k, width)) return;
    // as 82641418 decides: off the render frame, the default screen's draws are recorded
    uint32_t screen = uint32_t(CallGuest(ctx, SYM_Screen_Size, {}));
    if (own && !OnScreen(screen)) return;
    g_fit.recorded = !R8(SYM_Draw2DImmediate) && screen == SYM_Screen;
    g_fit.k = k;
    g_fit.width = width;
    g_fit.centred = centred;
    g_fit.places.clear();
    if (centred) {
        g_fit.on = true;
        return;
    }
    float sx = GF(SYM_UiScaleX);
    float sy = GF(SYM_UiScaleY);
    std::lock_guard lock(g_clusters_lock);
    float cx = width * 0.5f;
    float cy = float(int32_t(R32(SYM_UiCentreY)));
    for (const Cluster& c : g_clusters) {
        float x = cx + float(int32_t(R32(c.x))) * sx;
        float y = c.y ? cy + float(int32_t(R32(c.y))) * sy : cy;
        g_fit.places.push_back({x, y, SideOf(x, g_fit.width)});
    }
    g_fit.on = true;
}

// recorded 2D carries the state as a command before it
void SendPin(PPCContext& ctx) {
    double f1 = ctx.f[1];
    if (CallGuest(ctx, SYM_Draw2D_Recording, {}) & 0xFF) {
        uint32_t flags = (g_pin.centred ? kPinCentred : 0) | (g_pin.line ? kPinLine : 0);
        flags |= (g_pin.held ? kPinHeld : 0) | (g_pin.clamped ? kPinClamped : 0);
        flags |= g_pin.left ? kPinLeft : 0;
        uint32_t x = std::bit_cast<uint32_t>(g_pin.line_x);
        uint32_t y = std::bit_cast<uint32_t>(g_pin.line_y);
        CallGuest(ctx, SYM_Draw2D_Record, {kClipCommand, kPinMagic, flags, x, y});
    }
    ctx.f[1] = f1;
}

void LatchLineAt(PPCContext& ctx, uint32_t x, int32_t y, int32_t width, int32_t height) {
    int32_t left = int32_t(x);
    if (x == kCentredX) {
        uint32_t screen = uint32_t(CallGuest(ctx, SYM_Screen_Size, {}));
        left = (int32_t(R32(screen + kScreenTextWidth)) - width) / 2;
    }
    g_pin.line_x = float(left) + float(width) * 0.5f;
    g_pin.line_y = float(y) + float(height) * 0.5f;
}

// Text_DrawTagged's line centre, measured as it lays the line out
bool LatchLine(PPCContext& ctx) {
    if (!g_measure) g_measure = mem::AllocSystem(8);
    if (!g_measure) return false;
    uint32_t x = uint32_t(ctx.r[3]);
    int32_t y = int32_t(ctx.r[4]);
    double scale = ctx.f[1];
    uint32_t text = uint32_t(ctx.r[5]);
    uint32_t wrap = uint32_t(ctx.r[6]);
    uint32_t font = uint32_t(ctx.r[8]);
    CallGuest(ctx, SYM_Text_MeasureTagged, {g_measure, g_measure + 4, text, wrap, 0, font});
    int32_t width = int32_t(R32(g_measure));
    int32_t height = int32_t(R32(g_measure + 4));
    LatchLineAt(ctx, x, y, width, height);
    ctx.f[1] = scale;
    return true;
}

// a plain line's glyphs are batches of one draw, which the first glyph alone would anchor
struct TextLine {
    uint32_t x;
    int32_t y;
    double scale;
    uint32_t text;
    uint32_t font;
};

bool PinTextLine(PPCContext& ctx, const TextLine& line) {
    float k;
    float width;
    if (g_pin.line || !FitShape(k, width)) return false;
    if (!g_measure) g_measure = mem::AllocSystem(8);
    if (!g_measure) return false;
    double f1 = ctx.f[1];
    double f2 = ctx.f[2];
    double f3 = ctx.f[3];
    CallGuest(ctx, SYM_Text_Measure, {g_measure, g_measure + 4, line.text, 0xFFFFFFFFu, line.font});
    int32_t w = int32_t(std::lround(int32_t(R32(g_measure)) * line.scale));
    int32_t h = int32_t(std::lround(int32_t(R32(g_measure + 4)) * line.scale));
    LatchLineAt(ctx, line.x, line.y, w, h);
    g_pin.line = true;
    SendPin(ctx);
    ctx.f[1] = f1;
    ctx.f[2] = f2;
    ctx.f[3] = f3;
    return true;
}

// the sides a clamped screen leaves, black to the frame's edges
void DrawSideBars(PPCContext& ctx) {
    float k;
    float width;
    if (!FitShape(k, width) || k >= 1.0f) return;
    uint32_t screen = uint32_t(CallGuest(ctx, SYM_Screen_Size, {}));
    uint32_t height = R32(screen + kScreenHeight);
    int bar = int(std::ceil(0.5f * (1.0f - k) * width));
    uint32_t right = uint32_t(int(width) - bar);
    CallGuest(ctx, SYM_Draw_SetColour, {0, 0, 0, 0xFF});
    g_pin.held++;
    SendPin(ctx);
    CallGuest(ctx, SYM_Draw_Rect, {0, 0, uint32_t(bar), height, SYM_Draw2DState});
    CallGuest(ctx, SYM_Draw_Rect, {right, 0, uint32_t(bar), height, SYM_Draw2DState});
    g_pin.held--;
    SendPin(ctx);
}

void DrawClamped(PPCContext& ctx, uint8_t* base, PPCFunc* draw) {
    g_pin.clamped++;
    SendPin(ctx);
    draw(ctx, base);
    g_pin.clamped--;
    SendPin(ctx);
    DrawSideBars(ctx);
}

// r3 the vertex count; drawn at once, the guest draws the batch before at the next Begin
void BeginBatch(PPCContext& ctx, uint8_t* base, PPCFunc* begin) {
    uint32_t count = uint32_t(ctx.r[3]);
    sr::ScaleMinimapBatches();
    if (!g_fit.on && !g_pin.held && !g_replaying) {
        BeginFit(ctx, g_pin.centred || g_pin.clamped || !sr::HudOnScreen(), true);
        g_own_fit = g_fit.on;
    }
    if (g_fit.on && !g_fit.recorded) PlaceDraw();
    begin(ctx, base);
    if (g_fit.on && uint32_t(ctx.r[3])) g_draw.push_back({uint32_t(ctx.r[3]), count});
    if (!g_replaying) sr::NoteMinimapBatch(uint32_t(ctx.r[3]), count);
}

void EndBatch(PPCContext& ctx, uint8_t* base, PPCFunc* end) {
    sr::ScaleMinimapBatches();
    if (g_fit.on) EndDraw();
    if (g_own_fit) g_fit.on = false;
    g_own_fit = false;
    end(ctx, base);
}

}  // namespace

namespace sr {

void BeginHudFit(PPCContext& ctx) {
    if (g_own_fit) EndDraw();
    g_own_fit = false;
    BeginFit(ctx, false, false);
}

void EndHudFit() {
    if (g_fit.on) EndDraw();
    g_fit.on = false;
}

void CentreFit(PPCContext& ctx, bool on) {
    g_pin.centred += on ? 1 : -1;
    SendPin(ctx);
}

void LeftFit(PPCContext& ctx, bool on) {
    g_pin.left += on ? 1 : -1;
    SendPin(ctx);
}

bool PinTextLine(PPCContext& ctx) {
    uint32_t x = uint32_t(ctx.r[3]);
    int32_t y = int32_t(ctx.r[4]);
    return ::PinTextLine(ctx, {x, y, ctx.f[1], uint32_t(ctx.r[5]), uint32_t(ctx.r[7])});
}

void UnpinTextLine(PPCContext& ctx) {
    g_pin.line = false;
    SendPin(ctx);
}

float UnfitMenuX(float x) {
    float k;
    float width;
    if (!FitShape(k, width) || k > 1.0f) return x;
    float shift = 0.5f * (1.0f - k) * width;
    return (x + 0.5f - shift) / k - 0.5f;
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(Xtbl_ReadInt));
PPC_EXTERN_FUNC(GUEST_ORIG(Draw2D_Begin));
PPC_EXTERN_FUNC(GUEST_ORIG(Draw2D_End));
PPC_EXTERN_FUNC(GUEST_ORIG(Draw2D_BeginList));
PPC_EXTERN_FUNC(GUEST_ORIG(Draw2D_EndList));
PPC_EXTERN_FUNC(GUEST_ORIG(Draw2D_Clip));
PPC_EXTERN_FUNC(GUEST_ORIG(Draw2D_ReplayClip));
PPC_EXTERN_FUNC(GUEST_ORIG(Draw2D_ReplayVertices));
PPC_EXTERN_FUNC(GUEST_ORIG(Text_DrawTagged));
PPC_EXTERN_FUNC(GUEST_ORIG(Text_DrawAt));
PPC_EXTERN_FUNC(GUEST_ORIG(Draw_Frame));
PPC_EXTERN_FUNC(GUEST_ORIG(Draw_Line));
PPC_EXTERN_FUNC(GUEST_ORIG(MissionTitle_Draw));
PPC_EXTERN_FUNC(GUEST_ORIG(MissionComplete_Draw));
PPC_EXTERN_FUNC(GUEST_ORIG(MissionFailed_Draw));
PPC_EXTERN_FUNC(GUEST_ORIG(Unlockable_Draw));
PPC_EXTERN_FUNC(GUEST_ORIG(ConfirmBox_Draw));
PPC_EXTERN_FUNC(GUEST_ORIG(Startup_Draw));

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

PPC_FUNC(GUEST(Draw2D_Begin)) { BeginBatch(ctx, base, GUEST_ORIG(Draw2D_Begin)); }

PPC_FUNC(GUEST(Draw2D_End)) { EndBatch(ctx, base, GUEST_ORIG(Draw2D_End)); }

// the map's territory fills, triangle lists placed as the strips are
PPC_FUNC(GUEST(Draw2D_BeginList)) { BeginBatch(ctx, base, GUEST_ORIG(Draw2D_BeginList)); }

PPC_FUNC(GUEST(Draw2D_EndList)) { EndBatch(ctx, base, GUEST_ORIG(Draw2D_EndList)); }

// a part clipped to its own rect (the minimap) has the rect moved with it, and its draws after it; the whole screen
// stays whole
PPC_FUNC(GUEST(Draw2D_Clip)) {
    sr::ScaleMinimapClip(ctx);
    int32_t left = int32_t(ctx.r[3]);
    int32_t top = int32_t(ctx.r[4]);
    int32_t right = int32_t(ctx.r[5]);
    int32_t bottom = int32_t(ctx.r[6]);
    LatchClip(left, top, right, bottom);
    // a clip outside Hud_Draw is set between draws, so outside any fit
    bool own = !g_fit.on && !g_pin.held && !g_replaying;
    if (own) {
        BeginFit(ctx, g_pin.centred || g_pin.clamped || !sr::HudOnScreen(), true);
        own = g_fit.on;
        g_fit.on = false;
    }
    bool whole = left <= 0 && right >= int32_t(g_fit.width) - 1;
    if ((g_fit.on || own) && !whole && left <= right) {
        float k = g_fit.k;
        float cx = (left + right + 1) * 0.5f;
        float about = OwnCentre() ? cx : AnchorNear(cx, (top + bottom + 1) * 0.5f) * g_fit.width;
        ctx.r[3] = uint32_t(int32_t(std::floor(about + (left - about) * k)));
        ctx.r[5] = uint32_t(int32_t(std::ceil(about + (right + 1 - about) * k)) - 1);
    }
    GUEST_ORIG(Draw2D_Clip)(ctx, base);
}

// the render frame replaying recorded 2D: mode 1, else recording; a pin record sets the state the draws after it take
PPC_FUNC(GUEST(Draw2D_ReplayClip)) {
    bool replay = uint32_t(ctx.r[3]) == 1;
    uint32_t list = uint32_t(ctx.r[4]);
    uint32_t record = replay ? R32(list) + R32(list + 4) : 0;
    if (record && R32(record) == kPinMagic) {
        uint32_t flags = R32(record + 4);
        g_pin.centred = (flags & kPinCentred) ? 1 : 0;
        g_pin.held = (flags & kPinHeld) ? 1 : 0;
        g_pin.clamped = (flags & kPinClamped) ? 1 : 0;
        g_pin.left = (flags & kPinLeft) ? 1 : 0;
        g_pin.line = (flags & kPinLine) != 0;
        g_pin.line_x = GF(record + 8);
        g_pin.line_y = GF(record + 12);
        ctx.r[3] = kReplaySkip;
        GUEST_ORIG(Draw2D_ReplayClip)(ctx, base);
        return;
    }
    g_replaying += replay;
    GUEST_ORIG(Draw2D_ReplayClip)(ctx, base);
    g_replaying -= replay;
}

PPC_FUNC(GUEST(Draw2D_ReplayVertices)) {
    bool replay = uint32_t(ctx.r[3]) == 1;
    g_replaying += replay;
    GUEST_ORIG(Draw2D_ReplayVertices)(ctx, base);
    g_replaying -= replay;
}

// each run between tags is its own Text_Draw, so each fitted alone pulled the line apart
PPC_FUNC(GUEST(Text_DrawTagged)) {
    if (uint32_t copy = sr::PcText(uint32_t(ctx.r[5]))) ctx.r[5] = copy;
    float k;
    float width;
    if (g_pin.line || !FitShape(k, width) || !LatchLine(ctx)) {
        GUEST_ORIG(Text_DrawTagged)(ctx, base);
        return;
    }
    g_pin.line = true;
    SendPin(ctx);
    GUEST_ORIG(Text_DrawTagged)(ctx, base);
    g_pin.line = false;
    SendPin(ctx);
}

// the HUD's own lines (the CD pickup) and recorded text going to the device
PPC_FUNC(GUEST(Text_DrawAt)) {
    if (uint32_t copy = sr::PcText(uint32_t(ctx.r[5]))) ctx.r[5] = copy;
    uint32_t x = uint32_t(int32_t(std::lround(ctx.f[1])));
    int32_t y = int32_t(std::lround(ctx.f[2]));
    bool pinned = PinTextLine(ctx, {x, y, ctx.f[3], uint32_t(ctx.r[5]), uint32_t(ctx.r[7])});
    GUEST_ORIG(Text_DrawAt)(ctx, base);
    if (pinned) sr::UnpinTextLine(ctx);
}

// each piece is its own 2D draw, so each fitted alone pulled the box apart
PPC_FUNC(GUEST(Draw_Frame)) {
    if (g_pin.line) {
        GUEST_ORIG(Draw_Frame)(ctx, base);
        return;
    }
    g_pin.line = true;
    g_pin.line_x = float(ctx.f[1] + ctx.f[3] * 0.5);
    g_pin.line_y = float(ctx.f[2] + ctx.f[4] * 0.5);
    SendPin(ctx);
    GUEST_ORIG(Draw_Frame)(ctx, base);
    g_pin.line = false;
    SendPin(ctx);
}

// a line has no vertices to place, its ends move as a draw's would; a replayed one was placed when recorded
PPC_FUNC(GUEST(Draw_Line)) {
    bool placed = !g_pin.held && !g_replaying && uint32_t(ctx.lr) != SYM_DrawLineReplay_return;
    bool own = placed && !g_fit.on;
    if (own) BeginFit(ctx, g_pin.centred || g_pin.clamped || !sr::HudOnScreen(), true);
    double x1 = ctx.f[1];
    double x2 = ctx.f[3];
    bool whole = !g_clip.on && std::min(x1, x2) <= 0.0 && std::max(x1, x2) >= g_fit.width - 1.0f;
    if (placed && g_fit.on && !whole) {
        float x = float(x1 + x2) * 0.5f;
        float y = float(ctx.f[2] + ctx.f[4]) * 0.5f;
        PlaceFrom(x, y);
        double about = OwnCentre() ? x + 0.5f : AnchorNear(x, y) * g_fit.width;
        ctx.f[1] = about + (x1 + 0.5 - about) * g_fit.k - 0.5;
        ctx.f[3] = about + (x2 + 0.5 - about) * g_fit.k - 0.5;
    }
    if (own) g_fit.on = false;
    GUEST_ORIG(Draw_Line)(ctx, base);
}

PPC_FUNC(GUEST(MissionTitle_Draw)) { DrawClamped(ctx, base, GUEST_ORIG(MissionTitle_Draw)); }

PPC_FUNC(GUEST(MissionComplete_Draw)) { DrawClamped(ctx, base, GUEST_ORIG(MissionComplete_Draw)); }

PPC_FUNC(GUEST(MissionFailed_Draw)) { DrawClamped(ctx, base, GUEST_ORIG(MissionFailed_Draw)); }

PPC_FUNC(GUEST(Unlockable_Draw)) { DrawClamped(ctx, base, GUEST_ORIG(Unlockable_Draw)); }

// the zoomed loading bitmap reached past the legal one at the sides
PPC_FUNC(GUEST(Startup_Draw)) { DrawClamped(ctx, base, GUEST_ORIG(Startup_Draw)); }

// in play its pieces and lines fitted as the HUD, each by its own side
PPC_FUNC(GUEST(ConfirmBox_Draw)) {
    sr::CentreFit(ctx, true);
    sr::ApplyBoxKeys(ctx);
    GUEST_ORIG(ConfirmBox_Draw)(ctx, base);
    sr::RestoreBoxKeys();
    sr::CentreFit(ctx, false);
}
