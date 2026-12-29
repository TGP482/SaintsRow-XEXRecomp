#include "common/mouse.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <numbers>

#include "app/app.h"
#include "common/fine_aim.h"
#include "common/first_person.h"
#include "common/head_view.h"
#include "common/keys.h"
#include "common/menu.h"
#include "common/pad_look.h"
#include "common/settings.h"
#include "common/weapon_keys.h"
#include "xdk/hle.h"

namespace {

// Camera: its fields are the config's XDK_Camera_ layout, the demo's sit elsewhere
constexpr int32_t kZoomMode = 12;

// Player
constexpr uint32_t kOrientation = 0x20;  // 3x3 matrix
constexpr uint32_t kVehicleControls = 4;  // XDK_Human_ControlFlags bit

constexpr UINT_PTR kCursorTimer = 0x53524D53;  // "SRMS", no other timer on the window
constexpr UINT kCursorPollMs = 16;
constexpr uint64_t kPlayTimeoutMs = 250;  // the camera stops running in menus and on loading screens
constexpr uint32_t kPlayTimeoutFrames = 4;  // and that many game frames ran, so a stutter keeps the state it had
constexpr double kRadiansPerCount = 0.05 * std::numbers::pi / 180.0;  // at sensitivity 1
// Customize_Zoom keeps CustomizeDistance within these parts of the item's distance, never under kNearestDistance
constexpr float kNearestDistance = 0.3f;
constexpr double kNearestOfItem = 0.5;
constexpr double kFarthestOfItem = 1.5;
constexpr double kZoomPerCount = 0.002;  // of the item's distance, at sensitivity 1
constexpr double kZoomPerNotch = 0.1;

// Map_Input steps its zoom by zoom * axis cubed * kMapZoomRate each frame (822B6160)
constexpr uint32_t kMapZoomAction = 0xE;
constexpr double kMapZoomRate = 0.2;
constexpr double kMapZoomPerCount = 0.002;  // natural log of the zoom, at sensitivity 1
constexpr double kMapZoomPerNotch = 0.15;

// Radial_Update's stick reads, x then y, y up; it picks a slot past 0.75 (0x827B0244)
constexpr uint32_t kRadialX = 5;
constexpr uint32_t kRadialY = 4;
constexpr uint32_t kRadialVehicleX = 13;
constexpr uint32_t kRadialVehicleY = 12;
// the mouse's stick for the radial and the combo minigames
constexpr double kStickCounts = 100;  // mouse counts from the centre to a full push
constexpr double kLetGoCounts = 10;  // counts pulled back toward the centre that let a combo's stick go
constexpr uint64_t kRestMs = 100;  // after a let go the mouse pushes nothing until it rests this long
constexpr double kCommitCounts = 40;  // the push past which the game takes the stick's octant, 0.4 (8216FD30)
constexpr int kSnapOctants = 2;  // a circle's first push this near its start octant starts there
constexpr uint32_t kLeftStick = 0;  // Input_Stick's, the one the combos' circles are read from (8216FD30)

// Combo_Update's combo: after an element it waits for the stick and buttons let go before the next (821E7860)
constexpr uint32_t kComboState = 0xE74;
constexpr uint32_t kComboWaitsRelease = 2;
constexpr uint32_t kComboIndex = 0xE84;  // the element it waits on
constexpr uint32_t kComboButtons = 4;  // elements 0 to 3 are A, B, X and Y, the rest circles and directions
constexpr uint32_t kComboLastCircle = 0x1B;  // 4 to 0x1B circles, then the four directions
constexpr uint32_t kGestureSize = 0xC;  // ComboGestures: s32 start octant, clockwise from up

// when the game last ran something, by the clock and by its frame count
struct Seen {
    std::atomic<uint64_t> ms{0};
    std::atomic<uint32_t> frame{0};

    void Note() {
        frame.store(kernel::R32(SYM_FrameCount), std::memory_order_relaxed);
        ms.store(sr::keys::NowMs(), std::memory_order_relaxed);
    }

