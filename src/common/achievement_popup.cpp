#include "common/achievement_popup.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <deque>
#include <string>

#include "common/achievement_icons.h"
#include "common/settings.h"
#include "common/translations.h"
#include "kernel/memory.h"
#include "xam/xam.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

using Clock = std::chrono::steady_clock;

constexpr double kShowSeconds = 7.0;
constexpr double kFadeSeconds = 0.5;
// on a 480 line frame
constexpr float kTitleSize = 14.0f / 480;
constexpr float kNameSize = 20.0f / 480;
constexpr float kDescriptionSize = 14.0f / 480;
constexpr float kPadding = 10.0f / 480;
constexpr float kTop = 24.0f / 480;
constexpr uint32_t kScreenWidth = 0;  // Screen_Size returns {s32 width, s32 height}
constexpr uint32_t kScreenHeight = 4;
constexpr uint32_t kScreenFade = 0x80;  // r, g, b floats every 2D draw is multiplied by, the screen fade's
constexpr uint32_t kTitleColour = 0xFFEDB92Du;  // the menus' gold
constexpr uint32_t kNameColour = 0xFFFFFFFFu;
constexpr uint32_t kDescriptionColour = 0xFFDCDCDCu;
constexpr uint32_t kPanelColour = 0xC0000000u;
constexpr uint32_t kTextChars = 128;
constexpr uint32_t kTextBytes = kTextChars * 2;

// block: s32 measured width, s32 height, three fade floats, then the title, the name and the description in UTF-16
constexpr uint32_t kBlockFade = 8;
constexpr uint32_t kBlockTitle = 20;
constexpr uint32_t kBlockName = kBlockTitle + kTextBytes;
constexpr uint32_t kBlockDescription = kBlockName + kTextBytes;
uint32_t g_block = 0;

std::deque<uint16_t> g_queue;
xam::Achievement g_shown_one;
Clock::time_point g_shown;
bool g_showing = false;

struct Size {
    float width;
    float height;
};

struct Line {
    uint32_t text;
    float size;  // of a 480 line frame
    uint32_t colour;
    float scale = 0;  // 0 when it has no text
};

xam::Achievement Find(uint16_t id) {
    for (const xam::Achievement& a : xam::Achievements()) {
        if (a.id == id) return a;
    }
    return {};
}

// seconds the current one has shown, starting the next once it is done; negative when none shows
double Age() {
    for (uint16_t id : xam::TakeUnlocked()) g_queue.push_back(id);
    Clock::time_point now = Clock::now();
    double age = std::chrono::duration<double>(now - g_shown).count();
    if (g_showing && age < kShowSeconds) return age;
    g_showing = !g_queue.empty();
    if (!g_showing) return -1.0;
    g_shown_one = Find(g_queue.front());
    g_queue.pop_front();
    g_shown = now;
    return 0.0;
}

uint32_t Px(float v) { return uint32_t(std::lround(v)); }

void PutText(uint32_t at, const std::u16string& text) {
    uint32_t n = 0;
    for (; n < text.size() && n + 1 < kTextChars; n++) W16(at + n * 2, uint16_t(text[n]));
    W16(at + n * 2, 0);
}

Size Measure(PPCContext& ctx, uint32_t text, uint32_t font) {
    CallGuest(ctx, SYM_Text_Measure, {g_block, g_block + 4, text, 0xFFFFFFFFu, font});
    return {float(int32_t(R32(g_block))), float(int32_t(R32(g_block + 4)))};
}

void SetColour(PPCContext& ctx, uint32_t colour, float alpha) {
    uint32_t a = uint32_t(std::lround((colour >> 24) * alpha));
    CallGuest(ctx, SYM_Draw_SetColour, {colour >> 16 & 0xFF, colour >> 8 & 0xFF, colour & 0xFF, a});
}

// the fade's colour for the 2D draws after it
void SetFade(PPCContext& ctx, float r, float g, float b) {
    if (!SYM_Draw2D_Fade) return;
    W32(g_block + kBlockFade, std::bit_cast<uint32_t>(r));
    W32(g_block + kBlockFade + 4, std::bit_cast<uint32_t>(g));
    W32(g_block + kBlockFade + 8, std::bit_cast<uint32_t>(b));
    CallGuest(ctx, SYM_Draw2D_Fade, {g_block + kBlockFade});
}

void DrawText(PPCContext& ctx, uint32_t text, uint32_t font, float x, float y, float scale) {
    ctx.f[1] = scale;
    CallGuest(ctx, SYM_Text_Draw, {Px(x), Px(y), text, 0, font, SYM_Draw2DState});
}

}  // namespace

void sr::achievement_popup::Draw(PPCContext& ctx) {
    // off, unlocks are dropped rather than shown once it is on again
    if (!sr::Get().achievement_notification) {
        xam::TakeUnlocked();
        g_queue.clear();
        g_showing = false;
        return;
    }
    double age = Age();
    if (age < 0) return;
    if (!g_block) g_block = mem::AllocSystem(kBlockDescription + kTextBytes);
    uint32_t font = R32(SYM_MenuFont);
    if (!g_block || int32_t(font) < 0) return;
    Line lines[] = {{g_block + kBlockTitle, kTitleSize, kTitleColour},
                    {g_block + kBlockName, kNameSize, kNameColour},
                    {g_block + kBlockDescription, kDescriptionSize, kDescriptionColour}};
    PutText(lines[0].text, sr::Utf16(sr::Translate("ACHIEVEMENT UNLOCKED")));
    PutText(lines[1].text, sr::Utf16(g_shown_one.name));
    PutText(lines[2].text, sr::Utf16(g_shown_one.description));
    uint32_t screen = uint32_t(CallGuest(ctx, SYM_Screen_Size, {}));
    float width = float(int32_t(R32(screen + kScreenWidth)));
    float height = float(int32_t(R32(screen + kScreenHeight)));
    float pad = height * kPadding;
    float gap = pad / 2;
    float text_w = 0;
    float text_h = -gap;
    for (Line& line : lines) {
        Size size = Measure(ctx, line.text, font);
        if (size.height <= 0) continue;
        line.scale = height * line.size / size.height;
        text_w = std::max(text_w, size.width * line.scale);
        text_h += height * line.size + gap;
    }
    if (height <= 0 || text_h <= 0) return;

    float icon = g_shown_one.image ? text_h : 0;
    float text_x = icon > 0 ? pad * 2 + icon : pad;
    float box_w = text_x + text_w + pad;
    float box_h = text_h + pad * 2;
    float x = (width - box_w) / 2;
    float y = height * kTop;
    float alpha = float(std::clamp(std::min(age, kShowSeconds - age) / kFadeSeconds, 0.0, 1.0));

    // a fading screen (the mission complete screen's) darkens every 2D draw; the popup stays bright over it
    float fade[3];
    for (uint32_t i = 0; i < 3; i++) fade[i] = GF(screen + kScreenFade + i * 4);
    SetFade(ctx, 1, 1, 1);
    SetColour(ctx, kPanelColour, alpha);
    CallGuest(ctx, SYM_Draw_Rect, {Px(x), Px(y), Px(box_w), Px(box_h), SYM_Draw2DState});
    if (icon > 0) sr::achievement_icons::Draw(ctx, g_shown_one.image, x + pad, y + pad, icon, alpha);
    float line_y = y + pad;
    for (const Line& line : lines) {
        if (line.scale <= 0) continue;
        SetColour(ctx, line.colour, alpha);
        DrawText(ctx, line.text, font, x + text_x, line_y, line.scale);
        line_y += height * line.size + gap;
    }
    SetFade(ctx, fade[0], fade[1], fade[2]);
}
