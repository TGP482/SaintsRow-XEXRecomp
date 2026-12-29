// FINE AIM: the shoulder camera is all still in the game, with its own zoom, strafing walk and tighter spread. Only
// the debug console's camera_first_mode starts it, so the unused "shoulder cam" button runs that command. Where the
// camera sits and how it moves is Saints Row 2's, from its camera_free.xtbl
#include "common/fine_aim.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iterator>
#include <numbers>
#include <utility>

#include "common/aspect.h"
#include "common/first_person.h"
#include "common/gun_view.h"
#include "common/mouse.h"
#include "common/settings.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr uint32_t kShoulderAction = 3;  // RS in schemes A and B, LB in C
constexpr uint32_t kShoulderCamera = 8;  // the camera's type, its first field
// XDK_Human_FootActions bits (82167690)
constexpr uint32_t kFree = 0x2;  // on foot, not knocked down, falling or sprinting
constexpr uint32_t kGunReady = 0x10;  // a gun without a scope
constexpr uint32_t kCanZoom = 0x20;  // one with a scope
constexpr uint8_t kSprinting = 4;  // XDK_Human_SprintFlags bit
constexpr uint8_t kOffPivot = 0x80;  // XDK_Camera_ShoulderFlags bit

constexpr uint32_t kHumanHeight = 0x18;  // the y of its feet
constexpr uint32_t kHumanState = 0x1FC;  // 0 while it just stands or moves
constexpr uint32_t kFalling = 4;  // a kHumanState
constexpr uint32_t kHumanAction = 0x2F4;  // the action it plays, -1 for none
constexpr uint32_t kItemGun = 0x10;  // the held item's gun
constexpr uint32_t kGunNextShot = 0x18;  // when it can fire again
constexpr uint32_t kGunType = 8;
constexpr uint32_t kTypeUse = 0x64;
constexpr uint32_t kThrown = 2;  // a kTypeUse
// actions from anim_actions.xtbl
constexpr uint32_t kStandShoulderFire = 0x9D;
constexpr uint32_t kWalkShoulderFire = 0x9E;
// Camera: the rows of the matrix it is turning to
constexpr uint32_t kRight = 0x74;
constexpr uint32_t kForward = 0x8C;

constexpr float kFov = 40.0f;
constexpr float kAimLift = 0.0605432354f;  // the game's own AimLift
constexpr float kFineAimLift = 0.0381955f;  // the same height on screen at kFov
constexpr float kBlendSeconds = 0.2f;
constexpr float kPitchUp = -1.309f;  // 75 degrees
constexpr float kPitchDown = 0.96f;  // 55 degrees

// metres off the head, standing then crouched
constexpr float kSide[] = {0.65f, 0.55f};
constexpr float kSide43 = 0.45f;
constexpr float kBack[] = {1.38f, 1.19f};
constexpr float kHead[] = {1.5f, 1.05f};  // over the feet
constexpr float kCrouchSeconds = 0.25f;

constexpr float kRecover = 0.74f;  // shares of the full distance a second, once a wall lets go

// the aim assist's numbers in AimTuning's order, from aim_assist.xtbl
constexpr float kAimTuning[] = {0.35f, 0.7f, 0.35f, kFineAimLift, 50.0f, 150.0f, 0.9f, 0.9f, 4.0f, 1.8f, 7.5f, 2.0f};
constexpr float kAimTargetHeight = 0.9f;

// the kick of a shot, 0.003 radians fading out, from camera_shake.xtbl
constexpr float kKick = 0.00015f;
constexpr uint32_t kKickMs = 200;
constexpr uint32_t kKickScaleMs = 1414;  // makes Camera_Shake's fading part 0.003

constexpr float kLongestStep = 1.0f;  // metres, any further is a teleport

// how much of its way back and to the side the walls leave the camera
float g_back = 1.0f;
float g_side = 1.0f;
float g_crouch = 0.0f;  // 0 standing, 1 crouched

void WF(uint32_t addr, float value) { W32(addr, std::bit_cast<uint32_t>(value)); }

bool GunReady(uint32_t player) { return R32(player + XDK_Human_FootActions) & kGunReady; }

// a throwable in first person has no sights, the view would only zoom in
bool NothingToAim(uint32_t player) {
    uint32_t held = R32(player + XDK_Human_HeldItem);
    uint32_t gun = held ? R32(held + kItemGun) : 0;
    uint32_t type = gun ? R32(gun + kGunType) : 0;
    return sr::FirstPerson() && type && R32(type + kTypeUse) == kThrown;
}

