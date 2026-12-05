// The mouse in the game's menus: the row a moving cursor is over, its whole highlight bar, becomes the selection by
// presses of up or down on the keyboard's pad. Where the page acts on the list's selection it first jumps beside the
// row, so one press finishes the move; pages counting their own index take every step as a press. A left click
// presses A. A click on a tab beside the current one pulls the trigger toward it, a click on the selected row's value
// arrow presses left or right, again and again while the click is held there.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "app/app.h"
#include "common/aspect.h"
#include "common/hud_layout.h"
#include "common/keys.h"
#include "common/menu.h"
#include "common/mouse.h"
#include "common/options_menu.h"
#include "common/prompts.h"
#include "core/input.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// menu list: +0x3A u16 count, +0x3E u16 selected, +0x40 u8 enabled per item, the highlight bar's two insets at
// MenuList_BarInset and 0x18 on
constexpr uint32_t kListCount = 0x3A;
constexpr uint32_t kListSelected = 0x3E;
constexpr uint32_t kListEnabled = 0x40;
constexpr uint32_t kBarInsetSecond = 0x18;
// menu item: +0x1C its row height in scaled units
constexpr uint32_t kItemHeight = 0x1C;
// Screen_Size: {s32 width, s32 height}
constexpr uint32_t kScreenHeight = 4;

constexpr uint64_t kFreshMs = 100;  // older, the menu is no longer drawn or the cursor no longer moving
constexpr uint64_t kOptionsFreshMs = 200;  // past the OPTIONS page's 150 ms step wait
constexpr uint64_t kClickMs = 1000;  // how long a click waits for the selection to reach its item
constexpr uint64_t kHoldMs = 100;  // shorter than the menus' repeat delay
constexpr uint64_t kStepHoldMs = 500;  // up or down held until the selection moves, past a page's 150 ms wait
constexpr uint64_t kReleaseMs = 50;
constexpr uint64_t kRepeatDelayMs = 300;  // a click held on a value arrow steps again after this, then each kRepeatMs
constexpr uint64_t kRepeatMs = 100;

std::atomic<uint64_t> g_moved_ms{0};
std::atomic<uint64_t> g_options_ms{0};  // the OPTIONS page last took input
std::atomic<uint64_t> g_list_page_ms{0};  // a recomp page last read its input
std::atomic<uint64_t> g_click_ms{0};
// rows by their index plus one, 0 for none
std::atomic<uint32_t> g_hover{0};  // the row under the cursor
std::atomic<uint64_t> g_hover_ms{0};
std::atomic<uint32_t> g_target{0};  // the row the selection steps to
std::atomic<int> g_tab_hover{0};  // the tab under the cursor: -1 left of the current one, 1 right
std::atomic<uint64_t> g_tab_hover_ms{0};
uint32_t g_measure = 0;  // Text_Measure's {width, height}
// draw thread: the list Menu_DrawList draws, its centre and width
uint32_t g_draw_list = 0;
float g_draw_centre = 0;
float g_draw_width = 0;
// pad thread: the selection the last step left, the button held and when it went down or up
int g_stepped_from = -1;
uint16_t g_pressed = 0;
uint64_t g_press_ms = 0;
uint64_t g_release_ms = 0;
int g_tab_pull = 0;  // pad thread: the trigger a tab click holds, -1 left
uint64_t g_tab_pull_ms = 0;
// draw thread: the selected row's top and bottom, which its value's arrows sit between
float g_selected_top = 0;
float g_selected_bottom = 0;
std::atomic<int> g_arrow{0};  // the selected row's value arrow under the cursor, -1 left, 1 right
std::atomic<uint64_t> g_arrow_ms{0};
int g_repeat_arrow = 0;  // pad thread: the arrow a held click steps, -1 left, 1 right, and its next step's time
uint64_t g_repeat_ms = 0;

uint64_t NowMs() {
    auto since = std::chrono::steady_clock::now().time_since_epoch();
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(since).count());
}

bool Recent(const std::atomic<uint64_t>& ms) { return NowMs() - ms.load() < kFreshMs; }

// the cursor in the 2D target's pixels, with the frame placed over the window as the renderer places it
bool CursorOnScreen(int screen_w, int screen_h, float& x, float& y) {
    HWND hwnd = static_cast<HWND>(app::Window());
    POINT p;
    RECT r;
    if (!hwnd || GetForegroundWindow() != hwnd || !GetCursorPos(&p) || !ScreenToClient(hwnd, &p)) return false;
    if (!GetClientRect(hwnd, &r) || r.right <= 0 || r.bottom <= 0) return false;
    sr::Box frame = sr::FrameBox(float(r.right), float(r.bottom));
    x = sr::UnfitMenuX((p.x - frame.x) * screen_w / frame.w);
    y = (p.y - frame.y) * screen_h / frame.h;
    return true;
}

