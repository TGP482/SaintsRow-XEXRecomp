// FINE AIM: the shoulder camera is all still in the game, with its own zoom, strafing walk and tighter spread. Only
// the debug console's camera_first_mode starts it, so the unused "shoulder cam" button runs that command
#include "common/fine_aim.h"

#include "common/settings.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr uint32_t kShoulderAction = 3;  // RS in schemes A and B, LB in C
constexpr uint32_t kShoulderCamera = 8;  // the camera's type, its first field
constexpr uint32_t kGunReady = 0x10;  // XDK_Human_FootActions bit, a gun without a scope (82167690)
constexpr uint8_t kSprinting = 4;  // XDK_Human_SprintFlags bit

bool CanAim(uint32_t player) {
    bool gun = R32(player + XDK_Human_FootActions) & kGunReady;
    bool sprinting = R8(player + XDK_Human_SprintFlags) & kSprinting;
    return sr::Get().fine_aim && gun && !sprinting;
}

bool Pressed(PPCContext& ctx) { return CallGuest(ctx, SYM_Input_JustPressed, {kShoulderAction}) & 0xFF; }

// the command does nothing unless the console says it is running one
void Toggle(PPCContext& ctx) {
    uint32_t running = R32(SYM_ConsoleRunning);
    W32(SYM_ConsoleRunning, 1);
    CallGuest(ctx, SYM_ShoulderCamera_Toggle, {});
    W32(SYM_ConsoleRunning, running);
}

}  // namespace

namespace sr {

bool FineAiming() { return R8(SYM_ShoulderCameraOn) != 0; }

void UpdateFineAim(PPCContext& ctx) {
    uint32_t player = R32(SYM_Player);
    if (!player || int32_t(R32(SYM_PauseDepth)) > 0) return;
    bool aiming = FineAiming();
    // loading a game resets the camera but leaves the flag set
    bool lost = aiming && R32(SYM_Camera) != kShoulderCamera;
    bool wanted = !lost && CanAim(player) && aiming != Pressed(ctx);
    if (wanted != aiming) Toggle(ctx);
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(Cutscene_Play));

// a cutscene hands the view back to whatever camera was up, so the shoulder one goes first
PPC_FUNC(GUEST(Cutscene_Play)) {
    if (sr::FineAiming()) Toggle(ctx);
    GUEST_ORIG(Cutscene_Play)(ctx, base);
}
