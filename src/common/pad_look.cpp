#include "common/pad_look.h"

#include <numbers>

#include "common/menu.h"
#include "common/settings.h"
#include "xdk/hle.h"

namespace {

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
