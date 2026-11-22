#include "common/pad_look.h"

#include <numbers>

#include "common/menu.h"
#include "common/settings.h"
#include "xdk/hle.h"

namespace {

// the look actions Input_ActionAxis reads from the right stick
constexpr uint32_t kLookX = 6;
constexpr uint32_t kLookY = 7;
constexpr uint32_t kVehicleLookX = 20;
constexpr uint32_t kVehicleLookY = 21;
// PadInvert, the game's own options
constexpr uint8_t kInvertX = 0x40;
constexpr uint8_t kInvertY = 0x20;
constexpr double kRadiansPerDegree = std::numbers::pi / 180.0;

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

PPC_EXTERN_FUNC(GUEST_ORIG(Input_ActionAxis));

// (action) f1 its axis from -1 to 1; the look actions come from the controller only, mouse look turns the camera
PPC_FUNC(GUEST(Input_ActionAxis)) {
    uint32_t action = uint32_t(ctx.r[3]);
    GUEST_ORIG(Input_ActionAxis)(ctx, base);
    const sr::Settings& s = sr::Get();
    if (action == kLookX || action == kVehicleLookX) ctx.f[1] *= s.pad_sensitivity_x;
    if (action == kLookY || action == kVehicleLookY) ctx.f[1] *= s.pad_sensitivity_y;
}