// a row of the menu's list on screen: its highlight bar spans the list's width less the bar's insets
void NoteRow(PPCContext& ctx, uint32_t list, uint32_t item, int index) {
    // a list on screen is a menu, also where the screen polls no list actions
    sr::NoteMenuShown();
    if (sr::InPlay() || sr::MenuOpen() || list != g_draw_list || list != R32(SYM_MenuList)) return;
    float scale = float(std::max(ctx.f[0], ctx.f[13]));
    float top = float(ctx.f[27]);
    float bottom = top + GF(item + kItemHeight) * scale;
    float insets = GF(list + XDK_MenuList_BarInset) + GF(list + XDK_MenuList_BarInset + kBarInsetSecond);
    float left = g_draw_centre - g_draw_width / 2;
    float right = left + g_draw_width - insets * scale;
    if (index == R16(list + kListSelected)) {
        g_selected_top = top;
        g_selected_bottom = bottom;
    }
    uint32_t screen = uint32_t(CallGuest(ctx, SYM_Screen_Size, {}));
    float cx = 0;
    float cy = 0;
    bool on = CursorOnScreen(int32_t(R32(screen)), int32_t(R32(screen + kScreenHeight)), cx, cy);
    bool inside = on && cx >= left && cx < right && cy >= top && cy < bottom;
    uint32_t row = uint32_t(index) + 1;
    if (inside) {
        g_hover = row;
        g_hover_ms = NowMs();
        if (Recent(g_moved_ms)) g_target = row;
    } else if (g_hover.load() == row) {
        g_hover = 0;
    }
}

// a tab's label about to be drawn: (text, font), f1 and f2 its centre, f3 its scale; the current tab sits at the
// screen's centre
void NoteTab(PPCContext& ctx) {
    if (sr::MenuOpen()) return;
    if (!g_measure) g_measure = mem::AllocSystem(8);
    if (!g_measure) return;
    double cx = ctx.f[1];
    double cy = ctx.f[2];
    double scale = ctx.f[3];
    CallGuest(ctx, SYM_Text_Measure, {g_measure, g_measure + 4, uint32_t(ctx.r[5]), 0xFFFFFFFFu, uint32_t(ctx.r[6])});
    uint32_t screen = uint32_t(CallGuest(ctx, SYM_Screen_Size, {}));
    ctx.f[1] = cx;
    ctx.f[2] = cy;
    ctx.f[3] = scale;
    int screen_w = int32_t(R32(screen));
    double half_w = int32_t(R32(g_measure)) * scale / 2;
    double half_h = int32_t(R32(g_measure + 4)) * scale / 2;
    float x = 0;
    float y = 0;
    bool on = CursorOnScreen(screen_w, int32_t(R32(screen + kScreenHeight)), x, y);
    if (!on || std::abs(x - cx) >= half_w || std::abs(y - cy) >= half_h) return;
    double centre = screen_w / 2.0;
    bool left = cx + half_w < centre;
    bool right = cx - half_w > centre;
    if (!left && !right) return;
    g_tab_hover = left ? -1 : 1;
    g_tab_hover_ms = NowMs();
}

// a bitmap about to be drawn: (bitmap) f1 left, f2 top, f3 width, f4 height; the selected row's arrows under the cursor
void NoteArrow(PPCContext& ctx) {
    if (!SYM_ArrowLeftBitmap || sr::InPlay() || sr::MenuOpen()) return;
    uint32_t bitmap = uint32_t(ctx.r[3]);
    int side = 0;
    if (bitmap == R32(SYM_ArrowLeftBitmap)) side = -1;
    if (bitmap == R32(SYM_ArrowRightBitmap)) side = 1;
    float left = float(ctx.f[1]);
    float top = float(ctx.f[2]);
    float width = float(ctx.f[3]);
    float height = float(ctx.f[4]);
    float middle = top + height / 2;
    if (!side || middle < g_selected_top || middle >= g_selected_bottom) return;
    // the draw's arguments, r3 to r10 and f1 to f4, and its return outlive the guest call
    PPCContext args = ctx;
    uint32_t screen = uint32_t(CallGuest(ctx, SYM_Screen_Size, {}));
    for (int i = 3; i <= 10; i++) ctx.r[i] = args.r[i];
    for (int i = 1; i <= 4; i++) ctx.f[i] = args.f[i];
    ctx.lr = args.lr;
    float x = 0;
    float y = 0;
    bool on = CursorOnScreen(int32_t(R32(screen)), int32_t(R32(screen + kScreenHeight)), x, y);
    if (!on || x < left || x >= left + width || y < top || y >= top + height) return;
    g_arrow = side;
    g_arrow_ms = NowMs();
}

