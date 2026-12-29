// FIRST PERSON: long guns are carried as the game's own idle has them and short ones upright, and they go to the
// game's firing pose to shoot. Fine aim brings the sights to the eye, short guns still on their side. Reloads and the
// like play as they are, brought up the same way
#include "common/gun_view.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>

#include "common/fine_aim.h"
#include "common/sights.h"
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
// first and last of the ones that leave the hands alone: jumps and landings, stops and turns, stops from a pose
constexpr uint32_t kLegActions[][2] = {{0x24, 0x33}, {0x14C, 0x150}, {0x22F, 0x230}};
// the held item, its gun and that one's type
constexpr uint32_t kItemType = 8;  // 0 for bare hands
constexpr uint32_t kItemGun = 0x10;
constexpr uint32_t kGunType = 8;
constexpr uint32_t kGunReload = 0x1C;  // when it is done, -1 while not reloading
constexpr uint32_t kTypeClass = 0x14;  // pistol, smg, rifle, shotgun, launcher
constexpr uint32_t kTypeUse = 0x64;    // below 2 shoots, then thrown and melee

constexpr float kInch = 0.0254f;
constexpr float kDegree = std::numbers::pi_v<float> / 180.0f;
constexpr float kTurn = 2.0f * std::numbers::pi_v<float>;

// how a gun is held: the grip off the eyes in metres, then its right, up and forward
constexpr Place kLongCarry = {{0.13f, -0.22f, 0.38f},
                              {{0.59f, 0.63f, 0.5f}, {-0.54f, 0.77f, -0.34f}, {-0.6f, -0.07f, 0.8f}}};
constexpr Place kLongFire = {{0.12f, -0.2f, 0.38f},
                              {{0.96f, 0.27f, 0.01f}, {-0.27f, 0.96f, -0.01f}, {-0.01f, 0, 1}}};
constexpr Place kShortCarry = {{0.2f, -0.22f, 0.46f},
                              {{0.9f, -0.41f, -0.17f}, {0.01f, 0.41f, -0.91f}, {0.44f, 0.82f, 0.37f}}};
constexpr Place kShortFire = {{0.15f, -0.12f, 0.42f},
                              {{-0.04f, 1, 0.05f}, {-1, -0.04f, -0.02f}, {-0.01f, -0.05f, 1}}};
// a sprint swings between two of these, a step to each. A fist goes by its wrist, thumb up and along the forearm
struct Swing {
    Place back, front;
};
constexpr Swing kFist = {{{0.25f, -0.29f, 0.4f},
                          {{0.99f, 0.1f, 0.13f}, {-0.09f, 0.99f, -0.07f}, {-0.14f, 0.06f, 0.99f}}},
                         {{0.14f, -0.07f, 0.52f},
                          {{0.89f, 0.18f, 0.42f}, {0.18f, 0.71f, -0.68f}, {-0.42f, 0.68f, 0.6f}}}};
constexpr Swing kLongRun = {{{0.18f, -0.27f, 0.38f},
                             {{0.8f, 0.32f, 0.5f}, {-0.25f, 0.95f, -0.21f}, {-0.54f, 0.05f, 0.84f}}},
                            {{0.13f, -0.23f, 0.4f},
                             {{0.76f, 0.34f, 0.56f}, {-0.19f, 0.93f, -0.31f}, {-0.63f, 0.13f, 0.77f}}}};
constexpr float kSprintSeconds = 0.25f;
constexpr float kSprintOutSeconds = 0.5f;
constexpr float kFistPace = 1.5f;  // swings to a pair of steps
// brings the game's own poses up into view
constexpr Vec kLongShift = {-0.09f, 0.14f, 0.37f};
constexpr Vec kShortShift = {-0.12f, -0.08f, 0.2f};

// by class: how far a shot pushes the gun back in metres, then how many degrees it tips up
constexpr float kKicks[][2] = {{0.02f, 5}, {0.01f, 1.2f}, {0.015f, 1}, {0.04f, 5}, {0.04f, 3}};
constexpr uint32_t kSmg = 1;  // it and pistols are the short ones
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

