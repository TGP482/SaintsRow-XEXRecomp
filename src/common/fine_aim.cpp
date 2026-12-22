// FINE AIM: the shoulder camera is all still in the game, with its own zoom, strafing walk and tighter spread. Only
// the debug console's camera_first_mode starts it, so the unused "shoulder cam" button runs that command. Where the
// camera sits and how it moves is Saints Row 2's, from its camera_free.xtbl
#include "common/fine_aim.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iterator>

#include "common/aspect.h"
#include "common/settings.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr uint32_t kShoulderAction = 3;  // RS in schemes A and B, LB in C
constexpr uint32_t kShoulderCamera = 8;  // the camera's type, its first field
constexpr uint32_t kGunReady = 0x10;  // XDK_Human_FootActions bit, a gun without a scope (82167690)
constexpr uint8_t kSprinting = 4;  // XDK_Human_SprintFlags bit
constexpr uint8_t kOffPivot = 0x80;  // XDK_Camera_ShoulderFlags bit

constexpr uint32_t kHumanHeight = 0x18;  // the y of its feet
// Camera: the rows of the matrix it is turning to
constexpr uint32_t kRight = 0x74;
constexpr uint32_t kForward = 0x8C;

constexpr float kFov = 40.0f;
constexpr float kNormalFov = 60.0f;
constexpr float kAimLift = 0.0605432354f;  // the game's own AimLift
constexpr float kFineAimLift = kAimLift * kFov / kNormalFov;
constexpr float kBlendSeconds = 0.2f;
constexpr float kPitchUp = -1.309f;  // 75 degrees
constexpr float kPitchDown = 0.96f;  // 55 degrees

// metres off the head, standing then crouched
constexpr float kSide[] = {0.65f, 0.55f};
constexpr float kSide43 = 0.45f;
constexpr float kBack[] = {1.38f, 1.19f};
constexpr float kStandingHead = 1.539f;  // the game's own (8210FEE0)
constexpr float kCrouchDrop = 0.45f;

constexpr float kRecover = 2.0f;  // shares of the full distance a second, once a wall lets go

// the aim assist's numbers in AimTuning's order, from aim_assist.xtbl
constexpr float kAimTuning[] = {0.35f, 0.7f, 0.35f, kFineAimLift, 50.0f, 150.0f, 0.9f, 0.9f, 4.0f, 1.8f, 7.5f, 2.0f};
constexpr float kAimTargetHeight = 0.9f;

// the kick of a shot, 0.003 radians fading out, from camera_shake.xtbl
constexpr float kKick = 0.00015f;
constexpr uint32_t kKickMs = 200;
constexpr uint32_t kKickScaleMs = 1414;  // makes Camera_Shake's fading part 0.003

// how much of its way back and to the side the walls leave the camera
float g_back = 1.0f;
float g_side = 1.0f;

void WF(uint32_t addr, float value) { W32(addr, std::bit_cast<uint32_t>(value)); }

bool CanAim(uint32_t player) {
    bool gun = R32(player + XDK_Human_FootActions) & kGunReady;
    bool sprinting = R8(player + XDK_Human_SprintFlags) & kSprinting;
    return sr::Get().fine_aim && gun && !sprinting;
}

bool Pressed(PPCContext& ctx) { return CallGuest(ctx, SYM_Input_JustPressed, {kShoulderAction}) & 0xFF; }

// trades the aim assist's numbers for Saints Row 2's fine aim ones and back
void TuneAimAssist(bool fine) {
    constexpr uint32_t kCount = std::size(kAimTuning);
    static float own[kCount];
    static float own_height;
    static bool tuned = false;
    if (!SYM_AimTuning || fine == tuned) return;
    tuned = fine;
    if (fine) {
        for (uint32_t i = 0; i < kCount; i++) own[i] = GF(SYM_AimTuning + i * 4);
        own_height = GF(SYM_AimTargetHeight);
    }
    const float* numbers = fine ? kAimTuning : own;
    for (uint32_t i = 0; i < kCount; i++) WF(SYM_AimTuning + i * 4, numbers[i]);
    WF(SYM_AimTargetHeight, fine ? kAimTargetHeight : own_height);
}

