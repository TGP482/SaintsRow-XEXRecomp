// FPS counter: "FPS: 60.0", with frame generation "FPS: 60.0, FG 120.0", averaged over half a second, in the menu
// font at the top left of every screen, counted per game state frame and drawn once a frame after its popup screens;
// in a game, menus over it too, at the frame's corner as the HUD is, else in the game's shape with the front end
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

#include "common/achievement_popup.h"
#include "common/hud_layout.h"
#include "common/mouse.h"
#include "common/settings.h"
#include "d3d/fsr.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr uint32_t kScreenHeight = 4;  // Screen_Size returns {s32 width, s32 height}
// size 18, 8 in from the corner, on a 480 line frame
constexpr float kSize = 18.0f / 480;
constexpr float kMargin = 8.0f / 480;
constexpr uint32_t kMaxChars = 31;

// block: s32 measured width, s32 height, then the text in UTF-16
constexpr uint32_t kBlockText = 8;
uint32_t g_block = 0;
double g_fps = 0.0;
uint32_t g_frame = 0;
uint32_t g_drawn = 0;

double Fps() {
    static auto start = std::chrono::steady_clock::now();
    static uint32_t frames = 0;
    static double fps = 0.0;
    frames++;
    auto now = std::chrono::steady_clock::now();
    double span = std::chrono::duration<double>(now - start).count();
    if (span >= 0.5) {
        fps = frames / span;
        frames = 0;
        start = now;
    }
    return fps;
}

void DrawText(PPCContext& ctx, uint32_t text, uint32_t font, int at, float scale, uint32_t colour) {
    CallGuest(ctx, SYM_Draw_SetColour, {colour >> 16 & 0xFF, colour >> 8 & 0xFF, colour & 0xFF, colour >> 24});
    ctx.f[1] = scale;
    CallGuest(ctx, SYM_Text_Draw, {uint32_t(at), uint32_t(at), text, 0, font, SYM_Draw2DState});
}

void DrawFps(PPCContext& ctx, double fps) {
    if (!g_block) g_block = mem::AllocSystem(kBlockText + (kMaxChars + 1) * 2);
    if (!g_block) return;
    char text[kMaxChars + 1];
    if (uint32_t n = fsr::Generated()) std::snprintf(text, sizeof(text), "FPS: %.1f, FG %.1f", fps, fps * (n + 1));
    else std::snprintf(text, sizeof(text), "FPS: %.1f", fps);
    uint32_t str = g_block + kBlockText;
    for (uint32_t i = 0; i < sizeof(text); i++) {
        W16(str + i * 2, uint8_t(text[i]));
        if (!text[i]) break;
    }
    uint32_t font = R32(SYM_MenuFont);
    if (int32_t(font) < 0) return;
    CallGuest(ctx, SYM_Text_Measure, {g_block, g_block + 4, str, 0xFFFFFFFFu, font});
    int text_h = int32_t(R32(g_block + 4));
    uint32_t screen = uint32_t(CallGuest(ctx, SYM_Screen_Size, {}));
    float height = float(int32_t(R32(screen + kScreenHeight)));
    if (text_h <= 0 || height <= 0) return;
    float scale = height * kSize / text_h;
    int margin = int(std::lround(height * kMargin));
    int shadow = std::max(1, int(std::lround(height / 480)));
    DrawText(ctx, str, font, margin + shadow, scale, 0xFF000000u);
    DrawText(ctx, str, font, margin, scale, 0xFFFFFFFFu);
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(State_Frame));
PPC_EXTERN_FUNC(GUEST_ORIG(Screens_Draw));

PPC_FUNC(GUEST(State_Frame)) {
    sr::MenuMouseJump(ctx);
    GUEST_ORIG(State_Frame)(ctx, base);
    g_fps = Fps();
    g_frame++;
}

// a state may run the one under it first, so a frame can reach this more than once
PPC_FUNC(GUEST(Screens_Draw)) {
    GUEST_ORIG(Screens_Draw)(ctx, base);
    if (g_drawn == g_frame) return;
    g_drawn = g_frame;
    sr::CentreFit(ctx, true);
    sr::achievement_popup::Draw(ctx);
    sr::CentreFit(ctx, false);
    if (!sr::Get().fps_counter) return;
    // the front end has no player
    auto fit = R32(SYM_Player) ? sr::LeftFit : sr::CentreFit;
    fit(ctx, true);
    DrawFps(ctx, g_fps);
    fit(ctx, false);
}
