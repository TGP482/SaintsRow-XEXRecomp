// FIRST PERSON: long guns are carried as the game's own idle has them and short ones upright, and they go to the
// game's firing pose to shoot. Fine aim brings the sights to the eye, short guns still on their side. Reloads and the
// like play as they are, brought up the same way
#include "common/gun_view.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>
#include <random>

#include "common/fine_aim.h"
#include "kernel/kernel.h"

using namespace kernel;

namespace sr {
namespace {

// human
constexpr uint32_t kFeet = 0x14;
constexpr uint32_t kState = 0x1FC;
constexpr uint32_t kStanding = 0;  // kStates
constexpr uint32_t kJumping = 2;
constexpr uint32_t kFalling = 4;
constexpr uint32_t kGait = 0x200;
constexpr uint32_t kSprint = 3;           // a kGait
constexpr uint32_t kAction = 0x2F4;       // the one it plays, -1 for none
constexpr uint32_t kStandFire = 0x440;    // its own stand fire action
constexpr uint32_t kGuns = 0x30;          // XDK_Human_FootActions bits
constexpr uint32_t kRaised = 0x80000000;  // an XDK_Human_PoseFlags bit, up to shoot
constexpr uint32_t kFirstFire = 0x7E;     // actions
constexpr uint32_t kLastFire = 0x9E;
// first and last of the ones that leave the hands alone: jumps, falls and shuffles, crouching, turns, stops, the gun
// going up and down, stops from a pose
constexpr uint32_t kLegActions[][2] = {{0x20, 0x3F},   {0x74, 0x75},   {0x122, 0x127},
                                       {0x14C, 0x150}, {0x21F, 0x226}, {0x22F, 0x230}};
constexpr uint32_t kLastIdle = 8;
constexpr uint32_t kFirstMelee = 0xAE;
constexpr uint32_t kLastMelee = 0xB1;
constexpr uint32_t kFirstReload = 0xA4;
constexpr uint32_t kLastReload = 0xA8;
// the held item, its gun and that one's type
constexpr uint32_t kItemType = 8;  // 0 for bare hands
constexpr uint32_t kItemGun = 0x10;
constexpr uint32_t kGunType = 8;
constexpr uint32_t kGunLoaded = 0x10;  // rounds
constexpr uint32_t kGunReload = 0x1C;  // when it is done, -1 while not reloading
constexpr uint32_t kTypeClass = 0x14;  // pistol, smg, rifle, shotgun, launcher
constexpr uint32_t kTypeUse = 0x64;    // below 2 shoots, then thrown and melee
constexpr uint32_t kTypeRefire = 0x7A;  // u16 ms between shots

constexpr float kInch = 0.0254f;
constexpr float kDegree = std::numbers::pi_v<float> / 180.0f;
constexpr float kTurn = 2.0f * std::numbers::pi_v<float>;

// how a gun is held: the grip off the eyes in metres, then its right, up and forward
constexpr Place kLongCarry = {{0.13f, -0.22f, 0.38f},
                              {{0.59f, 0.63f, 0.5f}, {-0.54f, 0.77f, -0.34f}, {-0.6f, -0.07f, 0.8f}}};
constexpr Place kLongFire = {{0.12f, -0.2f, 0.38f},
                              {{0.96f, 0.27f, 0.01f}, {-0.27f, 0.96f, -0.01f}, {-0.01f, 0, 1}}};
// across his mouth like his walk has them (gml1_ps_walk), only further from the eyes. SMGs are longer and go more to
// the side
constexpr Place kShortCarry = {{0.18f, -0.18f, 0.42f},
                              {{0.85f, 0.5f, 0.19f}, {-0.15f, 0.57f, -0.81f}, {-0.51f, 0.65f, 0.56f}}};
constexpr Place kSmgCarry = {{0.23f, -0.2f, 0.43f},
                              {{0.84f, 0.5f, 0.19f}, {-0.2f, 0.62f, -0.76f}, {-0.5f, 0.6f, 0.62f}}};
constexpr Place kShortFire = {{0.15f, -0.12f, 0.42f},
                              {{-0.04f, 1, 0.05f}, {-1, -0.04f, -0.02f}, {-0.01f, -0.05f, 1}}};
// from a seat a gun is closer, the arm that holds it isn't stretched out through the windscreen
constexpr Vec kCarShort = {0.15f, -0.11f, 0.36f};
constexpr Vec kCarLong = {0.13f, -0.17f, 0.34f};
constexpr Place kCarReload = {{0.07f, -0.16f, 0.36f},
                              {{0.94f, 0.0f, 0.34f}, {-0.14f, 0.91f, 0.4f}, {-0.31f, -0.42f, 0.85f}}};
// a long one stays level, only lower
constexpr Vec kCarLongReload = {0.09f, -0.21f, 0.38f};
constexpr float kCarUpSeconds = 0.25f;
constexpr float kCarDownSeconds = 0.4f;
constexpr Vec kCarLowered = {0, -0.32f, -0.08f};
constexpr float kCarLag = 0.35f;  // degrees behind a turn of the view, for each a 60th of a second
// a sprint swings between two of these, a step to each. A fist goes by its wrist, thumb up and along the forearm
struct Swing {
    Place back, front;
};
constexpr Swing kFist = {{{0.31f, -0.29f, 0.42f},
                          {{0.99f, 0.1f, 0.13f}, {-0.09f, 0.99f, -0.07f}, {-0.14f, 0.06f, 0.99f}}},
                         {{0.25f, -0.07f, 0.52f},
                          {{0.89f, 0.18f, 0.42f}, {0.18f, 0.71f, -0.68f}, {-0.42f, 0.68f, 0.6f}}}};
constexpr Swing kLongRun = {{{0.18f, -0.27f, 0.38f},
                             {{0.8f, 0.32f, 0.5f}, {-0.25f, 0.95f, -0.21f}, {-0.54f, 0.05f, 0.84f}}},
                            {{0.13f, -0.23f, 0.4f},
                             {{0.76f, 0.34f, 0.56f}, {-0.19f, 0.93f, -0.31f}, {-0.63f, 0.13f, 0.77f}}}};
// what keeps a sprint loose: how far a hand swings out on its way, the lift of a step, how late the wrist turns and
// how much one stride differs from the next. A long gun rolls and nods with the steps as well
constexpr float kArc = 0.035f;    // metres
constexpr float kLift = 0.012f;
constexpr float kLongLift = 0.018f;
constexpr float kDrive = 0.3f;    // radians of the swing, up quicker than down
constexpr float kLate = 0.5f;
constexpr float kUneven = 0.08f;  // of the swing
constexpr float kTwist = 8.0f;    // degrees
constexpr float kLongTurn = 3.0f;
constexpr float kLongNod = 2.5f;
constexpr float kLongRoll = 4.0f;
constexpr float kStrides = 8.0f;  // until they repeat
constexpr float kSprintSeconds = 0.3f;
constexpr float kSprintOutSeconds = 0.5f;
constexpr float kFistPace = 1.5f;  // swings to a pair of steps
// a reload keeps the grip here, near the middle of the view, as if his chest was turned this far left.
// Steps swing his real one
constexpr Vec kShortReload = {0.06f, -0.13f, 0.5f};
constexpr Vec kLongReload = {0.05f, -0.15f, 0.45f};
constexpr float kReloadTurn = 32.0f;
constexpr float kReloadSeconds = 0.5f;
constexpr int32_t kReloadEnd = 250;  // ms before it is done that the gun starts back
// the game's idles swing the whole body. Here he turns the gun about its barrel to look at one side, then the other
constexpr float kLookSeconds = 3.4f;
constexpr Vec kLook = {-0.05f, 0.045f, 0.02f};  // metres it comes up for that
constexpr float kLookRoll = 45.0f;  // degrees, two thirds of it shows
constexpr float kLookTurn = 14.0f;
constexpr float kLookedSeconds = 0.4f;  // back when he does something else
// In the game's melee his whole body spins, which seen from the eyes would spin the gun. Here it is one blow: back, out
// a little before the game's lands (0.3 s) and through. Down with a short gun, across with a long one
struct Blow {
    float at;  // seconds into it
    Place pose;
};
constexpr uint32_t kBlows = 3;
constexpr Blow kWhip[kBlows] = {
    {0.09f, {{0.22f, -0.03f, 0.36f}, {{0.99f, 0.13f, -0.01f}, {-0.05f, 0.3f, -0.95f}, {-0.12f, 0.94f, 0.3f}}}},
    {0.2f, {{-0.02f, -0.1f, 0.58f}, {{0.93f, 0.19f, 0.32f}, {-0.11f, 0.96f, -0.25f}, {-0.35f, 0.2f, 0.91f}}}},
    {0.29f, {{-0.1f, -0.22f, 0.52f}, {{0.73f, 0.2f, 0.65f}, {-0.28f, 0.96f, 0.02f}, {-0.62f, -0.2f, 0.76f}}}},
};
constexpr Blow kButt[kBlows] = {
    {0.09f, {{0.2f, -0.2f, 0.3f}, {{0.56f, 0.64f, 0.53f}, {-0.22f, 0.73f, -0.65f}, {-0.8f, 0.25f, 0.55f}}}},
    {0.2f, {{-0.08f, -0.1f, 0.56f}, {{0.06f, 0.71f, 0.7f}, {0.34f, 0.65f, -0.68f}, {-0.94f, 0.28f, -0.2f}}}},
    {0.29f, {{-0.04f, -0.13f, 0.52f}, {{0.19f, 0.69f, 0.7f}, {0.19f, 0.68f, -0.71f}, {-0.96f, 0.27f, 0}}}},
};
constexpr float kBlowSeconds = 0.1f;  // into it, then back
constexpr float kBackSeconds = 0.4f;
constexpr float kWorkSeconds = 0.12f;
constexpr float kWorkedSeconds = 0.3f;
constexpr float kWorkMoves = 0.4f;  // of the way it moves the gun, all of how it turns it
constexpr float kAimWork = 0.4f;  // of both, down the sights
// a launcher turns less and goes lower for its new rocket, or the back of the tube gets into the near plane
constexpr float kLoadTurn = 0.6f;
constexpr Vec kLoadShift = {0.02f, -0.03f, 0};
// brings the game's other poses up into view
constexpr Vec kLongShift = {-0.09f, 0.14f, 0.37f};
constexpr Vec kShortShift = {-0.12f, -0.08f, 0.2f};

// by class: how far a shot pushes the gun back and up in metres, the degrees it tips up and at most turns and rolls,
// then how quick that is in radians a second. Heavy ones take longer
struct Kick {
    float back, up, tip, turn, roll, snap;
};
constexpr Kick kKicks[] = {
    {0.05f, 0.012f, 11, 2, 4, 26},
    {0.032f, 0.004f, 3, 1.5f, 2.5f, 42},
    {0.045f, 0.006f, 3.8f, 1.5f, 3, 36},
    {0.04f, 0, 5, 0, 0, 0},  // no snap, it jumps back and fades
    {0.08f, 0.015f, 7, 2, 3, 17},
};
constexpr Kick kSniperKick = {0.085f, 0.018f, 11, 2.5f, 4, 21};
constexpr float kKickFade = 12.0f;  // shares a second
constexpr float kPush = 1.5f;     // how much quicker it goes back than its muzzle climbs
constexpr float kPunch = 1.92f;   // the speed that takes a spring just as far as kKicks says
constexpr float kSettle = 0.55f;  // it dips past where it was once
// how far shots are from each other: how hard they are, how much of that goes up, how quick they are. Much harder ones
// would bring the sights of a long gun into the near plane
constexpr float kUnevenShot = 0.35f;
constexpr float kUnevenClimb = 0.3f;
constexpr float kUnevenSnap = 0.25f;
constexpr float kAside = 1.3f;    // of a kKicks turn and roll
constexpr float kStray = 0.7f;    // of the way the last shot turned that this one keeps, so a burst wanders
constexpr uint32_t kSmg = 1;  // it and pistols are the short ones
constexpr uint32_t kRifle = 2;
constexpr uint32_t kLauncher = 4;
constexpr uint32_t kSlowFire = 1000;  // ms, a sniper rifle
// when the game has him pump a shotgun, seconds after the shot
constexpr float kPumps[] = {0.36f, 0.64f};
constexpr float kZooms[] = {55, 50, 46, 50, 50};  // degrees at 4:3 down the sights, of the game's 60
constexpr float kOtherZoom = 50.0f;

constexpr float kLongestFrame = 0.1f;
constexpr float kFastest = 12.0f;  // metres a second, any more is a teleport
constexpr float kJog = 4.5f;  // the game's speeds, metres a second
constexpr float kSprintSpeed = 10.6f;
constexpr float kCrouchWalk = 1.9f;
// the bob at a metre a second: standing, crouched, then sprinting to the side and up
constexpr float kBob = 0.007f;
constexpr float kCrouchBob = 0.0075f;
constexpr float kSprintBob[] = {0.02f, 0.014f};
constexpr float kFastestBob = 4.83f;
constexpr float kFastestSprintBob = 7.24f;
// curbs and stairs
constexpr float kStepSpeed = 4.0f;  // metres a second up or down, steeper than any slope
constexpr float kMostStep = 0.4f;
constexpr float kStepSeconds = 0.1f;

constexpr float kHoldSeconds = 0.35f;
constexpr float kFireSeconds = 0.06f;  // to the firing pose
constexpr float kCarrySeconds = 0.45f;  // and back
constexpr float kLinger = 20.0f;       // seconds it stays up past a shot
constexpr float kSnapSeconds = 1.0f;   // and is quick to follow
constexpr uint32_t kAwayMs = 200;
constexpr float kRaiseSeconds = 0.4f;
// the gun's weight: it trails its pose and swings past it a little
constexpr float kStiffness = 26.0f;  // radians a second
constexpr float kFireStiffness = 65.0f;  // snaps up to shoot
constexpr float kDamping = 0.6f;
constexpr float kSpringStep = 0.004f;  // seconds
constexpr Vec kLowered = {0, -0.25f, -0.05f};
constexpr float kLoweredTip = -40.0f;  // degrees
// by class: metres the gun goes on the move and crouched, then the degrees it wanders
struct Carriage {
    Vec moving, crouched;
    float idle;
};
constexpr Carriage kCarriages[] = {
    {{0.025f, -0.025f, 0}, {0.03f, -0.025f, -0.02f}, 0.9f},
    {{0, -0.025f, 0}, {0.02f, -0.005f, -0.025f}, 0.9f},
    {{0, -0.025f, 0}, {0.02f, -0.025f, -0.025f}, 1.1f},
    {{0, -0.043f, 0}, {0.02f, -0.005f, -0.003f}, 1.0f},
    {{0, -0.025f, 0}, {0.02f, -0.025f, -0.025f}, 0.8f},
};
constexpr float kBreath = 0.004f;  // metres it goes up and down with that
constexpr float kGunBob = 0.35f;  // degrees for an inch of the eyes' bob
constexpr float kTouchdown = 0.035f;  // seconds without falling any further
constexpr float kShortestFall = 0.05f;
// a jump: the gun sinks going up, floats going down and swings to rest once he lands
constexpr float kHeavy = 0.012f;    // metres for a metre a second
constexpr float kMostHeavy = 6.0f;  // metres a second
constexpr float kHeavyTilt = 35.0f;  // degrees a metre
constexpr float kLiftStiffness = 13.0f;
constexpr float kLiftDamping = 0.6f;
constexpr float kLeaveSeconds = 0.2f;  // for the steps to stop, then to start again
constexpr float kLandSeconds = 0.06f;
constexpr float kAirSwing = 0.4f;     // of a sprint's arm swing in the air
constexpr float kLostSeconds = 0.3f;  // the game takes the gun away for a moment around a jump
// down the sights
constexpr float kAimSeconds = 0.2f;  // the zoom's, in fine_aim.cpp
constexpr float kAimLift = 0.2f;  // of a jump's sink and float at the hip
// by class: degrees the gun wanders and how fast, the turn it follows at most (degrees a 60th of a second), inches it
// slides against a degree of it, then its share of the steps
struct AimSway {
    float idle, pace, turn, side, up, bob;
};
constexpr AimSway kAimSways[] = {
    {0.28f, 1.0f, 6, 0.16f, 0.25f, 0.25f}, {0.3f, 0.9f, 4, 0.2f, 0.2f, 0.25f}, {0.35f, 0.8f, 2, 0.14f, 0.25f, 0.45f},
    {0.3f, 0.8f, 5, 0.1f, 0.2f, 0.45f},    {0.35f, 0.8f, 2, 0.14f, 0.25f, 0.45f},
};
constexpr float kAimTurn = 0.1f;  // degrees it turns ahead for a degree
constexpr float kAimLowered = 0.3f;  // of kLoweredTip
constexpr float kAimKick = 0.45f;  // of how far a shot tips the gun
constexpr float kAimPush = 0.7f;  // and pushes it back
constexpr float kAimJump = 0.3f;  // the same as kAimKick for a shotgun
constexpr Vec kUpright[] = {{1, 0, 0}, {0, 1, 0}};  // its right and up
constexpr Vec kSideways[] = {{0, 1, 0}, {-1, 0, 0}};

// eased a step towards b, rate shares a second
void Ease(float& a, float b, float rate, float seconds) { a += (b - a) * std::min(1.0f, rate * seconds); }

void Ease(Vec& a, Vec b, float rate, float seconds) { a = Mix(a, b, std::min(1.0f, rate * seconds)); }

// swings past to and settles on it
template <typename T>
void Spring(T& at, T& speed, T to, float stiffness, float damping, float seconds) {
    int steps = int(std::ceil(seconds / kSpringStep));
    float step = seconds / steps;
    for (int i = 0; i < steps; i++) {
        speed = speed + ((to - at) * stiffness - speed * (2 * damping)) * (stiffness * step);
        at = at + speed * step;
    }
}

// 0 to 1 and back. Starts and lands softly and keeps its speed when it is turned around halfway
struct Share {
    float at = 0.0f, speed = 0.0f;