// the command does nothing unless the console says it is running one
void Toggle(PPCContext& ctx) {
    uint32_t running = R32(SYM_ConsoleRunning);
    W32(SYM_ConsoleRunning, 1);
    CallGuest(ctx, SYM_ShoulderCamera_Toggle, {});
    W32(SYM_ConsoleRunning, running);
    WF(SYM_CameraBlendTime, kBlendSeconds);
    WF(SYM_ShoulderPitchUp, kPitchUp);
    WF(SYM_ShoulderPitchDown, kPitchDown);
    TuneAimAssist(sr::FineAiming());
}

// the lift is an angle, so it shrinks as the view zooms in to keep the crosshair at its height on screen
void LiftAim(bool fine) {
    static float lift = kAimLift;
    float step = (kAimLift - kFineAimLift) / kBlendSeconds * GF(SYM_FrameTime);
    lift += std::clamp((fine ? kFineAimLift : kAimLift) - lift, -step, step);
    WF(SYM_AimLift, lift);
}

// moves the camera along one of its rows as far as the walls allow: in at once, back out slowly
void Move(PPCContext& ctx, uint32_t camera, uint32_t row, float distance, float& share) {
    static const uint32_t end = mem::AllocSystem(12);
    float from[3], axis[3];
    for (uint32_t i = 0; i < 3; i++) {
        from[i] = GF(camera + i * 4);
        axis[i] = GF(SYM_Camera + row + i * 4);
        WF(end + i * 4, from[i] + axis[i] * distance);
    }
    CallGuest(ctx, SYM_Camera_Sweep, {end, camera, end, SYM_Camera_SweepFilter});
    float free = std::hypot(GF(end) - from[0], GF(end + 4) - from[1], GF(end + 8) - from[2]);
    share = std::min({1.0f, free / std::abs(distance), share + kRecover * GF(SYM_FrameTime)});
    for (uint32_t i = 0; i < 3; i++) WF(camera + i * 4, from[i] + axis[i] * distance * share);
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
    LiftAim(wanted);
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(ShoulderCamera_Place));

// the game's own spot is further back, goes through walls and has the player in the way
PPC_FUNC(GUEST(ShoulderCamera_Place)) {
    uint32_t camera = uint32_t(ctx.r[3]);
    uint32_t human = uint32_t(ctx.r[4]);
    uint32_t flags_at = SYM_Camera + XDK_Camera_ShoulderFlags;
    uint8_t flags = R8(flags_at);
    W8(flags_at, flags & ~kOffPivot);
    GUEST_ORIG(ShoulderCamera_Place)(ctx, base);
    W8(flags_at, flags);
    if (!(flags & kOffPivot)) return;

    float head = GF(camera + 4) - GF(human + kHumanHeight);
    float crouch = std::clamp((kStandingHead - head) / kCrouchDrop, 0.0f, 1.0f);
    bool wide = sr::GameAspect() > 1.5f;
    float side = wide ? std::lerp(kSide[0], kSide[1], crouch) : kSide43;
    Move(ctx, camera, kForward, -std::lerp(kBack[0], kBack[1], crouch), g_back);
    Move(ctx, camera, kRight, side, g_side);
    WF(SYM_Camera + XDK_Camera_FovTarget, kFov);
}

PPC_EXTERN_FUNC(GUEST_ORIG(Cutscene_Play));

// a cutscene hands the view back to whatever camera was up, so the shoulder one goes first
PPC_FUNC(GUEST(Cutscene_Play)) {
    if (sr::FineAiming()) Toggle(ctx);
    GUEST_ORIG(Cutscene_Play)(ctx, base);
}

void FineAimShot(PPCContext& ctx, uint8_t*) {
    if (uint32_t(ctx.r[22]) != R32(SYM_Player) || !sr::FineAiming()) return;
    ctx.f[1] = kKick;
    CallGuest(ctx, SYM_Camera_Shake, {0, kKickMs, kKickScaleMs});
}