// with anything else in hand or nothing, so changing guns doesn't end it
bool CanAim(uint32_t player) {
    uint32_t actions = R32(player + XDK_Human_FootActions);
    uint32_t state = R32(player + kHumanState);
    bool free = (actions & kFree) && !(actions & kCanZoom) && !state;
    // the camera turns the player, which would keep it from ever reaching a car it walks to
    bool gun = GunReady(player) && (!state || state == kFalling);
    bool sprinting = R8(player + XDK_Human_SprintFlags) & kSprinting;
    return (sr::Get().fine_aim || sr::FirstPerson()) && (gun || free) && !sprinting && !NothingToAim(player);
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

// when the gun in hand can fire again, -1 once it can
uint32_t NextShot(uint32_t player) {
    uint32_t held = R32(player + XDK_Human_HeldItem);
    uint32_t gun = held ? R32(held + kItemGun) : 0;
    return gun ? R32(gun + kGunNextShot) : 0xFFFFFFFF;
}

// down once the gun could fire again, so it stays up while the trigger is held
void LowerGun(uint32_t player) { W32(player + XDK_Human_GunTimer, NextShot(player)); }

// the shoulder fire animations are the sniper rifle's 1.8 s one, and the game takes no inventory, vehicle, sprint or
// jump until one ends
void EndShoulderFire(PPCContext& ctx, uint32_t player) {
    uint32_t action = R32(player + kHumanAction);
    if (action != kStandShoulderFire && action != kWalkShoulderFire) return;
    if (int32_t(NextShot(player)) >= 0) return;
    ctx.f[1] = kBlendSeconds;
    CallGuest(ctx, SYM_Human_StopAction, {player, 0});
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

bool FineAimGuns() { return Get().fine_aim || FirstPerson(); }

void UpdateFineAim(PPCContext& ctx) {
    uint32_t player = R32(SYM_Player);
    if (!player || int32_t(R32(SYM_PauseDepth)) > 0) return;
    EndShoulderFire(ctx, player);
    bool aiming = FineAiming();
    // loading a game resets the camera but leaves the flag set
    bool lost = aiming && R32(SYM_Camera) != kShoulderCamera;
    bool wanted = !lost && CanAim(player) && aiming != Pressed(ctx);
    if (wanted != aiming) Toggle(ctx);
    if (wanted && GunReady(player)) CallGuest(ctx, SYM_Human_RaiseGun, {player, 1, 0});
    if (aiming && !wanted) LowerGun(player);
}

void LiftAim() {
    static bool zoomed = false;
    float fov = GF(SYM_Camera + XDK_Camera_Fov);
    if (FineAiming()) zoomed = true;
    else if (fov >= kNormalFov || Zoomed()) zoomed = false;
    constexpr float kHalf = std::numbers::pi_v<float> / 360.0f;
    float scale = zoomed ? std::tan(fov * kHalf) / std::tan(kNormalFov * kHalf) : 1.0f;
    // through the player's own eyes the crosshair is in the middle
    WF(SYM_AimLift, FirstPerson() ? 0.0f : std::atan(std::tan(kAimLift) * scale));
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(ShoulderCamera_Place));

// the game's own spot is further back, goes through walls and has the player in the way
PPC_FUNC(GUEST(ShoulderCamera_Place)) {
    uint32_t camera = uint32_t(ctx.r[3]);
    uint32_t human = uint32_t(ctx.r[4]);
    uint32_t flags_at = SYM_Camera + XDK_Camera_ShoulderFlags;
    uint8_t flags = R8(flags_at);
    if (sr::PlaceFirstPerson(ctx, camera, human)) {
        if (flags & kOffPivot) WF(SYM_Camera + XDK_Camera_FovTarget, sr::AimedFov(human));
        return;
    }
    W8(flags_at, flags & ~kOffPivot);
    GUEST_ORIG(ShoulderCamera_Place)(ctx, base);
    W8(flags_at, flags);
    if (!(flags & kOffPivot)) return;

    // at a set height, as the game's follows the head bone and bobs with it while crouched
    float step = GF(SYM_FrameTime) / kCrouchSeconds;
    bool crouched = R32(human + XDK_Human_PoseFlags) & uint32_t(XDK_Human_Crouched);
    g_crouch = std::clamp(g_crouch + (crouched ? step : -step), 0.0f, 1.0f);
    WF(camera + 4, GF(human + kHumanHeight) + std::lerp(kHead[0], kHead[1], g_crouch));
    bool wide = sr::GameAspect() > 1.5f;
    float side = wide ? std::lerp(kSide[0], kSide[1], g_crouch) : kSide43;
    Move(ctx, camera, kForward, -std::lerp(kBack[0], kBack[1], g_crouch), g_back);
    Move(ctx, camera, kRight, side, g_side);
    WF(SYM_Camera + XDK_Camera_FovTarget, kFov);
}

PPC_EXTERN_FUNC(GUEST_ORIG(Cutscene_Play));

// a cutscene hands the view back to whatever camera was up, so the shoulder one goes first
PPC_FUNC(GUEST(Cutscene_Play)) {
    if (sr::FineAiming()) Toggle(ctx);
    GUEST_ORIG(Cutscene_Play)(ctx, base);
}

// Havok only moves the player every 1/60 s, which shook the view at higher frame rates
void FineAimStep(PPCContext& ctx, uint8_t*) {
    static float from[3], to[3];
    static float stepped = 0.0f;
    if (uint32_t(ctx.r[31]) != R32(SYM_Player)) return;
    uint32_t place = uint32_t(ctx.r[30]);
    CallGuest(ctx, SYM_Havok_FrameTime, {});
    if (ctx.f[1] > 0) {
        stepped = float(ctx.f[1]);
        for (uint32_t i = 0; i < 3; i++) from[i] = std::exchange(to[i], GF(place + i * 4));
    }
    if ((!sr::FineAiming() && !sr::FirstPerson()) || stepped <= 0) return;
    float moved = std::hypot(to[0] - from[0], to[1] - from[1], to[2] - from[2]);
    if (moved > kLongestStep) return;
    float share = std::clamp(1.0f - (GF(SYM_HavokStep) - GF(SYM_HavokLeft)) / stepped, 0.0f, 1.0f);
    for (uint32_t i = 0; i < 3; i++) WF(place + i * 4, std::lerp(from[i], to[i], share));
}

void FineAimShot(PPCContext& ctx, uint8_t*) {
    if (uint32_t(ctx.r[22]) != R32(SYM_Player)) return;
    sr::KickGun();
    if (!sr::FineAiming()) return;
    ctx.f[1] = kKick;
    CallGuest(ctx, SYM_Camera_Shake, {0, kKickMs, kKickScaleMs});
}
