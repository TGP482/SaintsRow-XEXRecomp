#include "common/mouse.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <numbers>

#include "app/app.h"
#include "common/keys.h"
#include "common/menu.h"
#include "common/pad_look.h"
#include "common/settings.h"
#include "xdk/hle.h"

namespace {

// Camera
constexpr uint32_t kCameraPitch = 0x160;  // float radians, clamped by Camera_Pitch

// Player
constexpr uint32_t kControlFlags = 0x1170;  // u32, 3 on foot, 5 in a vehicle (821680F0)
constexpr uint32_t kVehicleControls = 4;

constexpr UINT_PTR kCursorTimer = 0x53524D53;  // "SRMS", no other timer on the window
constexpr UINT kCursorPollMs = 16;
constexpr uint64_t kPlayTimeoutMs = 250;  // the camera stops running in menus and on loading screens
constexpr double kRadiansPerCount = 0.05 * std::numbers::pi / 180.0;  // at sensitivity 1

std::atomic<uint64_t> g_play_ms{0};
std::atomic<uint64_t> g_menu_ms{0};
std::atomic<bool> g_in_vehicle{false};
std::atomic<int64_t> g_dx{0};
std::atomic<int64_t> g_dy{0};
std::atomic<int> g_wheel{0};  // in WHEEL_DELTA units
sr::GyroLook g_gyro;  // guest thread, taken by Camera_Yaw for Camera_Pitch after it
bool g_captured = false;  // window thread

uint64_t NowMs() {
    auto since = std::chrono::steady_clock::now().time_since_epoch();
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(since).count());
}

HWND Hwnd() { return static_cast<HWND>(app::Window()); }

// the cursor held on the window's middle pixel, hidden by WM_SETCURSOR
void Capture() {
    if (g_captured) return;
    g_captured = true;
    RECT r;
    GetClientRect(Hwnd(), &r);
    POINT centre{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
    ClientToScreen(Hwnd(), &centre);
    RECT hold{centre.x, centre.y, centre.x + 1, centre.y + 1};
    ClipCursor(&hold);
    SetCursor(nullptr);
}

void Release() {
    if (!g_captured) return;
    g_captured = false;
    ClipCursor(nullptr);
    g_dx = 0;
    g_dy = 0;
}

void UpdateCapture() {
    bool hold = sr::InPlay() && !sr::MenuOpen() && GetForegroundWindow() == Hwnd();
    if (hold) Capture();
    else Release();
}

void RawMouse(intptr_t lp) {
    RAWINPUT raw;
    UINT size = sizeof(raw);
    if (GetRawInputData(HRAWINPUT(lp), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) return;
    if (raw.header.dwType != RIM_TYPEMOUSE || (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) return;
    g_dx += raw.data.mouse.lLastX;
    g_dy += raw.data.mouse.lLastY;
    sr::keys::NoteKbm();
}

// motion since the last take, as radians
double TakeYaw() {
    const sr::Settings& s = sr::Get();
    double yaw = double(g_dx.exchange(0)) * kRadiansPerCount * s.mouse_sensitivity_x;
    return s.invert_mouse_x ? -yaw : yaw;
}

// the camera's pitch grows looking down, as the mouse's y does
double TakePitch() {
    const sr::Settings& s = sr::Get();
    double pitch = double(g_dy.exchange(0)) * kRadiansPerCount * s.mouse_sensitivity_y;
    return s.invert_mouse_y ? -pitch : pitch;
}

}  // namespace

namespace sr {

bool InPlay() {
    bool paused = int32_t(kernel::R32(SYM_PauseDepth)) > 0;
    uint64_t now = NowMs();
    bool menu = now - g_menu_ms.load(std::memory_order_relaxed) < kPlayTimeoutMs;
    return !paused && !menu && now - g_play_ms.load(std::memory_order_relaxed) < kPlayTimeoutMs;
}

void NoteMenuShown() { g_menu_ms.store(NowMs(), std::memory_order_relaxed); }

bool OnFoot() { return !g_in_vehicle.load(std::memory_order_relaxed); }

int TakeWheel() {
    int delta = g_wheel.load();
    int notches = delta / WHEEL_DELTA;
    g_wheel -= notches * WHEEL_DELTA;
    return notches;
}

void MouseWindow(void* hwnd) {
    RAWINPUTDEVICE mouse{0x01, 0x02, 0, static_cast<HWND>(hwnd)};  // generic desktop, mouse
    RegisterRawInputDevices(&mouse, 1, sizeof(mouse));
    SetTimer(static_cast<HWND>(hwnd), kCursorTimer, kCursorPollMs, nullptr);
}

bool MouseMessage(void*, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result) {
    switch (msg) {
        case WM_INPUT:
            if (g_captured) RawMouse(lp);
            return false;
        case WM_MOUSEWHEEL:
            g_wheel += GET_WHEEL_DELTA_WPARAM(wp);
            return false;
        case WM_TIMER:
            if (wp != kCursorTimer) return false;
            UpdateCapture();
            *result = 0;
            return true;
        case WM_KILLFOCUS:
            Release();
            return false;
        case WM_SETCURSOR: {
            if (LOWORD(lp) != HTCLIENT || sr::MenuOpen()) return false;
            HCURSOR menu = g_captured ? nullptr : static_cast<HCURSOR>(sr::MenuCursor());
            if (!g_captured && !menu) return false;
            SetCursor(menu);
            *result = TRUE;
            return true;
        }
    }
    return false;
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(Camera_Yaw));
PPC_EXTERN_FUNC(GUEST_ORIG(Camera_Pitch));
PPC_EXTERN_FUNC(GUEST_ORIG(PlayerControls_Update));

// latched once the update is done, as its callback rewrites the flags each frame
PPC_FUNC(GUEST(PlayerControls_Update)) {
    GUEST_ORIG(PlayerControls_Update)(ctx, base);
    uint32_t player = kernel::R32(SYM_Player);
    bool vehicle = player && (kernel::R32(player + kControlFlags) & kVehicleControls);
    g_in_vehicle.store(vehicle, std::memory_order_relaxed);
}

// the frame's yaw turns on by the mouse's, the camera keeps it as its own
PPC_FUNC(GUEST(Camera_Yaw)) {
    g_play_ms.store(NowMs(), std::memory_order_relaxed);
    GUEST_ORIG(Camera_Yaw)(ctx, base);
    g_gyro = sr::TakeGyroLook();
    ctx.f[1] += TakeYaw() + g_gyro.yaw;
}

// before the pitch limits apply; the gyro's recenter levels the view
PPC_FUNC(GUEST(Camera_Pitch)) {
    uint32_t at = SYM_Camera + kCameraPitch;
    float pitch = g_gyro.recenter ? 0.0f : GF(at) + float(TakePitch() + g_gyro.pitch);
    g_gyro = {};
    uint32_t raw;
    std::memcpy(&raw, &pitch, 4);
    kernel::W32(at, raw);
    GUEST_ORIG(Camera_Pitch)(ctx, base);
}