    bool Recent() const {
        uint64_t at = ms.load(std::memory_order_relaxed);
        if (!at) return false;
        uint32_t frames = kernel::R32(SYM_FrameCount) - frame.load(std::memory_order_relaxed);
        return sr::keys::NowMs() - at < kPlayTimeoutMs || frames < kPlayTimeoutFrames;
    }
};

Seen g_play;
Seen g_menu;
Seen g_hud;
Seen g_customize;
Seen g_map;
std::atomic<bool> g_in_vehicle{false};
std::atomic<int64_t> g_dx{0};
std::atomic<int64_t> g_dy{0};
std::atomic<int64_t> g_turn{0};  // right drag motion for a customize view
std::atomic<int64_t> g_zoom{0};
std::atomic<int> g_wheel{0};  // in WHEEL_DELTA units
std::atomic<int> g_zoom_wheel{0};  // the wheel over a customize view or the map, up zooms in
sr::GyroLook g_gyro;  // guest thread, taken by Camera_Yaw for Camera_Pitch after it
bool g_captured = false;  // window thread
std::atomic<bool> g_turning{false};  // a right drag turns a customize view's player or zooms the map

// the stick the mouse pushes for the weapon radial and the combo minigames; game thread
struct MouseStick {
    double x = 0;
    double y = 0;
};
MouseStick g_stick;

// a screen that ran this frame or the last, whichever of it and the camera runs first; game thread
struct FrameSeen {
    uint32_t frame = 0;
    bool ran = false;

    void Note() {
        frame = kernel::R32(SYM_FrameCount);
        ran = true;
    }

