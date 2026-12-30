// Only the view leans out until he shoots. Then he takes the game's pose for shooting back along the car, which has his
// head where the view already is
#include "common/lean_out.h"

#include <numbers>

#include "common/head_view.h"
#include "kernel/kernel.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// human
constexpr uint32_t kState = 0x1FC;
constexpr uint32_t kSeat = 0x9C4;
// kSeat, all others have a window on their right
constexpr uint32_t kDriver = 0;
constexpr uint32_t kBackLeft = 2;
// kState, two of each kind
constexpr uint32_t kRiding[] = {10, 13};
constexpr uint32_t kDriving[] = {11, 14};
constexpr uint32_t kGettingIn = 9;
constexpr uint32_t kGettingOut = 12;
constexpr uint32_t kEntryStep = 0x9FC;  // of kGettingIn
constexpr uint32_t kAtDoor = 4;         // the first kEntryStep there
constexpr uint32_t kThroughDoor = 6;    // the first kEntryStep past the door
constexpr uint32_t kPullsOut[] = {7, 8};
constexpr uint32_t kShutsDoor = 13;

// anim states with the gun up: to the front first, then the other ways
constexpr uint32_t kDriveReady = 0x67;
constexpr uint32_t kDriveBack = 0x6A;
constexpr uint32_t kDriveReadyLast = 0x72;
constexpr uint32_t kRideReady = 0x73;
constexpr uint32_t kRideBack = 0x77;
constexpr uint32_t kRideLeftReady = 0x78;
constexpr uint32_t kRideLeftBack = 0x7C;

constexpr float kDegree = std::numbers::pi_v<float> / 180.0f;
constexpr float kOut = 110 * kDegree;
constexpr float kBackIn = 90 * kDegree;

bool g_leaning = false;

bool Drives(uint32_t state) { return state == kDriving[0] || state == kDriving[1]; }
bool Rides(uint32_t state) { return state == kRiding[0] || state == kRiding[1]; }

}  // namespace

namespace sr {

bool Settled(uint32_t player) {
    uint32_t state = R32(player + kState);
    return Drives(state) || Rides(state);
}

bool AtTheWheel(uint32_t player) { return Drives(R32(player + kState)); }

bool InsideCar(uint32_t player) {
    return Settled(player) || ShutsDoor(player) || R32(player + kState) == kGettingOut;
}

bool OutsideCar(uint32_t player) {
    uint32_t step = R32(player + kEntryStep);
    bool outside = step < kThroughDoor || step == kPullsOut[0] || step == kPullsOut[1];
    return R32(player + kState) == kGettingIn && outside;
}

bool GettingIn(uint32_t player) { return R32(player + kState) == kGettingIn && !OutsideCar(player); }

bool ShutsDoor(uint32_t player) {
    return R32(player + kState) == kGettingIn && R32(player + kEntryStep) >= kShutsDoor;
}

bool InTransit(uint32_t player) {
    bool walks = R32(player + kState) == kGettingIn && R32(player + kEntryStep) < kAtDoor;
    return R32(player + XDK_Human_Vehicle) && !Settled(player) && !walks;
}

float WindowSide(uint32_t player) {
    uint32_t seat = R32(player + kSeat);
    return Drives(R32(player + kState)) || seat == kDriver || seat == kBackLeft ? -1.0f : 1.0f;
}

float LeanSide(uint32_t player, float turned) {
    float side = WindowSide(player);
    g_leaning = Settled(player) && turned * side > (g_leaning ? kBackIn : kOut);
    return g_leaning ? side : 0.0f;
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(Human_PickPose));

// r5 the human, the game asks each frame while its gun is up
PPC_FUNC(GUEST(Human_PickPose)) {
    uint32_t human = uint32_t(ctx.r[5]);
    GUEST_ORIG(Human_PickPose)(ctx, base);
    if (!g_leaning || human != R32(SYM_Player) || !sr::ByHead()) return;
    uint32_t pose = uint32_t(ctx.r[3]);
    if (pose >= kDriveReady && pose <= kDriveReadyLast) ctx.r[3] = kDriveBack;
    if (pose >= kRideReady && pose <= kRideBack) ctx.r[3] = kRideBack;
    if (pose >= kRideLeftReady && pose <= kRideLeftBack) ctx.r[3] = kRideLeftBack;
}