    void Go(float to, float seconds, float whole) {
        float pull = 4.74f / whole;  // 95% there in whole seconds
        float off = at - to;
        float carried = (speed + pull * off) * seconds;
        float left = std::exp(-pull * seconds);
        speed = (speed - pull * carried) * left;
        at = to + (off + carried) * left;
        if (std::abs(at - to) < 0.001f && std::abs(speed) < 0.01f) *this = {to, 0};
    }
};

bool Crouched(uint32_t player) { return R32(player + XDK_Human_PoseFlags) & uint32_t(XDK_Human_Crouched); }

float FrameSeconds() { return std::min(GF(SYM_FrameTime), kLongestFrame); }

// steps, one turn of the phase to a pair
float g_speed = 0.0f;
float g_phase = 0.0f;
float g_fists = 0.0f;  // the same for fists and short guns in a sprint
float g_dip = 0.0f;  // metres a landing has the eyes down
float g_step = 0.0f;  // metres they are behind the feet on a step
Share g_sprint;
Share g_car;
float g_car_both = 0.0f;
bool g_airborne = false;  // off the ground, by the feet
Share g_air;

float SideBob(float phase, float size) { return std::sin(phase) * size; }
float UpBob(float phase, float size) {
    return (std::sin(2 * phase) + 0.2f * std::sin(4 * phase + kTurn / 4)) * 0.75f * size;
}

bool InAir(uint32_t player) {
    uint32_t state = R32(player + kState);
    return state == kJumping || state == kFalling;
}

struct Bob {
    float side, up;
};

Bob BobSize(bool crouched) {
    float share = GunSprint();
    float speed = std::min(g_speed, std::lerp(kFastestBob, kFastestSprintBob, share));
    float slow = crouched ? kCrouchBob : kBob;
    return {speed * std::lerp(slow, kSprintBob[0], share), speed * std::lerp(slow, kSprintBob[1], share)};
}

void Step(uint32_t player, float seconds) {
    static Vec last{};
    Vec feet = ReadVec(player + kFeet);
    float speed = std::hypot(feet.x - last.x, feet.z - last.z) / seconds;
    last = feet;
    if (speed > kFastest) speed = 0;
    // the steps die away after a stop and hold still in the air
    Ease(g_speed, speed, speed < g_speed ? 5.0f : 10.0f, seconds);
    // a sprint keeps its pose through a jump
    static bool sprinting = false;
    bool running = R32(player + kState) == kStanding || InAir(player);
    if (!g_airborne) sprinting = running && R32(player + kGait) == kSprint;
    g_sprint.Go(sprinting ? 1.0f : 0.0f, seconds, sprinting ? kSprintSeconds : kSprintOutSeconds);

    // pairs of steps a second at full speed
    float pairs = Crouched(player) ? 0.98f * g_speed / kCrouchWalk : 1.31f * std::min(g_speed / kJog, 1.0f);
    pairs = std::lerp(pairs, 1.41f * g_speed / kSprintSpeed, GunSprint());
    g_air.Go(g_airborne ? 1.0f : 0.0f, seconds, g_airborne ? kLeaveSeconds : kLandSeconds);
    g_phase = std::fmod(g_phase + kTurn * pairs * (1 - g_air.at) * seconds, kTurn);
    float swings = pairs * kFistPace * std::lerp(1.0f, kAirSwing, g_air.at);
    g_fists = std::fmod(g_fists + kTurn * swings * seconds, kTurn * kStrides);
}

// down in 0.15 s and back in 0.3, further the longer the fall. It starts as the feet touch down, the game only calls it
// landed a little later
void Land(uint32_t player, float seconds) {
    static float top = 0.0f;
    static float depth = 0.0f;
    static float since = 1.0f;
    static float lowest = 0.0f;
    static float still = 0.0f;
    static bool touched = false;
    float height = GF(player + kFeet + 4);
    bool in_air = InAir(player);
    if (!in_air) touched = false;
    if (in_air && !touched) {
        if (!g_airborne || height > top) top = lowest = height;
        still = height < lowest - 0.001f ? 0.0f : still + seconds;
        lowest = std::min(lowest, height);
        touched = top - height > kShortestFall && still > kTouchdown;
        in_air = !touched;
    } else {
        in_air = false;
    }
    if (!in_air && g_airborne) {
        float inches = (top - height) / kInch;
        depth = inches < 12 ? 0.0f : std::min((inches - 12) / 26 * 4 + 4, 24.0f) * kInch;
        since = 0.0f;
    }
    g_airborne = in_air;
    since += seconds;
    float share = since < 0.15f ? since / 0.15f : std::max(0.0f, 1 - (since - 0.15f) / 0.3f);
    g_dip = depth * share;
}

// metres a jump and the landing move the gun up
float Lift(uint32_t player, float seconds) {
    static float last = 0.0f, rise = 0.0f;
    static float at = 0.0f, speed = 0.0f;
    float height = GF(player + kFeet + 4);
    float now = g_airborne ? std::clamp((height - last) / seconds, -kMostHeavy, kMostHeavy) : 0.0f;
    last = height;
    Ease(rise, now, 15.0f, seconds);
    float to = -kHeavy * rise - 0.25f * g_dip;
    Spring(at, speed, to, kLiftStiffness, kLiftDamping, seconds);
    return at;
}

// the eyes go up a step a little after the feet
void TakeStep(uint32_t player, float seconds) {
    static float last = 0.0f;
    static float speed = 0.0f;
    float height = GF(player + kFeet + 4);
    float rise = height - last;
    last = height;
    if (R32(player + kState) == kStanding && std::abs(rise) > kStepSpeed * seconds && std::abs(rise) < kMostStep) {
        g_step = std::clamp(g_step - rise, -kMostStep, kMostStep);
        speed = std::abs(g_step) / kStepSeconds;
    }
    g_step -= std::clamp(g_step, -speed * seconds, speed * seconds);
}

// where the view turns, degrees a 60th of a second to the right and up
struct ViewTurn {
    float yaw, pitch;
};

ViewTurn TurnView(float seconds) {
    static float last_yaw = 0.0f;
    static float last_pitch = 0.0f;
    Vec ahead = ReadVec(SYM_FrameCamera + 0xC + 24);
    float yaw = std::atan2(ahead.x, ahead.z);
    float pitch = std::asin(std::clamp(ahead.y, -1.0f, 1.0f));
    float scale = 1.0f / (kDegree * 60.0f * seconds);
    ViewTurn turn = {std::remainder(yaw - last_yaw, kTurn) * scale, (pitch - last_pitch) * scale};
    last_yaw = yaw;
    last_pitch = pitch;
    return turn;
}

// the gun trails the view as it turns
struct Trail {
    float yaw = 0, pitch = 0;  // degrees
    float right = 0, up = 0;   // metres

