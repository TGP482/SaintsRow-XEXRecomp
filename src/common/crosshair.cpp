// With FINE AIM on the crosshair moves as in Saints Row 2 (its hud_reticules.lua). A rifle's four lines slide out with
// the spread, an SMG's ring also grows and splits into arcs, a rocket launcher gets an X, and every crosshair tightens
// in fine aim. It is all cut from the game's own bitmaps, whose layouts are the same as the sequel's.
#include "common/crosshair.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <string>
#include <vector>

#include "common/aim_spread.h"
#include "common/fine_aim.h"
#include "common/first_person.h"
#include "common/gun_view.h"
#include "common/head_view.h"
#include "kernel/kernel.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// Reticules: a name and a bitmap for each, plain then over a target
enum Style { kPistol, kSmg, kShotgun, kRifle, kStyles };
constexpr uint32_t kReticuleStride = 8;

constexpr uint32_t kHumanTarget = 0xEA8;  // who the player aims at, 0 for no one
constexpr uint32_t kItemGun = 0x10;
constexpr uint32_t kGunType = 0x08;
constexpr uint32_t kGunSpread = 0x28;  // float radians, what the next shot gets

// from BitmapSizes: the bitmap's sheet, x and y, then the texture of each sheet
constexpr uint32_t kBitmapEntry = 0x14;
constexpr uint32_t kSheet = 0x0C;
constexpr uint32_t kSheetX = 0x08;
constexpr uint32_t kSheetY = 0x04;
constexpr uint32_t kSheetTextures = 0x4FF8;
constexpr uint32_t kEntryRecord = 0x04;  // texture entry
constexpr uint32_t kRecordWidth = 0x04;  // u16, then the height
constexpr uint32_t kScreenAlpha = 0x40;  // float

constexpr uint32_t kVertexBytes = 0x1C;
constexpr uint32_t kVertexColour = 0x10;
constexpr uint32_t kVertexU = 0x14;
constexpr uint32_t kWhite = 0x808080;  // the shader doubles it

// pixels at 720p from here on, seen from the crosshair's middle
constexpr float kArtMiddle = 24.0f;
constexpr float kRing = 18.0f;
constexpr float kPistolRing = 14.0f;
constexpr float kDotHalf = 6.0f;
constexpr float kRingHalf = 2.5f;  // the line and its soft edge
constexpr float kLineHalf = 2.0f;
constexpr int kArcSteps = 11;
// the game's 2D batch holds 128 vertices, and any more land on the pad's button thresholds and kill the buttons
constexpr int kBatchVertices = 128;
constexpr int kLineVertices = 4 * 6 - 2;  // four lines, two repeats between each
constexpr int kRingVertices = 4 * (2 * (kArcSteps + 1) + 2);
static_assert(kLineVertices + kRingVertices <= kBatchVertices);

// a crosshair's lines: where the art has them, and how far out to move them, normal then in fine aim
struct Lines {
    float from, to;
    float settled[2];
    float open[2];
    float turn = 0.0f;  // radians
};
constexpr Lines kSmgLines = {8.0f, 15.0f, {-1.0f, -3.0f}, {19.0f, 16.0f}};
constexpr Lines kRifleLines = {6.0f, 17.0f, {5.0f, 0.0f}, {19.0f, 16.0f}};
constexpr Lines kSniperLines = {6.0f, 17.0f, {16.0f, 16.0f}, {0.0f, 0.0f}};
constexpr Lines kRocketLines = {6.0f, 17.0f, {5.0f, 0.0f}, {0.0f, 0.0f}, std::numbers::pi_v<float> / 4.0f};
constexpr float kRingSettled[] = {1.0f, 0.85f};  // of its own size
constexpr float kRingOpen[] = {2.3f, 1.8f};
constexpr float kRingGap = 20.0f;  // from the middle of a gap to its edge, fully open

constexpr float kBlendSeconds = 0.2f;

struct Point {
    float x, y;
};
Point operator+(Point a, Point b) { return {a.x + b.x, a.y + b.y}; }
Point operator*(Point a, float k) { return {a.x * k, a.y * k}; }

Point Turn(Point p, float angle) {
    float c = std::cos(angle);
    float s = std::sin(angle);
    return {p.x * c - p.y * s, p.x * s + p.y * c};
}

struct Vertex {
    Point at;
    Point art;
};
using Strip = std::vector<Vertex>;

float Blend(const float (&pair)[2], float fine) { return std::lerp(pair[0], pair[1], fine); }

// a new piece starts by repeating a vertex on both sides, which draws nothing in between
void StartPiece(Strip& strip, const Vertex& first) {
    if (strip.empty()) return;
    strip.push_back(strip.back());
    strip.push_back(first);
}

void AddLines(Strip& strip, const Lines& lines, float out) {
    for (Point dir : {Point{0, -1}, Point{1, 0}, Point{0, 1}, Point{-1, 0}}) {
        Point side = Point{-dir.y, dir.x} * kLineHalf;
        Point move = dir * out;
        Point corners[] = {dir * lines.to + side * -1, dir * lines.to + side, dir * lines.from + side * -1,
                           dir * lines.from + side};
        StartPiece(strip, {Turn(corners[0] + move, lines.turn), corners[0]});
        for (Point p : corners) strip.push_back({Turn(p + move, lines.turn), p});
    }
}

void AddDot(Strip& strip) {
    constexpr float k = kDotHalf;
    Point corners[] = {{k, -k}, {k, k}, {-k, -k}, {-k, k}};
    StartPiece(strip, {corners[0], corners[0]});
    for (Point p : corners) strip.push_back({p, p});
}