constexpr float kHoldSeconds = 0.15f;
constexpr float kFireSeconds = 0.1f;   // to the firing pose
constexpr float kCarrySeconds = 0.3f;  // and back
constexpr float kLinger = 1.0f;        // seconds it stays up past a shot
constexpr float kRaiseSeconds = 0.35f;
constexpr Vec kLowered = {0, -0.25f, -0.05f};
constexpr float kLoweredTip = -40.0f;  // degrees
// metres the gun goes
constexpr Vec kMoving = {0, -0.025f, 0};
constexpr Vec kCrouching = {0.02f, -0.025f, -0.025f};
constexpr float kKickFade = 12.0f;  // shares a second
// down the sights
constexpr float kAimSeconds = 0.25f;
constexpr float kAimSway = 0.2f;  // of the sway at the hip
constexpr float kAimKick = 0.3f;  // of how far a shot tips the gun
constexpr Vec kUpright[] = {{1, 0, 0}, {0, 1, 0}};  // its right and up
constexpr Vec kSideways[] = {{0, 1, 0}, {-1, 0, 0}};

// eased a step towards b, rate shares a second
void Ease(float& a, float b, float rate, float seconds) { a += (b - a) * std::min(1.0f, rate * seconds); }

void Ease(Vec& a, Vec b, float rate, float seconds) { a = Mix(a, b, std::min(1.0f, rate * seconds)); }

void Slide(float& a, float b, float seconds, float whole) {
    float step = seconds / whole;
    a += std::clamp(b - a, -step, step);
}

float Smooth(float t) { return t * t * (3 - 2 * t); }

bool Crouched(uint32_t player) { return R32(player + XDK_Human_PoseFlags) & uint32_t(XDK_Human_Crouched); }

float FrameSeconds() { return std::min(GF(SYM_FrameTime), kLongestFrame); }

// radians, right, up and to the right
Place TurnedBy(float yaw, float pitch, float roll) {
    float cy = std::cos(yaw), sy = std::sin(yaw);
    float cp = std::cos(pitch), sp = std::sin(pitch);
    float cr = std::cos(roll), slant = std::sin(roll);
    Place y{{}, {{cy, 0, -sy}, {0, 1, 0}, {sy, 0, cy}}};
    Place p{{}, {{1, 0, 0}, {0, cp, -sp}, {0, sp, cp}}};
    Place r{{}, {{cr, -slant, 0}, {slant, cr, 0}, {0, 0, 1}}};
    return y * p * r;
}

// steps, one turn of the phase to a pair
float g_speed = 0.0f;
float g_phase = 0.0f;
float g_fists = 0.0f;  // the same for fists and short guns in a sprint
float g_dip = 0.0f;  // metres a landing has the eyes down
float g_step = 0.0f;  // metres they are behind the feet on a step
float g_sprint = 0.0f;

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
    float share = Smooth(g_sprint);
    float speed = std::min(g_speed, std::lerp(kFastestBob, kFastestSprintBob, share));
    float slow = crouched ? kCrouchBob : kBob;
    return {speed * std::lerp(slow, kSprintBob[0], share), speed * std::lerp(slow, kSprintBob[1], share)};
}

void Step(uint32_t player, float seconds) {
    static Vec last{};
    Vec feet = ReadVec(player + kFeet);
    float speed = std::hypot(feet.x - last.x, feet.z - last.z) / seconds;
    last = feet;
    if (speed > kFastest || InAir(player)) speed = 0;
    // the steps die away after a stop
    Ease(g_speed, speed, speed < g_speed && !InAir(player) ? 5.0f : 10.0f, seconds);
    bool sprinting = R32(player + kGait) == kSprint && R32(player + kState) == kStanding;
    Slide(g_sprint, sprinting ? 1.0f : 0.0f, seconds, sprinting ? kSprintSeconds : kSprintOutSeconds);

    // pairs of steps a second at full speed
    float pairs = Crouched(player) ? 0.98f * g_speed / kCrouchWalk : 1.31f * std::min(g_speed / kJog, 1.0f);
    pairs = std::lerp(pairs, 1.41f * g_speed / kSprintSpeed, Smooth(g_sprint));
    g_phase = std::fmod(g_phase + kTurn * pairs * seconds, kTurn);
    g_fists = std::fmod(g_fists + kTurn * pairs * kFistPace * seconds, kTurn);
}

