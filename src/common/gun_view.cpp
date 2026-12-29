// FIRST PERSON: long guns are carried as the game's own idle has them and short ones upright, and they go to the
// game's firing pose to shoot. Reloads and the like play as they are, brought up the same way
#include "common/gun_view.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>

#include "common/fine_aim.h"

using namespace kernel;

namespace sr {
namespace {

// human
constexpr uint32_t kFeet = 0x14;
constexpr uint32_t kState = 0x1FC;
constexpr uint32_t kJumping = 3;  // a kState, falling comes after
constexpr uint32_t kGait = 0x200;
constexpr uint32_t kSprint = 3;           // a kGait
constexpr uint32_t kAction = 0x2F4;       // the one it plays, -1 for none
constexpr uint32_t kStandFire = 0x440;    // its own stand fire action
constexpr uint32_t kGuns = 0x30;          // XDK_Human_FootActions bits
constexpr uint32_t kRaised = 0x80000000;  // an XDK_Human_PoseFlags bit, up to shoot
constexpr uint32_t kFirstFire = 0x7E;     // actions
constexpr uint32_t kLastFire = 0x9E;
// the held item, its gun and that one's type
constexpr uint32_t kItemGun = 0x10;
constexpr uint32_t kGunType = 8;
constexpr uint32_t kGunReload = 0x1C;  // when it is done, -1 while not reloading
constexpr uint32_t kTypeClass = 0x14;  // pistol, smg, rifle, shotgun, launcher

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
// brings the game's own poses up into view
constexpr Vec kLongShift = {-0.09f, 0.14f, 0.37f};
constexpr Vec kShortShift = {-0.12f, -0.08f, 0.2f};

// by class: how far a shot pushes the gun back in metres, then how many degrees it tips up
constexpr float kKicks[][2] = {{0.02f, 5}, {0.01f, 1.2f}, {0.015f, 1}, {0.04f, 5}, {0.04f, 3}};
constexpr uint32_t kSmg = 1;  // it and pistols are the short ones

constexpr float kLongestFrame = 0.1f;
constexpr float kFastest = 12.0f;  // metres a second, any more is a teleport
constexpr float kJog = 4.5f;  // the game's speeds, metres a second
constexpr float kSprintSpeed = 10.6f;
constexpr float kCrouchWalk = 1.9f;
constexpr float kFastestBob = 4.83f;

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
float g_dip = 0.0f;  // metres a landing has the eyes down

float SideBob(float phase, float size) { return std::sin(phase) * size; }
float UpBob(float phase, float size) {
    return (std::sin(2 * phase) + 0.2f * std::sin(4 * phase + kTurn / 4)) * 0.75f * size;
}

float BobSize(bool crouched) { return std::min(g_speed, kFastestBob) * (crouched ? 0.0075f : 0.007f); }

void Step(uint32_t player, float seconds) {
    static Vec last{};
    Vec feet = ReadVec(player + kFeet);
    float speed = std::hypot(feet.x - last.x, feet.z - last.z) / seconds;
    last = feet;
    if (speed > kFastest || R32(player + kState) >= kJumping) speed = 0;
    Ease(g_speed, speed, 10.0f, seconds);

    // pairs of steps a second at full speed
    float pairs = 1.31f * g_speed / kJog;
    if (R32(player + kGait) == kSprint) pairs = 1.41f * g_speed / kSprintSpeed;
    else if (Crouched(player)) pairs = 0.98f * g_speed / kCrouchWalk;
    g_phase = std::fmod(g_phase + kTurn * pairs * seconds, kTurn);
}

// down in 0.15 s and back in 0.3, further the longer the fall
void Land(uint32_t player, float seconds) {
    static bool airborne = false;
    static float top = 0.0f;
    static float depth = 0.0f;
    static float since = 1.0f;
    float height = GF(player + kFeet + 4);
    bool in_air = R32(player + kState) >= kJumping;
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

float g_held = 0.0f;
float g_firing = 0.0f;
float g_kick = 0.0f;
float g_since_shot = kLinger;

bool Firing(uint32_t player) {
    uint32_t action = R32(player + kAction);
    return (action >= kFirstFire && action <= kLastFire) || action == R32(player + kStandFire);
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
    float bob = BobSize(crouched) / kInch * 0.16f;
    float phase = g_phase + kTurn / 8;
    float yaw = trail.yaw + idle * std::sin(0.7f * time) + SideBob(phase, bob);
    float pitch = trail.pitch + idle * std::sin(time) + UpBob(phase, bob);
    float roll = idle * std::sin(0.5f * time) + std::min(0.0f, SideBob(phase - 0.471f, 1.5f * bob));
    Place p = TurnedBy(yaw * kDegree, pitch * kDegree, roll * kDegree);
    p.at = kMoving * moving + kCrouching * crouch + Vec{trail.right, trail.up - 0.25f * g_dip, 0};
    return p;
}

}  // namespace

Vec SwayEyes(uint32_t player) {
    float seconds = FrameSeconds();
    if (seconds > 0) {
        Step(player, seconds);
        Land(player, seconds);
    }
    float size = BobSize(Crouched(player));
    return {SideBob(g_phase, size), UpBob(g_phase, size) - g_dip, 0};
}

float GunHeld() { return Smooth(g_held); }

float GunFiring() { return Smooth(g_firing); }

void KickGun() {
    g_kick = std::min(g_kick + 1.0f, 1.5f);
    g_since_shot = 0.0f;
}

Place HoldGun(uint32_t player, const Place& gun, Vec grip) {
    static uint32_t last_type = 0;
    static float lowered = 0.0f;
    static bool was_raised = false;
    static Vec shift{};
    float seconds = std::max(FrameSeconds(), 0.0001f);
    uint32_t held = R32(player + XDK_Human_HeldItem);
    uint32_t item = held ? R32(held + kItemGun) : 0;
    uint32_t type = item ? R32(item + kGunType) : 0;
    uint32_t kind = type ? R32(type + kTypeClass) : 0;
    bool ready = type && (R32(player + XDK_Human_FootActions) & kGuns) && kind < std::size(kKicks);
    bool small = kind <= kSmg;
    Vec wanted = small ? kShortShift : kLongShift;
    Ease(shift, ready ? wanted : Vec{}, 1 / kHoldSeconds, seconds);
    Place own = gun;
    own.at = own.at + shift;
    if (!ready) {
        Slide(g_held, 0, seconds, kHoldSeconds);
        last_type = 0;
        return own;
    }
    if (type != last_type) lowered = 1.0f;
    last_type = type;

    bool reloading = int32_t(R32(item + kGunReload)) >= 0;
    bool acting = int32_t(R32(player + kAction)) >= 0 && !Firing(player);
    // the game raises the gun before the first shot
    bool raised = R32(player + XDK_Human_PoseFlags) & kRaised;
    if (Firing(player) || (raised && !was_raised)) g_since_shot = 0.0f;
    was_raised = raised;
    g_since_shot += seconds;
    bool up = g_since_shot < kLinger || FineAiming();
    Slide(g_held, reloading || acting ? 0.0f : 1.0f, seconds, kHoldSeconds);
    Slide(g_firing, up ? 1.0f : 0.0f, seconds, up ? kFireSeconds : kCarrySeconds);
    Slide(lowered, 0, seconds, kRaiseSeconds);
    Ease(g_kick, 0, kKickFade, seconds);

    Place pose = Mix(small ? kShortCarry : kLongCarry, small ? kShortFire : kLongFire, GunFiring());
    float down = lowered * lowered;
    float tip = kLoweredTip * down + kKicks[kind][1] * g_kick;
    Place level = TurnedBy(0, tip * kDegree, 0) * Place{{}, {pose.row[0], pose.row[1], pose.row[2]}};
    level.at = pose.at - Turned(level, Unturned(gun, grip - gun.at));
    level.at = level.at + kLowered * down - Vec{0, 0, kKicks[kind][0] * g_kick};
    return Mix(own, Sway(player, seconds) * level, GunHeld());
}

}  // namespace sr