// a click on a tab beside the current one holds its trigger for kHoldMs
bool PullTab(input::Pad& pad, uint64_t now) {
    if (!g_tab_pull) {
        if (!g_click_ms.load() || !g_tab_hover.load() || !Recent(g_tab_hover_ms)) return false;
        g_click_ms = 0;
        g_tab_pull = g_tab_hover;
        g_tab_pull_ms = now;
    }
    if (now - g_tab_pull_ms >= kHoldMs) {
        g_tab_pull = 0;
        g_release_ms = now;
        return false;
    }
    if (g_tab_pull < 0) pad.left_trigger = 255;
    else pad.right_trigger = 255;
    return true;
}

// the logical left button, which a swapped mouse has on the right
bool LeftHeld() {
    int vk = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

void DropTarget() {
    g_target = 0;
    g_stepped_from = -1;
}

// the pad button the mouse presses: up or down toward the target, then A for a click on the selection
uint16_t MouseButton() {
    uint32_t list = R32(SYM_MenuList);
    int arrow = Recent(g_arrow_ms) ? g_arrow.load() : 0;
    if (g_repeat_arrow && (arrow != g_repeat_arrow || !LeftHeld())) g_repeat_arrow = 0;
    if (!list || (!Recent(g_hover_ms) && !arrow)) {
        DropTarget();
        g_click_ms = 0;
        return 0;
    }
    int selected = R16(list + kListSelected);
    uint64_t click = g_click_ms.load();
    uint32_t hover = g_hover.load();
    uint64_t now = NowMs();
    if (click && arrow) {
        g_click_ms = 0;
        DropTarget();
        g_repeat_arrow = arrow;
        g_repeat_ms = now + kRepeatDelayMs;
        return arrow < 0 ? input::kDpadLeft : input::kDpadRight;
    }
    if (g_repeat_arrow && now >= g_repeat_ms) {
        g_repeat_ms = now + kRepeatMs;
        return g_repeat_arrow < 0 ? input::kDpadLeft : input::kDpadRight;
    }
    if (click && (now - click > kClickMs || !hover)) {
        g_click_ms = 0;
    } else if (click && int(hover) - 1 == selected) {
        g_click_ms = 0;
        DropTarget();
        return input::kA;
    } else if (click) {
        g_target = hover;
    }
    uint32_t target = g_target.load();
    if (!target) return 0;
    int index = int(target) - 1;
    int count = R16(list + kListCount);
    bool reachable = index < count && selected < count && R8(list + kListEnabled + index);
    if (!reachable || index == selected || selected == g_stepped_from) {
        DropTarget();
        return 0;
    }
    g_stepped_from = selected;
    return index < selected ? input::kDpadUp : input::kDpadDown;
}

// the selection jumps silently to the enabled row beside the target on its own side, as Menu_Up and Menu_Down
// leave it (8228CBA0), so the one press left moves it through the page's own input; only OPTIONS and the recomp
// pages act on the list's selection, others count their own index a press at a time (8229C2B8, 822F2780)
void JumpBesideTarget(PPCContext& ctx) {
    uint32_t list = R32(SYM_MenuList);
    uint32_t target = g_target.load();
    bool options = NowMs() - g_options_ms.load() < kOptionsFreshMs;
    if (!SYM_Menu_Highlight || !list || !target || (!options && !Recent(g_list_page_ms))) return;
    int index = int(target) - 1;
    int selected = R16(list + kListSelected);
    int count = R16(list + kListCount);
    if (index >= count || selected >= count || !R8(list + kListEnabled + index)) return;
    // the OPTIONS page takes no step for 150 ms after one; the mouse's press need not wait
    if (SYM_OptionsStepTimer && options) {
        CallGuest(ctx, SYM_Timer_Start, {SYM_OptionsStepTimer, 0});
    }
    int step = index < selected ? 1 : -1;
    int beside = index + step;
    while (beside != selected && !R8(list + kListEnabled + beside)) beside += step;
    if (index == selected || beside == selected) return;
    CallGuest(ctx, SYM_Menu_SetSelection, {uint32_t(beside)});
    CallGuest(ctx, SYM_Menu_Highlight, {uint32_t(selected), uint32_t(beside)});
}

}  // namespace

