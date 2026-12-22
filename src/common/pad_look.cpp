#include "common/pad_look.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

#include "common/menu.h"
#include "common/settings.h"
#include "xdk/hle.h"

namespace {

// PadInvert, the game's own options
constexpr uint8_t kInvertX = 0x40;
constexpr uint8_t kInvertY = 0x20;
constexpr double kRadiansPerDegree = std::numbers::pi / 180.0;

// Saints Row 2's fine aim stick, from its camera_free.xtbl: slow and even near the middle for lining up a shot, past
// that it builds up to a fast pan. Speeds in radians a second
struct Pan {
    float slow, fast;
    float inner;  // how much of the push still counts as slow in a fast pan
    float dead;   // a fast pan ignores this much drift across it
    float scale;
};
constexpr Pan kPanX = {0.7f, 7.5f, 0.7f, 0.15f, 1.0f};
constexpr Pan kPanY = {0.3f, 4.0f, 0.49f, 0.3f, 0.3f};
constexpr float kSlowReach = 0.7f;
constexpr float kSpeedUp = 0.25f;  // shares of the fast pan a second
constexpr float kSlowDown = 10.0f;

// the turn rate for one axis' push, reach how far the stick is out in all
float PanRate(const Pan& pan, float push, float reach, float seconds, float rate) {
    if (reach <= kSlowReach) return push * pan.slow * pan.scale;
    if (std::abs(push) <= pan.dead) return 0;
    float target = push * (pan.slow * pan.inner + pan.fast * (reach - pan.inner)) * pan.scale;
    bool faster = target * rate >= 0 && std::abs(target) > std::abs(rate);
    float step = pan.fast * (faster ? kSpeedUp : kSlowDown) * seconds;
    return rate + std::clamp(target - rate, -step, step);
}

constexpr float kSlowY = 0.775f;  // aim assist slows up and down less, from its aim_assist.xtbl

float g_rate_x = 0;
float g_rate_y = 0;

void AddTo(uint32_t va, float turn) { kernel::W32(va, std::bit_cast<uint32_t>(GF(va) + turn)); }

}  // namespace

sr::GyroLook sr::TakeGyroLook() {
    gyro::Turn turn = gyro::Take(Get().gyro);
    if (MenuOpen()) return {};
    uint8_t invert = kernel::R8(SYM_PadInvert);
    // the gyro turns left positive
    double yaw = -turn.yaw * kRadiansPerDegree;
    double pitch = turn.pitch * kRadiansPerDegree;
    return {.yaw = invert & kInvertX ? -yaw : yaw, .pitch = invert & kInvertY ? -pitch : pitch,
            .recenter = turn.recenter};
}

void sr::TurnFineAim(float seconds) {
    uint32_t x_at = SYM_Camera + XDK_Camera_ShoulderStickX;
    uint32_t y_at = SYM_Camera + XDK_Camera_ShoulderStickY;
    float x = GF(x_at) * GF(SYM_Camera + XDK_Camera_SensitivityX);
    float y = GF(y_at) * GF(SYM_Camera + XDK_Camera_SensitivityY);
    if (kernel::R8(SYM_PadInvert) & kInvertX) x = -x;
    if (SYM_AimTuning) {
        float slow = GF(SYM_Camera + XDK_Camera_AimSlow);
        float share = (1.0f - slow) / (1.0f - GF(SYM_AimTuning));
        x *= slow;
        y *= std::lerp(1.0f, kSlowY, share);
        AddTo(SYM_Camera + XDK_Camera_ShoulderHeading, GF(SYM_Camera + XDK_Camera_AimSteer) * seconds);
    }
    kernel::W32(SYM_Camera + XDK_Camera_StickX, std::bit_cast<uint32_t>(x));
    kernel::W32(SYM_Camera + XDK_Camera_StickY, std::bit_cast<uint32_t>(y));
    // the game would turn by them too, at one flat speed
    kernel::W32(x_at, 0);
    kernel::W32(y_at, 0);
    float reach = std::hypot(x, y);
    g_rate_x = PanRate(kPanX, x, reach, seconds, g_rate_x);
    g_rate_y = PanRate(kPanY, y, reach, seconds, g_rate_y);
    AddTo(SYM_Camera + XDK_Camera_ShoulderHeading, g_rate_x * seconds);
    AddTo(SYM_Camera + XDK_Camera_ShoulderPitch, g_rate_y * seconds);
}