// four arcs with a gap at each line, so the ring grows without its line getting thicker
void AddRing(Strip& strip, float art_radius, float radius, float gap) {
    constexpr float kQuarter = std::numbers::pi_v<float> / 2.0f;
    float cut = std::asin(std::min(1.0f, gap / radius));
    float step = (kQuarter - cut * 2.0f) / kArcSteps;
    if (step <= 0.0f) return;
    for (int arc = 0; arc < 4; arc++) {
        for (int i = 0; i <= kArcSteps; i++) {
            float angle = arc * kQuarter + cut + i * step;
            Point dir = {std::cos(angle), std::sin(angle)};
            Vertex inner = {dir * (radius - kRingHalf), dir * (art_radius - kRingHalf)};
            Vertex outer = {dir * (radius + kRingHalf), dir * (art_radius + kRingHalf)};
            if (i == 0) StartPiece(strip, inner);
            strip.push_back(inner);
            strip.push_back(outer);
        }
    }
}

void WF(uint32_t addr, float value) { W32(addr, std::bit_cast<uint32_t>(value)); }

// one batch, so the HUD's fit to the screen's shape moves it as one
void Draw(PPCContext& ctx, uint32_t bitmap, Point middle, float scale, const Strip& strip) {
    uint32_t place = SYM_BitmapSizes + bitmap * kBitmapEntry;
    uint32_t texture = R32(SYM_BitmapSizes + kSheetTextures + R32(place - kSheet) * 8);
    uint32_t record = R32(uint32_t(CallGuest(ctx, SYM_Texture_Entry, {texture})) + kEntryRecord);
    float width = R16(record + kRecordWidth);
    float height = R16(record + kRecordWidth + 2);
    float left = float(R32(place - kSheetX)) + kArtMiddle;
    float top = float(R32(place - kSheetY)) + kArtMiddle;
    uint32_t screen = uint32_t(CallGuest(ctx, SYM_Screen_Size, {}));
    uint32_t colour = uint32_t(GF(screen + kScreenAlpha) * 255.0f) << 24 | kWhite;
    CallGuest(ctx, SYM_Draw2D_Texture, {texture});
    CallGuest(ctx, SYM_Draw2D_State, {SYM_Draw2DState});
    uint32_t v = uint32_t(CallGuest(ctx, SYM_Draw2D_Begin, {uint32_t(strip.size()), 0}));
    if (!v) return;
    for (const Vertex& p : strip) {
        WF(v, middle.x + p.at.x * scale);
        WF(v + 4, middle.y + p.at.y * scale);
        W32(v + kVertexColour, colour);
        WF(v + kVertexU, (left + p.art.x) / width);
        WF(v + kVertexU + 4, (top + p.art.y) / height);
        v += kVertexBytes;
    }
    CallGuest(ctx, SYM_Draw2D_End, {});
}

// the crosshair a bitmap is, kStyles for any other
Style StyleOf(uint32_t bitmap) {
    if (!SYM_Reticules) return kStyles;
    for (uint32_t i = 0; i < kStyles * 2; i++) {
        if (R32(SYM_Reticules + i * kReticuleStride + 4) == bitmap) return Style(i / 2);
    }
    return kStyles;
}

}  // namespace

bool sr::DrawCrosshair(PPCContext& ctx) {
    static float fine = 0.0f;  // 0 to 1 as fine aim comes in
    uint32_t bitmap = uint32_t(ctx.r[3]);
    Style style = StyleOf(bitmap);
    if (style == kStyles || !FineAimGuns()) return false;
    if (FirstPerson() && !ByHead() && GunAimed() > 0.3f) return true;  // the sights take over
    float step = GF(SYM_FrameTime) / kBlendSeconds;
    fine = std::clamp(fine + (FineAiming() ? step : -step), 0.0f, 1.0f);
    float ring = Blend(kRingSettled, fine);

    uint32_t player = R32(SYM_Player);
    uint32_t held = player ? R32(player + XDK_Human_HeldItem) : 0;
    uint32_t gun = held ? R32(held + kItemGun) : 0;
    uint32_t type = gun ? R32(gun + kGunType) : 0;
    if (!type) return false;
    std::string name = ReadCString(R32(type), 32);
    bool rocket = name.starts_with("rpg");
    if (style == kShotgun && !rocket) {
        ctx.f[4] *= ring;
        return false;
    }

    Strip strip;
    if (rocket) {
        // the game gives it the shotgun's, which never turns red
        uint32_t aimed = R32(player + kHumanTarget) ? 1 : 0;
        bitmap = R32(SYM_Reticules + (kRifle * 2 + aimed) * kReticuleStride + 4);
        AddLines(strip, kRocketLines, Blend(kRocketLines.settled, fine));
    } else if (style == kPistol) {
        AddRing(strip, kPistolRing, kPistolRing * ring, 0.0f);
        AddDot(strip);
    } else {
        float spread = SpreadShare(type, GF(gun + kGunSpread));
        const Lines& lines = style == kSmg ? kSmgLines : name == "sniper_rifle" ? kSniperLines : kRifleLines;
        AddLines(strip, lines, Blend(lines.settled, fine) + spread * Blend(lines.open, fine));
        float radius = kRing * std::lerp(ring, Blend(kRingOpen, fine), spread);
        if (style == kSmg) AddRing(strip, kRing, radius, kRingGap * spread);
    }
    Draw(ctx, bitmap, {float(ctx.f[1]), float(ctx.f[2])}, float(ctx.f[4]), strip);
    return true;
}