// the mouse in use counts as keyboard and mouse, so the prompts show keys; Windows also sends moves that move nothing
void sr::NoteMenuMouse(uint32_t msg) {
    static POINT last{};
    POINT at{};
    bool moved = msg == WM_MOUSEMOVE && GetCursorPos(&at) && (at.x != last.x || at.y != last.y);
    if (moved) last = at;
    if (moved || msg == WM_LBUTTONDOWN) sr::keys::NoteKbm();
    if (msg == WM_MOUSEMOVE) g_moved_ms = NowMs();
    if (msg == WM_LBUTTONDOWN) g_click_ms = NowMs();
}

void sr::NoteListPage() { g_list_page_ms = NowMs(); }

void sr::MenuMouseJump(PPCContext& ctx) {
    if (!g_target.load()) return;
    PPCContext frame = ctx;
    JumpBesideTarget(ctx);
    ctx = frame;
}

// the pad is polled far more often than the menus read it: a press holds until the selection moves or kHoldMs pass,
// then a release of kReleaseMs, so the menu sees each one
void sr::MenuMousePad(input::Pad& pad) {
    uint64_t now = NowMs();
    if (PullTab(pad, now)) return;
    if (g_pressed) {
        uint32_t list = R32(SYM_MenuList);
        bool moved = list && R16(list + kListSelected) != g_stepped_from;
        // only up and down end early, once the selection moved; A and the arrows' left and right hold the whole time
        bool step = g_pressed == input::kDpadUp || g_pressed == input::kDpadDown;
        bool holding = (!step || !moved) && now - g_press_ms < (step ? kStepHoldMs : kHoldMs);
        if (holding) {
            pad.buttons |= g_pressed;
            return;
        }
        g_pressed = 0;
        g_release_ms = now;
    }
    if (now - g_release_ms < kReleaseMs) return;
    g_pressed = MouseButton();
    g_press_ms = now;
    pad.buttons |= g_pressed;
}

// Menu_DrawList's row loop, a row on screen: r29 the list, r31 the row's item, r19 its index, f27 its top, f0 and f13
// the menus' two scales, the larger in use
void MenuRow(PPCContext& ctx, uint8_t*) {
    double scales[2] = {ctx.f[0], ctx.f[13]};
    NoteRow(ctx, uint32_t(ctx.r[29]), uint32_t(ctx.r[31]), int(uint16_t(ctx.r[19])));
    // the loop reads them again after the hook
    ctx.f[0] = scales[0];
    ctx.f[13] = scales[1];
}

PPC_EXTERN_FUNC(GUEST_ORIG(Menu_InputReady));
PPC_EXTERN_FUNC(GUEST_ORIG(Menu_DrawList));
PPC_EXTERN_FUNC(GUEST_ORIG(Text_Draw));
PPC_EXTERN_FUNC(GUEST_ORIG(Text_DrawCentred));
PPC_EXTERN_FUNC(GUEST_ORIG(Draw_Image));

// the OPTIONS page asks each frame once its 150 ms step wait has passed, and takes input on a yes
PPC_FUNC(GUEST(Menu_InputReady)) {
    bool options = uint32_t(ctx.lr) == SYM_OptionsReady_return;
    GUEST_ORIG(Menu_InputReady)(ctx, base);
    if (options && (ctx.r[3] & 0xFF)) g_options_ms = NowMs();
}

PPC_FUNC(GUEST(Menu_DrawList)) {
    g_draw_list = uint32_t(ctx.r[3]);
    g_draw_centre = float(ctx.f[1]);
    g_draw_width = float(ctx.f[3]);
    GUEST_ORIG(Menu_DrawList)(ctx, base);
}

PPC_FUNC(GUEST(Text_Draw)) {
    if (uint32_t copy = sr::PcText(uint32_t(ctx.r[5]))) ctx.r[5] = copy;
    sr::AchievementRowIcon(ctx);
    bool pinned = sr::PinTextLine(ctx);
    GUEST_ORIG(Text_Draw)(ctx, base);
    if (pinned) sr::UnpinTextLine(ctx);
}

PPC_FUNC(GUEST(Text_DrawCentred)) {
    if (uint32_t(ctx.lr) == SYM_TabLabel_return) NoteTab(ctx);
    GUEST_ORIG(Text_DrawCentred)(ctx, base);
}

PPC_FUNC(GUEST(Draw_Image)) {
    NoteArrow(ctx);
    uint32_t bitmap = uint32_t(ctx.r[3]);
    bool arrow = SYM_ArrowLeftBitmap && (bitmap == R32(SYM_ArrowLeftBitmap) || bitmap == R32(SYM_ArrowRightBitmap));
    if (arrow && sr::ValueArrowsHidden()) return;
    GUEST_ORIG(Draw_Image)(ctx, base);
}