    // share of the turn it takes, inches it slides back for a degree, shares a second
    void Follow(ViewTurn turn, float most, float share, float side, float rise, float rate, float seconds) {
        float turned = std::clamp(turn.yaw, -most, most);
        float tipped = std::clamp(turn.pitch, -most, most);
        Ease(yaw, share * turned, rate, seconds);
        Ease(pitch, share * tipped, rate, seconds);
        Ease(right, -side * kInch * turned, rate, seconds);
        Ease(up, -rise * kInch * tipped, rate, seconds);
    }
};

Place g_sway;
Share g_held;
Share g_reload;
Share g_look;  // an idle
Share g_melee;
Share g_work;  // a bolt, a new rocket
float g_pumped = 0.0f;  // 0 to 1 with the pump back
float g_aim_time = 0.0f;  // the way to the sights, 0 to 1
float g_aimed = 0.0f;     // the same along the zoom's curve
Sights g_sights;
bool g_bare = false;
Share g_firing;
// shares of what kKicks has
Kick g_kick = kKicks[0];
float g_quick = 1.0f;  // times its snap
float g_push = 0.0f, g_push_speed = 0.0f;
Vec g_climb{}, g_climb_speed{};  // up, turned and rolled
uint32_t g_settled_ms = 0;
float g_since_shot = kLinger;

bool Firing(uint32_t player) {
    uint32_t action = R32(player + kAction);
    return (action >= kFirstFire && action <= kLastFire) || action == R32(player + kStandFire);
}

// eases in and out as the game's camera does (82111E00), so the sights get there with the zoom
void Aim(float to, float seconds) {
    float step = seconds / kAimSeconds;
    g_aim_time += std::clamp(to - g_aim_time, -step, step);
    float left = 1 - g_aim_time;
    g_aimed = g_aim_time < 0.5f ? 2 * g_aim_time * g_aim_time : 1 - 2 * left * left;
}

bool Idles(uint32_t action) { return action <= kLastIdle; }

bool Melees(uint32_t action) { return action >= kFirstMelee && action <= kLastMelee; }

// the world stands still, and the gun with it
bool Paused() { return int32_t(R32(SYM_PauseDepth)) > 0; }

bool HandsBusy(uint32_t player) {
    uint32_t action = R32(player + kAction);
    if (int32_t(action) < 0 || Firing(player) || InAir(player)) return false;
    if (action >= kFirstReload && action <= kLastReload) return false;  // has its own place
    if (Idles(action) || Melees(action)) return false;  // so do these
    return std::none_of(std::begin(kLegActions), std::end(kLegActions),
                        [&](const auto& legs) { return action >= legs[0] && action <= legs[1]; });
}

bool Reloading(uint32_t gun) {
    int32_t done = int32_t(R32(gun + kGunReload));
    return done >= 0 && done - int32_t(R32(SYM_TimerMs)) > kReloadEnd;
}

// how the gun moves about the eyes, on top of where it is held
Place Sway(uint32_t player, uint32_t kind, float seconds) {
    const Carriage& carriage = kCarriages[std::min<size_t>(kind, std::size(kCarriages) - 1)];
    const AimSway& aim = kAimSways[std::min<size_t>(kind, std::size(kAimSways) - 1)];
    static Trail trail, aimed_trail;
    static float moving = 0.0f;
    static float crouch = 0.0f;
    static float time = 0.0f;
    static float aim_time = 0.0f;
    bool crouched = Crouched(player);
    ViewTurn turn = TurnView(seconds);
    trail.Follow(turn, 20, -1, 0.3f, 0.1f, 4, seconds);
    aimed_trail.Follow(turn, aim.turn, kAimTurn, aim.side, aim.up, 6, seconds);
    Ease(moving, std::min(g_speed / (crouched ? kCrouchWalk : kJog), 1.0f), 6.0f, seconds);
    Ease(crouch, crouched ? 1.0f : 0.0f, 6.0f, seconds);
    constexpr float kWander = 20.0f * std::numbers::pi_v<float>;  // all three sines are back at 0
    time = std::fmod(time + seconds, kWander);
    aim_time = std::fmod(aim_time + aim.pace * seconds, kWander);

    float calm = std::lerp(1.0f, 0.8f, crouch);
    float idle = carriage.idle * calm;
    Bob bob = BobSize(crouched);
    float side = bob.side / kInch * kGunBob;
    float up = bob.up / kInch * kGunBob;
    float phase = g_phase + kTurn / 8;
    float lift = Lift(player, seconds);
    float yaw = trail.yaw + idle * std::sin(0.7f * time) + SideBob(phase, side);
    float pitch = trail.pitch + idle * std::sin(time) + UpBob(phase, up) + lift * kHeavyTilt;
    float roll = idle * std::sin(0.5f * time) + std::min(0.0f, SideBob(phase - 0.471f, 1.5f * side));
    Place hip = TurnedBy(yaw * kDegree, pitch * kDegree, roll * kDegree);
    hip.at = carriage.moving * moving + carriage.crouched * crouch;
    hip.at = hip.at + Vec{trail.right, trail.up + lift + kBreath * calm * std::sin(time), 0};

    idle = aim.idle * calm;
    lift *= kAimLift;
    yaw = aimed_trail.yaw + idle * std::sin(0.7f * aim_time) + SideBob(phase, side * aim.bob);
    pitch = aimed_trail.pitch + idle * std::sin(aim_time) + UpBob(phase, up * aim.bob) + lift * kHeavyTilt;
    roll = idle * std::sin(0.5f * aim_time);
    Place sights = TurnedBy(yaw * kDegree, pitch * kDegree, roll * kDegree);
    sights.at = {aimed_trail.right, aimed_trail.up + lift, 0};
    return Mix(hip, sights, GunAimed());
}

Place Swung(const Swing& swing, float phase) {
    return Mix(swing.back, swing.front, 0.5f + SideBob(phase, 0.5f));
}

// where a melee has it, up to its end and then there
Place Swing(const Blow (&blows)[kBlows], float seconds) {
    const Blow* to = std::find_if(blows + 1, blows + kBlows - 1, [&](const Blow& b) { return seconds < b.at; });
    const Blow& from = to[-1];
    float share = std::clamp((seconds - from.at) / (to->at - from.at), 0.0f, 1.0f);
    return Mix(from.pose, to->pose, share * share * (3 - 2 * share));
}

void Turn(Place& p, const Place& by) {
    for (Vec& row : p.row) row = Turned(by, row);
}

// the right one
Place SwungFist(float phase) {
    float stride = 1 + kUneven * std::sin(phase * 3 / kStrides);
    float swing = phase + kDrive * std::cos(phase);
    Place hand = Swung(kFist, swing - kLate);
    hand.at = Mix(kFist.back.at, kFist.front.at, 0.5f + 0.46f * stride * std::sin(swing));
    hand.at = hand.at + Vec{-kArc * std::cos(swing), -kLift * std::sin(2 * phase), 0};
    Turn(hand, TurnedBy(0, 0, kTwist * kDegree * std::cos(swing)));
    return hand;
}

Place SwungLongGun(float phase) {
    Place gun = Swung(kLongRun, phase - kLate);
    gun.at = Swung(kLongRun, phase).at + Vec{0, -kLongLift * std::sin(2 * phase), 0};
    Turn(gun, TurnedBy(kLongTurn * kDegree * std::sin(phase - kLate), kLongNod * kDegree * std::sin(2 * phase - kLate),
                       kLongRoll * kDegree * std::cos(phase)));
    return gun;
}

// where the gun is as it follows its pose
struct Weight {
    Place at;
    Vec speed[3]{};

