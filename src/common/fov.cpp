// FIELD OF VIEW: the angle the frame draws with, scaled in tan space so vehicle speed widening keeps its share; the
// camera's own angle stays the game's, since the follow distance (8210F078) is worked out from it. Zooming in never
// zooms less than the game's, cutscenes keep their own
#include <algorithm>
#include <cmath>
#include <numbers>

#include "common/settings.h"
#include "xdk/hle.h"

namespace {

// Camera
constexpr uint32_t kCameraMode = 0x9E4;  // s32, 12 zoomed in (8210F648)
constexpr int32_t kZoomMode = 12;

constexpr uint32_t kCutscene = 0x8370D991;  // u8, Camera_DrawnFov leaves the angle unwidened while set
constexpr double kStockFov = 75.0;  // on foot, the mode's 60 at 4:3 widened to 16:9
constexpr double kHalfRadians = std::numbers::pi / 360.0;

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Camera_DrawnFov));

PPC_FUNC(GUEST(Camera_DrawnFov)) {
    GUEST_ORIG(Camera_DrawnFov)(ctx, base);
    if (kernel::R8(kCutscene)) return;
    double scale = std::tan(sr::Get().fov * kHalfRadians) / std::tan(kStockFov * kHalfRadians);
    if (int32_t(kernel::R32(SYM_Camera + kCameraMode)) == kZoomMode) scale = std::min(scale, 1.0);
    if (scale == 1.0) return;
    ctx.f[1] = float(std::atan(std::tan(ctx.f[1] * kHalfRadians) * scale) / kHalfRadians);
}
