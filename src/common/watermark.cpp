// The main menu watermark at the bottom left, fading out while the logo that leads
// into attract mode fades in at the same place
#include <algorithm>

#include "common/hud_layout.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr char kText[] = "XEX Recomp V1";
constexpr float kScale = 0.67f;  // the logo's own scale
constexpr uint32_t kRenderState = 0x82839AA0;  // what every 2D draw passes
constexpr uint32_t kScreenHeight = 4;  // Screen_Size returns {s32 width, s32 height}

// block: s32 measured width, s32 height, then the text in UTF-16
constexpr uint32_t kBlockText = 8;
uint32_t g_block = 0;

bool EnsureBlock() {
    if (g_block) return true;
    uint32_t block = mem::AllocSystem(kBlockText + sizeof(kText) * 2);
    if (!block) return false;
    for (uint32_t i = 0; i < sizeof(kText); i++) W16(block + kBlockText + i * 2, uint8_t(kText[i]));
    g_block = block;
    return true;
}

// the menus' scale for the output, the larger of its two axes
float UiScale() { return std::max(GF(SYM_UiScaleX), GF(SYM_UiScaleY)); }

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(MainMenu_Draw));

PPC_FUNC(GUEST(MainMenu_Draw)) {
    GUEST_ORIG(MainMenu_Draw)(ctx, base);
    if (!EnsureBlock()) return;
    uint32_t text = g_block + kBlockText;
    uint32_t font = R32(SYM_MenuFont);
    CallGuest(ctx, SYM_Text_Measure, {g_block, g_block + 4, text, 0xFFFFFFFFu, font});
    float scale = UiScale() * kScale;
    int text_h = int(int32_t(R32(g_block + 4)) * scale);
    uint32_t screen = uint32_t(CallGuest(ctx, SYM_Screen_Size, {}));
    int height = int32_t(R32(screen + kScreenHeight));
    int margin_x = int32_t(CallGuest(ctx, SYM_Screen_SafeX, {}));
    int margin_y = int32_t(CallGuest(ctx, SYM_Screen_SafeY, {}));
    int alpha = std::clamp(int(GF(SYM_MainMenuShown) * 255.0f), 0, 255);
    CallGuest(ctx, SYM_Draw_SetColour, {0xFF, 0xFF, 0xFF, uint32_t(alpha)});
    ctx.f[1] = scale;
    uint32_t x = uint32_t(margin_x);
    uint32_t y = uint32_t(height - margin_y - text_h);
    sr::CentreFit(ctx, true);
    CallGuest(ctx, SYM_Text_Draw, {x, y, text, 0, font, kRenderState});
    sr::CentreFit(ctx, false);
}