    bool Now() const { return ran && kernel::R32(SYM_FrameCount) - frame <= 1; }
};
FrameSeen g_radial;
FrameSeen g_combo;
bool g_combo_let_go = false;  // the combo wants the stick centred: a button element, or a release between elements
double g_combo_back = 0;  // counts pulled back toward the centre since the last push out
bool g_combo_settling = false;  // let go, waiting for the mouse to rest
uint64_t g_combo_moved_ms = 0;
int g_combo_start = -1;  // the circle element's start octant, -1 for other elements
bool g_in_radial = false;  // inside Radial_Update, its stick reads take g_stick
bool g_in_map = false;  // inside Map_Input, its zoom read takes the right drag

// the weapon radial or a combo minigame takes the mouse, the camera holds still under it
bool StickShown() { return g_radial.Now() || g_combo.Now(); }

HWND Hwnd() { return static_cast<HWND>(app::Window()); }

// a film or an in game cutscene has the screen with no menu over it, nothing to point at
bool CutsceneShown() { return sr::keys::MoviePlaying() || (kernel::R8(SYM_CutsceneOn) && !g_menu.Recent()); }

// window thread: the cursor shows only where there is something to point at, the panel always, the game's screens
// while the mouse and keyboard are in use; scripted scenes such as a stronghold's start are no cutscene
bool CursorShown() {
    if (g_captured) return false;
    if (sr::MenuOpen()) return true;
    bool pointing = g_menu.Recent() || g_customize.Recent() || g_map.Recent();
    return pointing && !CutsceneShown() && sr::keys::KbmActive();
}

// the cursor held on one pixel, hidden by WM_SETCURSOR
void Capture(POINT at) {
    if (g_captured) return;
    g_captured = true;
    RECT hold{at.x, at.y, at.x + 1, at.y + 1};
    ClipCursor(&hold);
    SetCursor(nullptr);
}

POINT Centre() {
    RECT r;
    GetClientRect(Hwnd(), &r);
    POINT centre{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
    ClientToScreen(Hwnd(), &centre);
    return centre;
}

// the menus' cursor, else the arrow: the window's class has none, so nothing else shows it again after a capture
HCURSOR Pointer() {
    HCURSOR menu = static_cast<HCURSOR>(sr::MenuCursor());
    return menu ? menu : LoadCursorW(nullptr, IDC_ARROW);
}

void Release() {
    g_turning = false;
    if (!g_captured) return;
    g_captured = false;
    ClipCursor(nullptr);
    SetCursor(CursorShown() ? Pointer() : nullptr);
    g_dx = 0;
    g_dy = 0;
}

// in play the mouse looks; a customize view turns and the map zooms while the right button is held, the cursor
// staying where it was
void UpdateCapture() {
    bool foreground = GetForegroundWindow() == Hwnd() && !sr::MenuOpen();
    bool turn = (sr::CustomizeShown() || sr::MapShown()) && (GetAsyncKeyState(VK_RBUTTON) & 0x8000);
    POINT at;
    if (foreground && sr::InPlay()) {
        Capture(Centre());
    } else if (foreground && turn && GetCursorPos(&at)) {
        Capture(at);
        g_turning = true;
    } else {
        Release();
    }
    // WM_SETCURSOR only comes with a move, so a cutscene starting or ending under a still cursor is caught here
    static bool was_shown = true;
    bool shown = CursorShown();
    if (foreground && shown != was_shown) SetCursor(shown ? Pointer() : nullptr);
    was_shown = shown;
}

// the window gets no WM_MOUSEWHEEL, so notches come from raw input, zooming a customize view or the map; any use makes
// the mouse the input in use, its motion is taken only while the cursor is held
void RawMouse(intptr_t lp) {
    RAWINPUT raw;
    UINT size = sizeof(raw);
    if (GetRawInputData(HRAWINPUT(lp), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) return;
    if (raw.header.dwType != RIM_TYPEMOUSE) return;
    if (raw.data.mouse.usButtonFlags & RI_MOUSE_WHEEL) {
        SHORT delta = SHORT(raw.data.mouse.usButtonData);
        if (sr::CustomizeShown() || sr::MapShown()) g_zoom_wheel += delta;
        else g_wheel += delta;
    }
    if (raw.data.mouse.lLastX || raw.data.mouse.lLastY || raw.data.mouse.usButtonFlags) sr::keys::NoteKbm();
    if (!g_captured || (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) return;
    if (g_turning) {
        g_turn += raw.data.mouse.lLastX;
        g_zoom += raw.data.mouse.lLastY;
    } else {
        g_dx += raw.data.mouse.lLastX;
        g_dy += raw.data.mouse.lLastY;
    }
}

// motion since the last take, as radians
double TakeYaw() {
    const sr::Settings& s = sr::Get();
    float sensitivity = sr::Zoomed() ? s.aim_sensitivity_x : s.mouse_sensitivity_x;
    double yaw = double(g_dx.exchange(0)) * kRadiansPerCount * sensitivity;
    return s.invert_mouse_x ? -yaw : yaw;
}

// a drag right turns the player as the right stick's right does, clockwise from above
double TakeTurn() {
    const sr::Settings& s = sr::Get();
    double turn = -double(g_turn.exchange(0)) * kRadiansPerCount * s.mouse_sensitivity_x;
    return s.invert_mouse_x ? -turn : turn;
}

// the camera's pitch grows looking down, as the mouse's y does
double TakePitch() {
    const sr::Settings& s = sr::Get();
    float sensitivity = sr::Zoomed() ? s.aim_sensitivity_y : s.mouse_sensitivity_y;
    double pitch = double(g_dy.exchange(0)) * kRadiansPerCount * sensitivity;
    return s.invert_mouse_y ? -pitch : pitch;
}

}  // namespace

namespace sr {

bool InPlay() {
    bool paused = int32_t(kernel::R32(SYM_PauseDepth)) > 0;
    return !paused && !g_menu.Recent() && g_play.Recent();
}

bool HudOnScreen() { return InPlay() || (g_hud.Recent() && !g_menu.Recent()); }

void NoteHudDrawn() { g_hud.Note(); }

void NoteMenuShown() { g_menu.Note(); }

bool CustomizeShown() { return g_customize.Recent(); }

bool MapShown() { return g_map.Recent(); }

bool RadialShown() { return g_radial.Now(); }

bool OnFoot() { return !g_in_vehicle.load(std::memory_order_relaxed); }

bool Zoomed() { return FineAiming() || int32_t(kernel::R32(SYM_Camera + XDK_Camera_Mode)) == kZoomMode; }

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
            RawMouse(lp);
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
            SetCursor(CursorShown() ? Pointer() : nullptr);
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
    bool vehicle = player && (kernel::R32(player + XDK_Human_ControlFlags) & kVehicleControls);
    g_in_vehicle.store(vehicle, std::memory_order_relaxed);
    sr::UpdateWeaponKeys(ctx, StickShown());
    sr::UpdateFineAim(ctx);
    sr::UpdateFirstPerson();
}

namespace {

// look input as the camera update (8210D518) marks the stick's, which it only sees by the turn rates: an easing back
// behind ends, and a driven vehicle's camera waits before following again
void MarkLook(PPCContext& ctx, uint32_t velocity) {
    uint32_t flags_at = SYM_Camera + XDK_Camera_Flags;
    uint8_t flags = kernel::R8(flags_at);
    uint8_t easing = uint8_t(XDK_Camera_EasingBehind);
    if (flags & easing) kernel::W8(flags_at, uint8_t((flags & ~easing) | XDK_Camera_EasedBehind));
    if (XDK_Camera_LevelAtOnce) kernel::W8(SYM_Camera + XDK_Camera_LevelAtOnce, 0);
    double dt = ctx.f[1];
    bool driving = uint8_t(kernel::CallGuest(ctx, SYM_Camera_FollowsVehicle, {})) != 0;
    if (driving) {
        float x = GF(velocity);
        float y = GF(velocity + 4);
        float z = GF(velocity + 8);
        // the demo has one delay at every speed
        bool slow = SYM_LookSlowSpeed && x * x + y * y + z * z < GF(SYM_LookSlowSpeed);
        float delay = slow ? GF(SYM_LookDelaySlow) : GF(SYM_LookDelay);
        kernel::CallGuest(ctx, SYM_Timer_Start, {SYM_LookTimer, uint32_t(int32_t(delay * 1000.0f))});
    }
    ctx.f[1] = dt;
}

// zoomed in, Camera_Yaw turns the heading it keeps by the stick alone, so the mouse's turn goes into it too
void TurnZoomedHeading(double yaw) {
    uint32_t at = SYM_Camera + XDK_Camera_Heading;
    float heading = float(std::remainder(double(GF(at)) + yaw, 2.0 * std::numbers::pi));
    uint32_t raw;
    std::memcpy(&raw, &heading, 4);
    kernel::W32(at, raw);
}

}  // namespace

// the frame's yaw turns on by the mouse's, the camera keeps it as its own; r4 the target's velocity
PPC_FUNC(GUEST(Camera_Yaw)) {
    g_play.Note();
    if (sr::FirstPerson()) sr::StopTrailing();
    g_gyro = sr::TakeGyroLook();
    if (StickShown()) {
        g_gyro = {};
        GUEST_ORIG(Camera_Yaw)(ctx, base);
        if (sr::ByHead()) sr::TurnHead(0);
        return;
    }
    double yaw = TakeYaw() + g_gyro.yaw;
    bool pitched = g_dy.load(std::memory_order_relaxed) != 0 || g_gyro.pitch != 0;
    if (yaw != 0 || pitched) MarkLook(ctx, uint32_t(ctx.r[4]));
    GUEST_ORIG(Camera_Yaw)(ctx, base);
    ctx.f[1] += yaw;
    if (sr::ByHead()) sr::TurnHead(yaw);
    if (yaw != 0 && sr::Zoomed()) TurnZoomedHeading(yaw);
}

// before the pitch limits apply; the gyro's recenter levels the view
PPC_FUNC(GUEST(Camera_Pitch)) {
    uint32_t at = SYM_Camera + XDK_Camera_Pitch;
    double turn = StickShown() ? 0.0 : TakePitch() + g_gyro.pitch;
    bool level = g_gyro.recenter;
    float pitch = level ? 0.0f : GF(at) + float(turn);
    g_gyro = {};
    uint32_t raw;
    std::memcpy(&raw, &pitch, 4);
    kernel::W32(at, raw);
    bool first_person = sr::FirstPerson();
    bool by_head = sr::ByHead();
    if (by_head) kernel::W32(SYM_LookTimer, ~0u);  // or the game would level the pitch in a car
    if (first_person) sr::SwapPitchLimits();
    GUEST_ORIG(Camera_Pitch)(ctx, base);
    if (first_person) sr::SwapPitchLimits();
    if (by_head) sr::NodHead(level);
}

PPC_EXTERN_FUNC(GUEST_ORIG(Radial_Update));
PPC_EXTERN_FUNC(GUEST_ORIG(Input_ActionAxis));
PPC_EXTERN_FUNC(GUEST_ORIG(Combo_Update));
PPC_EXTERN_FUNC(GUEST_ORIG(Input_Stick));

namespace {

// the mouse's counts gathered within kStickCounts of the centre, kept where the mouse left them, y down; centred
// while a controller is in use, so the pad's own stick reads through
void PushStick(double dx, double dy) {
    g_stick.x += dx;
    g_stick.y += dy;
    double length = std::hypot(g_stick.x, g_stick.y);
    if (length > kStickCounts) {
        g_stick.x *= kStickCounts / length;
        g_stick.y *= kStickCounts / length;
    }
}

const MouseStick& TakeStick() {
    if (!sr::keys::KbmActive()) {
        g_stick = {};
        g_dx = 0;
        g_dy = 0;
        return g_stick;
    }
    PushStick(double(g_dx.exchange(0)), double(g_dy.exchange(0)));
    return g_stick;
}

void LetGoCombo() {
    g_stick = {};
    g_dx = 0;
    g_dy = 0;
    g_combo_back = 0;
    g_combo_settling = true;
}

// a mouse drawing a circle first moves along it, a quarter turn from where a pad's stick would point, so a circle's
// first push near its start octant starts there; the turn that follows is still the player's
void SnapToCircleStart() {
    if (g_combo_start < 0) return;
    constexpr double kOctant = std::numbers::pi / 4;
    double angle = std::atan2(g_stick.x, -g_stick.y);  // clockwise from up, y down
    int octant = int(std::lround(angle / kOctant)) & 7;
    int off = (octant - g_combo_start + 12) % 8 - 4;
    if (std::abs(off) > kSnapOctants) return;
    double length = std::hypot(g_stick.x, g_stick.y);
    g_stick.x = length * std::sin(g_combo_start * kOctant);
    g_stick.y = -length * std::cos(g_combo_start * kOctant);
}

// a combo's stick: a pull back lets it go at once, as a pad's spring would, so the hand coming back to the middle
// is no push the other way
const MouseStick& TakeComboStick() {
    if (!sr::keys::KbmActive()) return TakeStick();
    double dx = double(g_dx.exchange(0));
    double dy = double(g_dy.exchange(0));
    uint64_t now = sr::keys::NowMs();
    if (dx != 0 || dy != 0) g_combo_moved_ms = now;
    if (g_combo_settling) {
        g_combo_settling = now - g_combo_moved_ms < kRestMs;
        return g_stick;
    }
    double length = std::hypot(g_stick.x, g_stick.y);
    double back = length > 0 ? -(dx * g_stick.x + dy * g_stick.y) / length : 0;
    g_combo_back = back > 0 ? g_combo_back + back : 0;
    if (g_combo_back >= kLetGoCounts) {
        LetGoCombo();
        return g_stick;
    }
    PushStick(dx, dy);
    if (length < kCommitCounts && std::hypot(g_stick.x, g_stick.y) >= kCommitCounts) SnapToCircleStart();
    return g_stick;
}

// the axis that steps the map's zoom as the right drag and the wheel since the last take do, as far as one frame's
// full push goes; a drag up zooms in
double TakeMapZoom() {
    const sr::Settings& s = sr::Get();
    double counts = double(g_zoom.exchange(0)) * s.mouse_sensitivity_y;
    if (s.invert_mouse_y) counts = -counts;
    double notches = double(g_zoom_wheel.exchange(0)) / WHEEL_DELTA;
    double zoom = notches * kMapZoomPerNotch - counts * kMapZoomPerCount;
    if (zoom == 0) return 0;
    double step = std::exp(zoom) - 1.0;
    return std::clamp(std::cbrt(step / kMapZoomRate), -1.0, 1.0);
}

void PutFloat(uint32_t va, float value) {
    uint32_t raw;
    std::memcpy(&raw, &value, 4);
    kernel::W32(va, raw);
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(ShoulderCamera_Update));

// FINE AIM's camera runs in place of the follow camera and keeps its own angles, so it takes the mouse here
PPC_FUNC(GUEST(ShoulderCamera_Update)) {
    g_play.Note();
    sr::TurnFineAim(float(ctx.f[1]));
    sr::GyroLook gyro = sr::TakeGyroLook();
    if (!StickShown()) {
        uint32_t pitch_at = SYM_Camera + XDK_Camera_ShoulderPitch;
        uint32_t heading_at = SYM_Camera + XDK_Camera_ShoulderHeading;
        double turn = TakePitch() + gyro.pitch;
        PutFloat(pitch_at, gyro.recenter ? 0.0f : float(GF(pitch_at) + turn));
        PutFloat(heading_at, float(GF(heading_at) + TakeYaw() + gyro.yaw));
    }
    GUEST_ORIG(ShoulderCamera_Update)(ctx, base);
}

PPC_EXTERN_FUNC(GUEST_ORIG(Map_Input));

// a right drag zooms the map; its sideways motion turns nothing here
PPC_FUNC(GUEST(Map_Input)) {
    g_map.Note();
    g_turn = 0;
    g_in_map = true;
    GUEST_ORIG(Map_Input)(ctx, base);
    g_in_map = false;
}

// the radial picks an item only with its stick at rest, so an item key lets the mouse's stick go
PPC_FUNC(GUEST(Radial_Update)) {
    if (sr::keys::ItemHeld()) {
        g_stick = {};
        g_dx = 0;
        g_dy = 0;
    }
    g_radial.Note();
    g_in_radial = true;
    GUEST_ORIG(Radial_Update)(ctx, base);
    g_in_radial = false;
}

// while the mouse moves, the radial reads its stick instead of the pad's
PPC_FUNC(GUEST(Input_ActionAxis)) {
    uint32_t action = uint32_t(ctx.r[3]);
    GUEST_ORIG(Input_ActionAxis)(ctx, base);
    if (g_in_map && action == kMapZoomAction) {
        double axis = TakeMapZoom();
        if (axis != 0) ctx.f[1] = axis;
        return;
    }
    if (!g_in_radial) return;
    const MouseStick& stick = TakeStick();
    if (stick.x == 0 && stick.y == 0) return;
    if (action == kRadialX || action == kRadialVehicleX) ctx.f[1] = stick.x / kStickCounts;
    if (action == kRadialY || action == kRadialVehicleY) ctx.f[1] = -stick.y / kStickCounts;
}

// (combo, elements, count); once it has judged the frame, the mouse's stick lets go as a pad's would for whatever
// comes next, before the stick is read again, so the next circle starts afresh
PPC_FUNC(GUEST(Combo_Update)) {
    uint32_t combo = uint32_t(ctx.r[3]);
    uint32_t elements = uint32_t(ctx.r[4]);
    uint32_t count = uint32_t(ctx.r[5]);
    GUEST_ORIG(Combo_Update)(ctx, base);
    g_combo.Note();
    uint32_t index = kernel::R32(combo + kComboIndex);
    uint32_t element = index < count ? kernel::R32(elements + index * 4) : 0;
    bool button = index < count && element < kComboButtons;
    bool circle = index < count && element >= kComboButtons && element <= kComboLastCircle;
    g_combo_start = circle ? int32_t(kernel::R32(SYM_ComboGestures + element * kGestureSize)) : -1;
    bool judged = uint32_t(ctx.r[3]) != 0;
    g_combo_let_go = button || kernel::R32(combo + kComboState) == kComboWaitsRelease;
    if (judged || g_combo_let_go) LetGoCombo();
}

// while the mouse moves, a combo minigame's circles and its stick's knob follow the mouse's stick
PPC_FUNC(GUEST(Input_Stick)) {
    uint32_t which = uint32_t(ctx.r[3]);
    uint32_t x_out = uint32_t(ctx.r[4]);
    uint32_t y_out = uint32_t(ctx.r[5]);
    GUEST_ORIG(Input_Stick)(ctx, base);
    if (which != kLeftStick || !g_combo.Now()) return;
    if (g_combo_let_go) return;
    const MouseStick& stick = TakeComboStick();
    if (stick.x == 0 && stick.y == 0) return;
    PutFloat(x_out, float(stick.x / kStickCounts));
    PutFloat(y_out, float(-stick.y / kStickCounts));
}

PPC_EXTERN_FUNC(GUEST_ORIG(Customize_Zoom));

namespace {

// a right drag turns the player as the right stick does (822882C0), never a vehicle on show
void UpdateTurn(PPCContext& ctx) {
    double turn = TakeTurn();
    uint32_t player = kernel::R32(SYM_Player);
    bool free = player && !kernel::R32(player + XDK_Human_Vehicle) && !kernel::R8(SYM_CustomizeTurnLocked);
    if (turn == 0 || !free) return;
    ctx.f[1] = turn;
    kernel::CallGuest(ctx, SYM_Matrix_Turn, {player + kOrientation});
}

// a right drag up or the wheel up moves nearer, within the game's own limits for the item
void UpdateZoom(double item) {
    const sr::Settings& s = sr::Get();
    double counts = double(g_zoom.exchange(0)) * s.mouse_sensitivity_y;
    if (s.invert_mouse_y) counts = -counts;
    double notches = double(g_zoom_wheel.exchange(0)) / WHEEL_DELTA;
    double step = item * (counts * kZoomPerCount - notches * kZoomPerNotch);
    if (step == 0) return;
    float nearest = std::max(kNearestDistance, float(item * kNearestOfItem));
    float farthest = float(item * kFarthestOfItem);
    float stepped = GF(SYM_CustomizeDistance) + float(step);
    float distance = std::clamp(stepped, nearest, farthest);
    uint32_t raw;
    std::memcpy(&raw, &distance, 4);
    kernel::W32(SYM_CustomizeDistance, raw);
}

}  // namespace

PPC_FUNC(GUEST(Customize_Zoom)) {
    double item = ctx.f[1];
    g_customize.Note();
    GUEST_ORIG(Customize_Zoom)(ctx, base);
    UpdateTurn(ctx);
    UpdateZoom(item);
}

PPC_EXTERN_FUNC(GUEST_ORIG(AimAssist_Apply));

// no aim assist on keyboard and mouse, nor with AIM ASSIST off: both switches off for the call, which then only clears
// the steer
PPC_FUNC(GUEST(AimAssist_Apply)) {
    if (!sr::keys::KbmActive() && sr::Get().aim_assist) {
        uint32_t pitch_at = SYM_Camera + XDK_Camera_Pitch;
        float pitch = GF(pitch_at);
        GUEST_ORIG(AimAssist_Apply)(ctx, base);
        if (!sr::FineAiming()) return;
        // it only knows the follow camera
        uint32_t shoulder_at = SYM_Camera + XDK_Camera_ShoulderPitch;
        PutFloat(shoulder_at, GF(shoulder_at) + GF(pitch_at) - pitch);
        PutFloat(pitch_at, pitch);
        return;
    }
    uint8_t slow = kernel::R8(SYM_AimAssistSlow);
    uint8_t steer = kernel::R8(SYM_AimAssistSteer);
    kernel::W8(SYM_AimAssistSlow, 0);
    kernel::W8(SYM_AimAssistSteer, 0);
    GUEST_ORIG(AimAssist_Apply)(ctx, base);
    kernel::W8(SYM_AimAssistSlow, slow);
    kernel::W8(SYM_AimAssistSteer, steer);
    if (!XDK_Camera_AimSlow) return;
    float none = 1.0f;
    uint32_t raw;
    std::memcpy(&raw, &none, 4);
    kernel::W32(SYM_Camera + XDK_Camera_AimSlow, raw);
}