// down in 0.15 s and back in 0.3, further the longer the fall
void Land(uint32_t player, float seconds) {
    static bool airborne = false;
    static float top = 0.0f;
    static float depth = 0.0f;
    static float since = 1.0f;
    float height = GF(player + kFeet + 4);
    bool in_air = InAir(player);
    if (in_air) {
        top = airborne ? std::max(top, height) : height;
    } else if (airborne) {
        float inches = (top - height) / kInch;
        depth = inches < 12 ? 0.0f : std::min((inches - 12) / 26 * 4 + 4, 24.0f) * kInch;
        since = 0.0f;
    }
    airborne = in_air;
    since += seconds;
    float share = since < 0.15f ? since / 0.15f : std::max(0.0f, 1 - (since - 0.15f) / 0.3f);
    g_dip = depth * share;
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

// the gun trails the view as it turns
struct Trail {
    float yaw = 0, pitch = 0;  // degrees
    float right = 0, up = 0;   // metres
};

void TrailView(Trail& t, float seconds) {
    static float last_yaw = 0.0f;
    static float last_pitch = 0.0f;
    Vec ahead = ReadVec(SYM_FrameCamera + 0xC + 24);
    float yaw = std::atan2(ahead.x, ahead.z);
    float pitch = std::asin(std::clamp(ahead.y, -1.0f, 1.0f));
    // degrees a 60th of a second
    float scale = 1.0f / (kDegree * 60.0f * seconds);
    float turned = std::clamp(std::remainder(yaw - last_yaw, kTurn) * scale, -20.0f, 20.0f);
    float tipped = std::clamp((pitch - last_pitch) * scale, -20.0f, 20.0f);
    last_yaw = yaw;
    last_pitch = pitch;
    Ease(t.yaw, -turned, 4.0f, seconds);
    Ease(t.pitch, -tipped, 4.0f, seconds);
    Ease(t.right, -0.3f * kInch * turned, 4.0f, seconds);
    Ease(t.up, -0.1f * kInch * tipped, 4.0f, seconds);
}

Place g_sway;
float g_held = 0.0f;
float g_aimed = 0.0f;
bool g_bare = false;
float g_firing = 0.0f;
float g_kick = 0.0f;
float g_since_shot = kLinger;

bool Firing(uint32_t player) {
    uint32_t action = R32(player + kAction);
    return (action >= kFirstFire && action <= kLastFire) || action == R32(player + kStandFire);
}

bool HandsBusy(uint32_t player) {
    uint32_t action = R32(player + kAction);
    if (int32_t(action) < 0 || Firing(player) || InAir(player)) return false;
    return std::none_of(std::begin(kLegActions), std::end(kLegActions),
                        [&](const auto& legs) { return action >= legs[0] && action <= legs[1]; });
}

// how the gun moves about the eyes, on top of where it is held
Place Sway(uint32_t player, float seconds) {
    static Trail trail;
    static float moving = 0.0f;
    static float crouch = 0.0f;
    static float time = 0.0f;
    bool crouched = Crouched(player);
    TrailView(trail, seconds);
    Ease(moving, std::min(g_speed / (crouched ? kCrouchWalk : kJog), 1.0f), 6.0f, seconds);
    Ease(crouch, crouched ? 1.0f : 0.0f, 6.0f, seconds);
    time = std::fmod(time + seconds, 20.0f * std::numbers::pi_v<float>);

    float idle = std::lerp(0.3f, 0.24f, crouch);  // degrees
    Bob bob = BobSize(crouched);
    float side = bob.side / kInch * 0.16f;
    float up = bob.up / kInch * 0.16f;
    float phase = g_phase + kTurn / 8;
    float yaw = trail.yaw + idle * std::sin(0.7f * time) + SideBob(phase, side);
    float pitch = trail.pitch + idle * std::sin(time) + UpBob(phase, up);
    float roll = idle * std::sin(0.5f * time) + std::min(0.0f, SideBob(phase - 0.471f, 1.5f * side));
    float turns = std::lerp(1.0f, kAimSway, GunAimed()) * kDegree;
    Place p = TurnedBy(yaw * turns, pitch * turns, roll * turns);
    p.at = kMoving * moving + kCrouching * crouch + Vec{trail.right, trail.up - 0.25f * g_dip, 0};
    p.at = p.at * (1 - GunAimed());
    return p;
}

Place Swung(const Swing& swing, float phase) {
    return Mix(swing.back, swing.front, 0.5f + SideBob(phase, 0.5f));
}

}  // namespace

Vec SwayEyes(uint32_t player) {
    float seconds = FrameSeconds();
    if (seconds > 0) {
        Step(player, seconds);
        Land(player, seconds);
        TakeStep(player, seconds);
    }
    Bob bob = BobSize(Crouched(player));
    return {SideBob(g_phase, bob.side), UpBob(g_phase, bob.up) - g_dip + g_step, 0};
}

Place RunningHand(bool right) {
    Place hand = Swung(kFist, right ? g_fists + kTurn / 2 : g_fists);
    if (!right) {
        for (Vec* v : {&hand.at, &hand.row[1], &hand.row[2]}) v->x = -v->x;
        hand.row[0] = Cross(hand.row[1], hand.row[2]);
    }
    return g_sway * hand;
}

