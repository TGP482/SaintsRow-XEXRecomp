// The mouse in the game's menus: the item a moving cursor is over becomes the selection, the last move onto it a press
// of up or down on the keyboard's pad so every menu updates as it would for a controller; a left click presses A. A
// click on a tab beside the current one pulls the trigger toward it.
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
#include "common/prompts.h"
#include "core/input.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// menu list: +0 first item, +0x3A u16 count, +0x3E u16 selected, +0x40 u8 enabled per item
constexpr uint32_t kListFirst = 0x00;
constexpr uint32_t kListCount = 0x3A;
constexpr uint32_t kListSelected = 0x3E;
constexpr uint32_t kListEnabled = 0x40;
// menu item: +4 next, the items a ring; +8 its UTF-16 label
constexpr uint32_t kItemNext = 0x04;
constexpr uint32_t kItemText = 0x08;
// Screen_Size: {s32 width, s32 height}
constexpr uint32_t kScreenHeight = 4;

constexpr uint64_t kFreshMs = 100;  // older, the menu is no longer drawn or the cursor no longer moving
constexpr uint64_t kClickMs = 1000;  // how long a click waits for the selection to reach its item
constexpr uint64_t kHoldMs = 100;  // shorter than the menus' repeat delay
constexpr uint64_t kReleaseMs = 50;

std::atomic<uint64_t> g_moved_ms{0};
std::atomic<uint64_t> g_click_ms{0};
std::atomic<uint32_t> g_hover{0};  // the label under the cursor
std::atomic<uint64_t> g_hover_ms{0};
std::atomic<uint32_t> g_target{0};  // the label the selection steps to
std::atomic<int> g_tab_hover{0};  // the tab under the cursor: -1 left of the current one, 1 right
std::atomic<uint64_t> g_tab_hover_ms{0};
uint32_t g_measure = 0;  // Text_Measure's {width, height}
float g_hover_top = 0;  // draw thread: the hovered label's rows
float g_hover_bottom = 0;
// pad thread: the selection the last step left, the button held and when it went down or up
int g_stepped_from = -1;
uint16_t g_pressed = 0;
uint64_t g_press_ms = 0;
uint64_t g_release_ms = 0;
int g_tab_pull = 0;  // pad thread: the trigger a tab click holds, -1 left
uint64_t g_tab_pull_ms = 0;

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

// the item's place on the list, -1 when it is not on it
int IndexOf(uint32_t list, uint32_t text) {
    uint32_t first = R32(list + kListFirst);
    uint32_t item = first;
    int count = R16(list + kListCount);
    for (int i = 0; item && i < count; i++) {
        if (R32(item + kItemText) == text) return i;
        item = R32(item + kItemNext);
    }
    return -1;
}

// the character creator and shops run over the world unpaused and keep their own index beside the list's (8231C7B0),
// so only presses may move theirs
bool CanJump() { return !R32(SYM_Player) || int32_t(R32(SYM_PauseDepth)) > 0; }

// the selection jumps to the target's neighbour, so the one press left makes the menu's own move onto it
void JumpNextTo(PPCContext& ctx, uint32_t text) {
    if (!CanJump()) return;
    uint32_t list = R32(SYM_MenuList);
    int index = list ? IndexOf(list, text) : -1;
    int selected = list ? R16(list + kListSelected) : -1;
    if (index < 0 || selected >= R16(list + kListCount) || std::abs(index - selected) < 2) return;
    int next = index < selected ? index + 1 : index - 1;
    CallGuest(ctx, SYM_Menu_SetSelection, {uint32_t(next)});
    if (R16(list + kListSelected) == next) CallGuest(ctx, SYM_Menu_Highlight, {uint32_t(selected), uint32_t(next)});
}

