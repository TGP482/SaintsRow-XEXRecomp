// Loading screens compile the recorded pipelines and hold until they are made, with
// "COMPILING SHADERS: N%" centred on the GAME_LOADING label's line in its font and size; off, shaders build async
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>

#include "common/settings.h"
#include "common/translations.h"
#include "d3d/pipeline_list.h"
#include "gpu/compiler.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr uint32_t kScreenWidth = 0;  // Screen_Size returns {s32 width, s32 height}
constexpr auto kNewLoad = std::chrono::seconds(1);  // a gap in state 7's frames longer than this starts a new load
constexpr uint32_t kMaxChars = 63;
constexpr uint32_t kBoostMs = 250;  // outlasts a frame, so the boost ends soon after the hold

// block: s32 measured width, s32 height, then the text in UTF-16
constexpr uint32_t kBlockText = 8;
uint32_t g_block = 0;

// what was made before this load, so its percentage starts at 0
uint32_t g_done_before = 0;
std::chrono::steady_clock::time_point g_last_frame;

// -1 when nothing this load created is left to compile
int Percent() {
    auto now = std::chrono::steady_clock::now();
    gpu::ListedProgress p = gpu::ListedPipelines();
    if (now - g_last_frame > kNewLoad) g_done_before = p.done;
    g_last_frame = now;
    if (p.done >= p.queued) return -1;
    uint32_t total = p.queued - g_done_before;
    return int((p.done - g_done_before) * 100 / total);
}

void DrawPercent(PPCContext& ctx, int percent) {
    if (!g_block) g_block = mem::AllocSystem(kBlockText + (kMaxChars + 1) * 2);
    if (!g_block) return;
    char line[kMaxChars + 1];
    std::snprintf(line, sizeof(line), "COMPILING SHADERS: %d%%", percent);
    std::u16string text = sr::Utf16(sr::Translate(line));
    text.resize(std::min<size_t>(text.size(), kMaxChars));
    uint32_t str = g_block + kBlockText;
    for (uint32_t i = 0; i < text.size(); i++) W16(str + i * 2, text[i]);
    W16(str + uint32_t(text.size()) * 2, 0);
    uint32_t font = R32(SYM_MenuFont);
    if (int32_t(font) < 0) return;
    CallGuest(ctx, SYM_Text_Measure, {g_block, g_block + 4, str, 0xFFFFFFFFu, font});
    // the label's scale and line, as 821FF568 draws it
    float scale = std::max(GF(SYM_UiScaleX), GF(SYM_UiScaleY));
    int text_w = int(std::lround(int32_t(R32(g_block)) * scale));
    int text_h = int(std::lround(int32_t(R32(g_block + 4)) * scale));
    uint32_t screen = uint32_t(CallGuest(ctx, SYM_Screen_Size, {}));
    int width = int32_t(R32(screen + kScreenWidth));
    int bottom = int32_t(CallGuest(ctx, SYM_Screen_SafeBottom, {}));
    CallGuest(ctx, SYM_Draw_SetColour, {0xFF, 0xFF, 0xFF, 0xFF});
    ctx.f[1] = scale;
    uint32_t x = uint32_t((width - text_w) / 2);
    uint32_t y = uint32_t(bottom - text_h);
    CallGuest(ctx, SYM_Text_Draw, {x, y, str, 0, font, SYM_Draw2DState});
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Loading_Frame));

// a finished load reads as still loading until its pipelines are made, so the screen stays up
PPC_FUNC(GUEST(Loading_Frame)) {
    if (!sr::Get().loading_shaders) {
        GUEST_ORIG(Loading_Frame)(ctx, base);
        return;
    }
    gpu::StartListedPipelines();
    int percent = Percent();
    uint32_t result = R32(SYM_LoadResult);
    bool hold = percent >= 0 && result != 0;
    // the game waits on the builds alone
    if (hold) gpu::BoostBuilds(kBoostMs);
    if (hold) W32(SYM_LoadResult, 0);
    GUEST_ORIG(Loading_Frame)(ctx, base);
    if (hold) W32(SYM_LoadResult, result);
    if (percent >= 0) DrawPercent(ctx, percent);
}