float GunHeld() { return Smooth(g_held); }

float GunFiring() { return Smooth(g_firing); }

float GunSprint() { return Smooth(g_sprint); }

float GunAimed() { return Smooth(g_aimed); }

float AimedFov(uint32_t player) {
    uint32_t held = R32(player + XDK_Human_HeldItem);
    uint32_t item = held ? R32(held + kItemGun) : 0;
    uint32_t type = item ? R32(item + kGunType) : 0;
    uint32_t kind = type ? R32(type + kTypeClass) : 0;
    return type && kind < std::size(kZooms) ? kZooms[kind] : kOtherZoom;
}

bool BareHands() { return g_bare; }

void KickGun() {
    g_kick = std::min(g_kick + 1.0f, 1.5f);
    g_since_shot = 0.0f;
}

Place HoldGun(uint32_t player, const Place& gun, Vec grip) {
    static uint32_t last_type = 0;
    static float lowered = 0.0f;
    static bool was_raised = false;
    static Vec shift{};
    static Sights sights;
    float seconds = std::max(FrameSeconds(), 0.0001f);
    uint32_t held = R32(player + XDK_Human_HeldItem);
    uint32_t item = held ? R32(held + kItemGun) : 0;
    g_bare = !item && (!held || !R32(held + kItemType));
    uint32_t type = item ? R32(item + kGunType) : 0;
    uint32_t kind = type ? R32(type + kTypeClass) : 0;
    // a sprint and a jump take the shooting bits away
    bool running = R32(player + kGait) == kSprint || InAir(player);
    bool usable = (R32(player + XDK_Human_FootActions) & kGuns) || (running && type && R32(type + kTypeUse) < 2);
    bool ready = type && usable && kind < std::size(kKicks);
    bool small = kind <= kSmg;
    Vec wanted = small ? kShortShift : kLongShift;
    Ease(shift, ready ? wanted : Vec{}, 1 / kHoldSeconds, seconds);
    g_sway = Sway(player, seconds);
    Place own = gun;
    own.at = own.at + shift;
    if (!ready) {
        Slide(g_held, 0, seconds, kHoldSeconds);
        Slide(g_aimed, 0, seconds, kAimSeconds);
        last_type = 0;
        return own;
    }
    if (type != last_type) {
        lowered = 1.0f;
        g_aimed = 0.0f;
        sights = SightsOf(ReadCString(R32(type), 32));
    }
    last_type = type;

    bool reloading = int32_t(R32(item + kGunReload)) >= 0;
    // the game raises the gun before the first shot
    bool raised = R32(player + XDK_Human_PoseFlags) & kRaised;
    if (Firing(player) || (raised && !was_raised)) g_since_shot = 0.0f;
    was_raised = raised;
    g_since_shot += seconds;
    bool up = g_since_shot < kLinger || FineAiming();
    bool busy = reloading || HandsBusy(player);
    Slide(g_held, busy ? 0.0f : 1.0f, seconds, kHoldSeconds);
    Slide(g_aimed, FineAiming() && sights.distance > 0 && !busy ? 1.0f : 0.0f, seconds, kAimSeconds);
    Slide(g_firing, up ? 1.0f : 0.0f, seconds, up ? kFireSeconds : kCarrySeconds);
    Slide(lowered, 0, seconds, kRaiseSeconds);
    Ease(g_kick, 0, kKickFade, seconds);

    Place pose = Mix(small ? kShortCarry : kLongCarry, small ? kShortFire : kLongFire, GunFiring());
    pose = Mix(pose, small ? Swung(kFist, g_fists + kTurn / 2) : Swung(kLongRun, g_phase + kTurn / 2), GunSprint());
    float down = lowered * lowered;
    float tip = kLoweredTip * down + kKicks[kind][1] * g_kick;
    Place level = TurnedBy(0, tip * kDegree, 0) * Place{{}, {pose.row[0], pose.row[1], pose.row[2]}};
    level.at = pose.at - Turned(level, Unturned(gun, grip - gun.at));
    level.at = level.at + kLowered * down - Vec{0, 0, kKicks[kind][0] * g_kick};
    if (g_aimed > 0) {
        const auto& [right, top] = small ? kSideways : kUpright;
        Place aimed = TurnedBy(0, tip * kAimKick * kDegree, 0) * AtEye(sights, right, top);
        aimed.at = aimed.at - Vec{0, 0, kKicks[kind][0] * g_kick};
        level = Mix(level, aimed, GunAimed());
    }
    return Mix(own, g_sway * level, GunHeld());
}

}  // namespace sr
