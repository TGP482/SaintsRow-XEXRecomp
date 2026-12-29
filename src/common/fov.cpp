// FIELD OF VIEW: the angle the frame draws with, scaled in tan space so vehicle speed widening keeps its share; the
// camera's own angle stays the game's, since the follow distance (8210F078) is worked out from it. Zooming in never
// zooms less than the game's, cutscenes keep their own. A frame wider than the game's mode widens every angle by as
// much, so the sides show more
#include <algorithm>
#include <cmath>
#include <numbers>

#include "common/aspect.h"
#include "common/fine_aim.h"
#include "common/first_person.h"
#include "common/gun_view.h"
#include "common/head_view.h"
#include "common/mouse.h"
#include "common/settings.h"
#include "xdk/hle.h"

namespace {

constexpr double kMostInVehicle = 90.0;  // in first person, at speed too
constexpr double kStockFov = 75.0;  // on foot, the mode's 60 at 4:3 widened to 16:9
constexpr double kHalfRadians = std::numbers::pi / 360.0;

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Camera_DrawnFov));

PPC_FUNC(GUEST(Camera_DrawnFov)) {
    sr::LiftAim();
    GUEST_ORIG(Camera_DrawnFov)(ctx, base);
    double scale = std::max(1.0, double(sr::DisplayAspect() / sr::GameAspect()));
    if (!kernel::R8(SYM_CutsceneOn)) {  // Camera_DrawnFov leaves the angle unwidened in cutscenes
        uint32_t fov = sr::FirstPerson() ? sr::Get().first_person_fov : sr::Get().fov;
        double user = std::tan(fov * kHalfRadians) / std::tan(kStockFov * kHalfRadians);
        double share = sr::Zoomed() ? 1.0 : 0.0;
        // a wide first person view narrows along with the camera's own zoom
        if (sr::FirstPerson()) {
            double zoomed = sr::kNormalFov - GF(SYM_Camera + XDK_Camera_Fov);
            share = std::clamp(zoomed / (sr::kNormalFov - sr::AimedFov(kernel::R32(SYM_Player))), 0.0, 1.0);
        }
        user = std::lerp(user, std::min(user, 1.0), share);
        if (sr::FirstPerson()) {
            double most = std::tan(kMostInVehicle * kHalfRadians) / std::tan(ctx.f[1] * kHalfRadians);
            user = std::lerp(user, std::min(user, most), double(sr::InVehicle()));
        }
        scale *= user;
    }
    if (scale == 1.0) return;
    ctx.f[1] = float(std::atan(std::tan(ctx.f[1] * kHalfRadians) * scale) / kHalfRadians);
}