    void Follow(const Place& pose, float stiffness, float seconds) {
        Spring(at.at, speed[0], pose.at, stiffness, kDamping, seconds);
        Spring(at.row[1], speed[1], pose.row[1], stiffness, kDamping, seconds);
        Spring(at.row[2], speed[2], pose.row[2], stiffness, kDamping, seconds);
        at.row[2] = Unit(at.row[2]);
        at.row[0] = Unit(Cross(at.row[1], at.row[2]));
        at.row[1] = Cross(at.row[2], at.row[0]);
    }
};

bool SlowFire(uint32_t type) { return R16(type + kTypeRefire) > kSlowFire; }

void SettleKick(uint32_t gun, uint32_t kind, float seconds) {
    static uint32_t last_gun = 0;
    static int32_t last_loaded = 0;
    int32_t loaded = gun ? int32_t(R32(gun + kGunLoaded)) : 0;
    if (kind == kLauncher && gun == last_gun && loaded < last_loaded) KickGun();  // only bullets are a FineAimShot
    last_gun = gun;
    last_loaded = loaded;
    g_settled_ms = R32(SYM_TimerMs);
    bool sniper = kind == kRifle && SlowFire(R32(gun + kGunType));
    if (kind < std::size(kKicks)) g_kick = sniper ? kSniperKick : kKicks[kind];
    if (!g_kick.snap) {
        Ease(g_push, 0, kKickFade, seconds);
        g_climb = {g_push, 0, 0};
        g_push_speed = 0;
        g_climb_speed = {};
        return;
    }
    float snap = g_kick.snap * g_quick;
    Spring(g_push, g_push_speed, 0.0f, snap * kPush, kSettle, seconds);
    Spring(g_climb, g_climb_speed, Vec{}, snap, kSettle, seconds);
}

// where a bolt or a new rocket has the gun, about its grip
Place Worked(const Place& off_ready, float share) {
    Place worked = Mix(Place{}, off_ready, g_work.at * share);
    worked.at = worked.at * kWorkMoves;
    return worked;
}

// the same for the shots
Place Kicked(float tips, float pushes) {
    Vec turned = Vec{g_climb.y * g_kick.turn, g_climb.x * g_kick.tip, g_climb.z * g_kick.roll} * (tips * kDegree);
    Place kicked = TurnedBy(turned.x, turned.y, turned.z);
    kicked.at = {g_climb.y * g_kick.up * tips, g_climb.x * g_kick.up * tips, -g_push * g_kick.back * pushes};
    return kicked;
}

}  // namespace

Vec SwayEyes(uint32_t player) {
    float seconds = FrameSeconds();
    if (seconds > 0) {
        Land(player, seconds);
        Step(player, seconds);
        TakeStep(player, seconds);
    }
    Bob bob = BobSize(Crouched(player));
    return {SideBob(g_phase, bob.side), UpBob(g_phase, bob.up) - g_dip + g_step, 0};
}

Place RunningHand(bool right) {
    Place hand = SwungFist(right ? g_fists + kTurn / 2 : g_fists);
    if (!right) {
        for (Vec* v : {&hand.at, &hand.row[1], &hand.row[2]}) v->x = -v->x;
        hand.row[0] = Cross(hand.row[1], hand.row[2]);
    }
    return g_sway * hand;
}

float GunHeld() { return g_held.at * (1 - g_reload.at); }

float GunSwung() { return g_melee.at; }

float GunWorked() { return g_work.at; }

float GunGripped() { return g_held.at; }

float GunFiring() { return g_firing.at; }

float GunSprint() { return g_sprint.at; }

float GunAimed() { return g_aimed * (1 - g_reload.at); }

Vec HandShift(bool right) {
    return right ? g_sights.right : g_sights.left - Vec{0, 0, g_sights.pump * g_pumped};
}

const Fingers& LeftFingers() { return g_sights.around; }

float AimedFov(uint32_t player) {
    uint32_t held = R32(player + XDK_Human_HeldItem);
    uint32_t item = held ? R32(held + kItemGun) : 0;
    uint32_t type = item ? R32(item + kGunType) : 0;
    uint32_t kind = type ? R32(type + kTypeClass) : 0;
    return type && kind < std::size(kZooms) ? kZooms[kind] : kOtherZoom;
}

bool BareHands() { return g_bare; }

void KickGun() {
    // third person shots would pile up
    if (R32(SYM_TimerMs) - g_settled_ms > kAwayMs) {
        g_push = g_push_speed = 0;
        g_climb = g_climb_speed = {};
    }
    g_since_shot = 0.0f;
    if (!g_kick.snap) {
        g_push = std::min(g_push + 1, 1.5f);
        return;
    }
    static std::minstd_rand dice;
    static float stray = 0.0f;
    // up to most either way, mostly less
    auto about = [](float most) {
        std::uniform_real_distribution<float> half(-most / 2, most / 2);
        return half(dice) + half(dice);
    };
    float hard = 1 + about(kUnevenShot);
    stray = stray * kStray + about(kAside);
    g_quick = 1 + about(kUnevenSnap);
    float punch = kPunch * g_kick.snap * g_quick * hard;
    g_push_speed += punch * kPush;
    g_climb_speed = g_climb_speed + Vec{1 + about(kUnevenClimb), stray, about(kAside)} * punch;
}

Place HoldGun(uint32_t player, const Place& gun, Vec grip, const Place& chest, const Place& off_ready, float into) {
    static uint32_t last_type = 0;
    static Share lowered;
    static Weight weight;
    static Place last;  // where it was held
    static bool was_raised = false;
    static Vec shift{};
    static Place shown;
    float seconds = std::max(FrameSeconds(), 0.0001f);
    // it comes up again after a ride or a fall
    static uint32_t last_ms = 0;
    uint32_t now_ms = R32(SYM_TimerMs);
    bool away = now_ms - last_ms > kAwayMs;
    if (away) last_type = 0;
    last_ms = now_ms;
    if (Paused() && !away) return shown;
    uint32_t held = R32(player + XDK_Human_HeldItem);
    uint32_t item = held ? R32(held + kItemGun) : 0;
    g_bare = !item && (!held || !R32(held + kItemType));
    uint32_t type = item ? R32(item + kGunType) : 0;
    uint32_t kind = type ? R32(type + kTypeClass) : 0;
    // a sprint and a jump take the shooting bits away
    static float lost = 0.0f;
    bool shoots = R32(player + XDK_Human_FootActions) & kGuns;
    bool running = R32(player + kGait) == kSprint || InAir(player);
    lost = shoots || running ? 0.0f : lost + seconds;
    bool reloading = type && Reloading(item);
    uint32_t action = R32(player + kAction);
    bool melees = type && Melees(action);
    bool usable = shoots || reloading || melees || (lost < kLostSeconds && type && R32(type + kTypeUse) < 2);
    bool ready = type && usable && kind < std::size(kKicks);
    bool small = kind <= kSmg;
    Vec wanted = small ? kShortShift : kLongShift;
    Ease(shift, ready ? wanted : Vec{}, 1 / kHoldSeconds, seconds);
    g_sway = Sway(player, kind, seconds);
    SettleKick(item, kind, seconds);
    Place own = gun;
    own.at = own.at + shift;
    if (type == last_type) g_reload.Go(reloading ? 1.0f : 0.0f, seconds, kReloadSeconds);
    else g_reload = {};
    Place reload = TurnedBy(-kReloadTurn * kDegree, 0, 0) * Inverse(chest) * gun;
    reload.at = (small ? kShortReload : kLongReload) - Turned(reload, Unturned(gun, grip - gun.at));

    if (type != last_type) g_look = g_melee = {};
    const Blow(&blows)[kBlows] = small ? kWhip : kButt;
    bool hits = melees && into >= 0 && into < blows[kBlows - 1].at;
    g_melee.Go(hits ? 1.0f : 0.0f, seconds, hits ? kBlowSeconds : kBackSeconds);
    bool works = type && Firing(player) && (kind == kLauncher || (kind == kRifle && SlowFire(type)));
    float pumped = Firing(player) ? std::clamp((into - kPumps[0]) / (kPumps[1] - kPumps[0]), 0.0f, 1.0f) : 0.0f;
    g_pumped = std::sin(pumped * kTurn / 2);
    g_pumped *= g_pumped;
    g_work.Go(works ? 1.0f : 0.0f, seconds, works ? kWorkSeconds : kWorkedSeconds);

    auto placed = [&] { return shown = Mix(Mix(own, last, g_held.at), g_sway * reload, g_reload.at); };
    if (!ready) {
        Aim(0, seconds);
        g_held.Go(0, seconds, kHoldSeconds);
        if (!type || type != last_type) {
            g_held = {};
            last_type = 0;
        }
        return placed();
    }
    bool drawn = type != last_type;
    if (drawn) {
        lowered = {1, 0};
        Aim(0, kAimSeconds);
        g_sights = SightsOf(ReadCString(R32(type), 32));
    }
    last_type = type;

    // the game raises the gun before the first shot, and for fine aim, which goes from and to the carry
    bool raised = R32(player + XDK_Human_PoseFlags) & kRaised;
    if (Firing(player) || (raised && !was_raised && !FineAiming())) g_since_shot = 0.0f;
    was_raised = raised;
    g_since_shot += seconds;
    bool sightless = FineAiming() && g_sights.distance <= 0;
    bool up = g_since_shot < kLinger || sightless;
    bool snaps = g_since_shot < kSnapSeconds || sightless;
    bool busy = HandsBusy(player);
    g_held.Go(busy ? 0.0f : 1.0f, seconds, kHoldSeconds);
    float aims = FineAiming() && g_sights.distance > 0 && !busy && !melees ? 1.0f : 0.0f;
    // the aim waits behind a reload, so the gun goes straight there and back and not by the hip
    if (!reloading) Aim(aims, seconds);
    else if (g_reload.at > 0.99f) Aim(aims, kAimSeconds);
    g_firing.Go(up ? 1.0f : 0.0f, seconds, up ? kFireSeconds : kCarrySeconds);
    lowered.Go(0, seconds, kRaiseSeconds);

    Place carry = kind == kSmg ? kSmgCarry : small ? kShortCarry : kLongCarry;
    Place pose = Mix(carry, small ? kShortFire : kLongFire, GunFiring());
    pose = Mix(pose, small ? SwungFist(g_fists + kTurn / 2) : SwungLongGun(g_phase + kTurn / 2), GunSprint());
    static float looked = 0.0f;
    bool looks = Idles(action) && !reloading && !up && into >= 0;
    if (looks) looked = std::min(into / kLookSeconds, 1.0f);
    g_look.Go(looks ? 1.0f : 0.0f, seconds, Firing(player) ? kFireSeconds : kLookedSeconds);
    float lifts = std::sin(looked * kTurn / 2);
    lifts *= lifts * g_look.at;
    float side = std::sin(looked * kTurn) * lifts * kDegree;
    Turn(pose, TurnedBy(kLookTurn * side, 0, 0));
    pose = pose * TurnedBy(0, 0, kLookRoll * side);
    pose.at = pose.at + kLook * lifts;
    static Place blow;
    if (hits) blow = Swing(blows, into);
    pose = Mix(pose, blow, g_melee.at);
    if (drawn) weight = {pose};
    weight.Follow(pose, snaps || hits ? kFireStiffness : kStiffness, seconds);
    pose = weight.at;
    float down = lowered.at;
    float tip = kLoweredTip * down * kDegree;
    Vec off = Unturned(gun, grip - gun.at);
    Place hold = TurnedBy(0, tip, 0);
    hold.at = pose.at + kLowered * down;
    bool launcher = kind == kLauncher;
    if (launcher) hold.at = hold.at + kLoadShift * g_work.at;
    Place kicked = Kicked(1, 1) * Worked(off_ready, launcher ? kLoadTurn : 1);
    Place level = hold * kicked * Place{{}, {pose.row[0], pose.row[1], pose.row[2]}} * Place{off * -1};
    if (g_aimed > 0) {
        const auto& [right, top] = small ? kSideways : kUpright;
        Place aimed = TurnedBy(0, tip * kAimLowered, 0) * AtEye(g_sights, right, top);
        Vec held = (aimed * Place{off}).at;
        kicked = Kicked(kAimKick, kAimPush) * Worked(off_ready, kAimWork);
        // a shotgun tips about the eye, so its sights stay lined up
        aimed = g_kick.snap ? Place{held} * kicked * Place{held * -1} * aimed : Kicked(kAimJump, 1) * aimed;
        level = Mix(level, aimed, g_aimed);
    }
    last = g_sway * level;
    return placed();
}

void RaiseCarGun(uint32_t player, float seconds) {
    uint32_t held = R32(player + XDK_Human_HeldItem);
    uint32_t item = held ? R32(held + kItemGun) : 0;
    uint32_t type = item ? R32(item + kGunType) : 0;
    bool up = type && R32(type + kTypeUse) < 2 && (R32(player + XDK_Human_PoseFlags) & kRaised);
    g_car.Go(up ? 1.0f : 0.0f, seconds, up ? kCarUpSeconds : kCarDownSeconds);
}

float CarGunUp() { return std::clamp(g_car.at, 0.0f, 1.0f); }

float CarGunBothHands() { return g_car_both; }

Place HoldCarGun(uint32_t player, const Place& gun, Vec grip, bool left) {
    static Weight weight;
    static Share reload;
    static ViewTurn lag{};
    static uint32_t last_ms = 0;
    float seconds = std::max(FrameSeconds(), 0.0001f);
    uint32_t now_ms = R32(SYM_TimerMs);
    bool fresh = now_ms - last_ms > kAwayMs;
    last_ms = now_ms;
    static Place shown;
    if (Paused() && !fresh) return shown;
    uint32_t item = R32(R32(player + XDK_Human_HeldItem) + kItemGun);
    uint32_t type = R32(item + kGunType);
    uint32_t kind = std::min(R32(type + kTypeClass), uint32_t(std::size(kKicks) - 1));
    bool small = kind <= kSmg;
    g_sights = SightsOf(ReadCString(R32(type), 32));
    g_pumped = 0;
    if (fresh) reload = {};
    reload.Go(Reloading(item) ? 1.0f : 0.0f, seconds, kReloadSeconds);
    g_car_both = small ? 0.0f : 1 - reload.at;
    SettleKick(item, kind, seconds);
    ViewTurn turn = TurnView(seconds);
    if (fresh) turn = lag = {};
    Ease(lag.yaw, turn.yaw, 12.0f, seconds);
    Ease(lag.pitch, turn.pitch, 12.0f, seconds);

    Place pose = small ? kShortFire : kLongFire;
    pose.at = small ? kCarShort : kCarLong;
    Place lower = small ? kCarReload : kLongFire;
    if (!small) lower.at = kCarLongReload;
    pose = Mix(pose, lower, reload.at);
    float tip = kLoweredTip * (1 - CarGunUp());
    pose.at = pose.at + kCarLowered * (1 - CarGunUp());
    if (left) pose = Mirrored(pose);
    if (fresh) weight = {pose};
    weight.Follow(pose, kStiffness, seconds);
    const auto& [at, rows] = weight.at;
    Place hold = TurnedBy(-lag.yaw * kCarLag * kDegree, (tip - lag.pitch * kCarLag) * kDegree, 0);
    hold.at = at;
    Place turned = Kicked(1, 1) * Place{{}, {rows[0], rows[1], rows[2]}};
    return shown = hold * turned * Place{Unturned(gun, grip - gun.at) * -1};
}

}  // namespace sr