// an item's label about to be drawn: (x, y, text, unused, font) and f1 its scale
void NoteItem(PPCContext& ctx) {
    // a list on screen is a menu, also where the screen polls no list actions
    sr::NoteMenuShown();
    if (sr::InPlay() || sr::MenuOpen()) return;
    if (!g_measure) g_measure = mem::AllocSystem(8);
    if (!g_measure) return;
    float x = float(int32_t(ctx.r[3]));
    float y = float(int32_t(ctx.r[4]));
    uint32_t text = uint32_t(ctx.r[5]);
    uint32_t font = uint32_t(ctx.r[7]);
    double scale = ctx.f[1];
    CallGuest(ctx, SYM_Text_Measure, {g_measure, g_measure + 4, text, 0xFFFFFFFFu, font});
    uint32_t screen = uint32_t(CallGuest(ctx, SYM_Screen_Size, {}));
    float right = x + float(int32_t(R32(g_measure)) * scale);
    float bottom = y + float(int32_t(R32(g_measure + 4)) * scale);
    float cx = 0;
    float cy = 0;
    bool on = CursorOnScreen(int32_t(R32(screen)), int32_t(R32(screen + kScreenHeight)), cx, cy);
    bool inside = on && cx >= x && cx < right && cy >= y && cy < bottom;
    // where labels overlap, the item already under the cursor keeps it
    uint32_t hover = g_hover.load();
    bool kept = hover && hover != text && Recent(g_hover_ms) && cy >= g_hover_top && cy < g_hover_bottom;
    if (inside && !kept) {
        g_hover = text;
        g_hover_ms = NowMs();
        g_hover_top = y;
        g_hover_bottom = bottom;
        if (Recent(g_moved_ms)) {
            g_target = text;
            JumpNextTo(ctx, text);
        }
    } else if (!inside && hover == text) {
        g_hover = 0;
    }
    ctx.f[1] = scale;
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

void DropTarget() {
    g_target = 0;
    g_stepped_from = -1;
}

// the pad button the mouse presses: up or down toward the target, then A for a click on the selection
uint16_t MouseButton() {
    uint32_t list = R32(SYM_MenuList);
    if (!list || !Recent(g_hover_ms)) {
        DropTarget();
        g_click_ms = 0;
        return 0;
    }
    int selected = R16(list + kListSelected);
    uint64_t click = g_click_ms.load();
    uint32_t hover = g_hover.load();
    if (click && (NowMs() - click > kClickMs || !hover)) {
        g_click_ms = 0;
    } else if (click && IndexOf(list, hover) == selected) {
        g_click_ms = 0;
        DropTarget();
        return input::kA;
    } else if (click) {
        g_target = hover;
    }
    uint32_t target = g_target.load();
    if (!target) return 0;
    int index = IndexOf(list, target);
    bool reachable = index >= 0 && selected < R16(list + kListCount) && R8(list + kListEnabled + index);
    if (!reachable || index == selected || selected == g_stepped_from) {
        DropTarget();
        return 0;
    }
    g_stepped_from = selected;
    return index < selected ? input::kDpadUp : input::kDpadDown;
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

// the pad is polled far more often than the menus read it: a press holds until the selection moves or kHoldMs pass,
// then a release of kReleaseMs, so the menu sees each one
void sr::MenuMousePad(input::Pad& pad) {
    uint64_t now = NowMs();
    if (PullTab(pad, now)) return;
    if (g_pressed) {
        uint32_t list = R32(SYM_MenuList);
        bool moved = list && R16(list + kListSelected) != g_stepped_from;
        bool holding = (g_pressed == input::kA || !moved) && now - g_press_ms < kHoldMs;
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

PPC_EXTERN_FUNC(GUEST_ORIG(Text_Draw));
PPC_EXTERN_FUNC(GUEST_ORIG(Text_DrawCentred));

PPC_FUNC(GUEST(Text_Draw)) {
    if (uint32_t(ctx.lr) == SYM_MenuItemText_return) NoteItem(ctx);
    if (uint32_t copy = sr::PcText(uint32_t(ctx.r[5]))) ctx.r[5] = copy;
    GUEST_ORIG(Text_Draw)(ctx, base);
}

PPC_FUNC(GUEST(Text_DrawCentred)) {
    if (uint32_t(ctx.lr) == SYM_TabLabel_return) NoteTab(ctx);
    GUEST_ORIG(Text_DrawCentred)(ctx, base);
}
