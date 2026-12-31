// The game's camera keeps running and only its look input is used. The view is worked out from the pose about to be
// drawn, so it never lags behind a fast car
#include "common/head_view.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "common/first_person.h"
#include "common/gun_view.h"
#include "common/lean_out.h"
#include "common/steering_wheel.h"
#include "common/swim.h"
#include "kernel/kernel.h"

using namespace kernel;

namespace sr {
namespace {

// human
constexpr uint32_t kPosition = 0x14;  // then its rows
constexpr uint32_t kRows = 0x20;
constexpr uint32_t kState = 0x1FC;
constexpr uint32_t kFalling = 4;  // past it are vehicles, falls and death
constexpr uint32_t kMove = 0x204;
constexpr uint32_t kKnockedDown = 8;  // until it is back up
constexpr uint32_t kPelvis = 1;
constexpr uint32_t kNeck = 12;
constexpr uint32_t kHead = 17;
constexpr uint32_t kObjectSize = 0x10;  // of Objects
constexpr uint32_t kGunRaised = 0x80000000;  // an XDK_Human_PoseFlags bit

// Camera
constexpr uint32_t kTarget = 0x38;
constexpr uint32_t kTargetRows = 0x74;
constexpr uint32_t kTurned = 0x168;  // radians the stick turns it this frame
constexpr uint32_t kLookKeys = 0x1BC;
constexpr uint32_t kPitchSet = 0x10;  // a flag, the look keys chose the pitch
// kLookKeys
constexpr uint32_t kBehind = 2;
constexpr uint32_t kToLeft = 4;
constexpr uint32_t kToRight = 5;

constexpr uint32_t kFrameRows = 0xC;  // FrameCamera's

constexpr float kDegree = std::numbers::pi_v<float> / 180.0f;
constexpr float kTurn = 360 * kDegree;
// how far a head turns either way, up and down
struct Neck {
    float turn, up, down;
};
constexpr Neck kSeated = {140 * kDegree, 15 * kDegree, 14 * kDegree};  // further his roof or arms cut into the view
constexpr float kToWindow = 185 * kDegree;  // in a seat, further his own body without its head comes into view
constexpr Neck kLimp = {55 * kDegree, 35 * kDegree, 35 * kDegree};

constexpr float kGlance = 90 * kDegree;  // to a side, by the look keys
constexpr float kTwist = 60 * kDegree;  // past kGlance the shoulders come along, by then all of kPeek
constexpr float kPeek = 0.15f;          // metres to that side
constexpr float kAhead = 0.16f;         // metres, turned away from the window, so the view's corner misses the headrest
constexpr float kAheadFrom = 60 * kDegree;
constexpr float kStraightBack = 175 * kDegree;
// the eyes off the body, sitting and leaning out to the right. His head is higher, too close to a low roof
constexpr Vec kInside = {0.0f, 0.63f, -0.16f};
constexpr Vec kOutside = {0.58f, 0.68f, 0.05f};
// and over his hips, on the way in and out
constexpr Vec kStanding = {0.0f, 0.69f, 0.0f};
constexpr float kHips[] = {0.65f, 0.85f};  // metres over his place, sitting down and standing
// how stiffly the eyes follow, sideways and up or down. He ducks before he goes in and comes up once he is out
struct Pace {
    float along, up;
};
constexpr Pace kGoesIn = {4.5f, 9.0f};
constexpr Pace kComesOut = {8.0f, 3.5f};
constexpr Pace kWalks = {8.0f, 8.0f};
constexpr float kTilt = 0.04f;         // radians the head tips by for each metre a second
// the player can't look around on the way in and out. The view turns the way his body does, then to the road
constexpr float kFaceAhead = 3.5f;     // shares a second
constexpr float kFaceSeconds = 0.6f;   // until it does so in full
constexpr Neck kMoving = {0, 30 * kDegree, 30 * kDegree};  // walking up to a car, he can look all the way round
constexpr float kAcross = 80 * kDegree;  // the body faces the view's way within this
constexpr float kAcrossSeat = 25 * kDegree;  // the same to shoot
constexpr float kFaceRate = 8.0f;        // shares a second
constexpr float kUprightSeconds = 0.3f;
// he looks along at a hand that reaches out for a door or a driver
constexpr uint32_t kHands[] = {25, 26};
constexpr Vec kShoulder = {0.16f, -0.08f, 0.0f};  // the right one, off the neck
constexpr float kReaches[] = {0.5f, 0.65f};       // metres off it, not at all and in full
constexpr float kLooksAlong = 0.7f;               // of the way to the hand
constexpr float kMostAside = 40 * kDegree;
constexpr float kMostDown = 32 * kDegree;
constexpr float kLookRate = 5.0f;  // shares a second
constexpr float kIntoLimits = 6.0f;   // shares a second
constexpr float kLeanSeconds = 0.45f;
constexpr float kKeyRate = 10.0f;     // shares a second
constexpr float kAheadRate = 3.0f;    // back to the road
constexpr float kDriving = 2.0f;      // metres a second
constexpr float kLimpRate = 12.0f;    // how closely the view follows a tumbling head
constexpr float kNarrow = 0.8f;       // seconds until InVehicle is all in
constexpr float kSettle = 0.5f;       // seconds from one kind of view to the next
constexpr float kLongestFrame = 0.1f;
// how much of a neck crack the view goes along with, his eyes stay on what is ahead of him
constexpr float kCrackTurns = 0.3f;
constexpr float kCrackTips = 0.5f;

enum class Body { kOnFeet, kInSeat, kDown };

float g_yaw = 0.0f;  // of the head, to the right and up
float g_pitch = 0.0f;
float g_untouched = 0.0f;  // seconds since the player looked around
Vec g_moves{};              // the seated eyes, metres a second
Upright g_upright;
float g_faces = 0.0f;       // his body, off the seated view's straight ahead
float g_in_vehicle = 0.0f;
Place g_view;              // as last drawn
bool g_shown = false;      // the frame before was in first person
Place g_crack;             // his head, off where it was before he cracked his neck

Body BodyOf(uint32_t player) {
    if (OnFeet(player)) return Body::kOnFeet;
    bool down = R32(player + XDK_Human_Ragdoll) || R32(player + kMove) == kKnockedDown;
    return !down && R32(player + XDK_Human_Vehicle) ? Body::kInSeat : Body::kDown;
}

float Share(float rate, float seconds) { return 1.0f - std::exp(-rate * seconds); }

float Smooth(float share) { return share * share * (3 - 2 * share); }

// where the neck is and which way the head faces untouched
Place LimpNeck(uint32_t anims) {
    Place neck = BonePlace(anims, kHead);
    neck.at = BonePlace(anims, kNeck).at;
    return neck;
}

// what the seated view is held to. Getting in and out his own place jumps about, so there it is the car, and on the way
// to it the car's facing with him in the middle
enum class Carrier { kSeat, kCar, kWalk };

Carrier CarrierOf(uint32_t player) {
    if (Settled(player) || !R32(player + XDK_Human_Vehicle)) return Carrier::kSeat;
    return OutsideCar(player) ? Carrier::kWalk : Carrier::kCar;
}

Place PlaceOf(Carrier carrier, uint32_t player, const Place& body) {
    uint32_t car = R32(SYM_Objects + (R32(player + XDK_Human_Vehicle) & 0xFFFF) * kObjectSize);
    if (carrier == Carrier::kSeat || !car) return body;
    Place place = ReadPlace(car + kPosition, car + kRows);
    if (carrier == Carrier::kWalk) place.at = body.at;
    return place;
}

// follows a spot without ever jumping
struct Follower {
    Vec at{}, speed{};

    void Go(Vec to, Pace pace, float seconds) {
        // a critically damped spring's own solution, the same at any frame rate
        auto go = [&](float& x, float& v, float goal, float rate) {
            float left = std::exp(-rate * seconds);
            float push = v + (x - goal) * rate;
            x = goal + (x - goal + push * seconds) * left;
            v = (v - push * rate * seconds) * left;
        };
        go(at.x, speed.x, to.x, pace.along);
        go(at.y, speed.y, to.y, pace.up);
        go(at.z, speed.z, to.z, pace.along);
    }
};

// Seated, the eyes stay put. He leans forward to shoot, and following that looks like a zoom. Getting in and out they
// stay over his hips, his head goes down between his arms and knees there
Place SeatedNeck(uint32_t player, uint32_t anims, const Place& body, float seconds, bool changed) {
    static Follower eyes;
    static Carrier carrier = Carrier::kSeat;
    static Place on_car;  // carrier's place, a car never jumps the way his own does
    static float lean = 0.0f;  // -1 all the way out to the left, 1 to the right
    static float seated = 0.0f;
    bool settled = Settled(player);
    Carrier next = CarrierOf(player);
    Place now = PlaceOf(next, player, body);
    Vec up = {0, kEyesOffNeck.y, 0};
    if (changed) {
        eyes = {Unturned(now, g_view.at - Turned(g_view, kEyesOffNeck) - now.at) + up, {}};
        seated = settled && !g_shown ? 1.0f : 0.0f;
    } else if (next != carrier) {
        Place off = Inverse(now) * PlaceOf(Carrier::kCar, player, body) * on_car;
        eyes.at = (off * Place{eyes.at}).at;
        g_yaw += std::atan2(off.row[2].x, off.row[2].z);
    }
    carrier = next;
    on_car = Inverse(PlaceOf(Carrier::kCar, player, body)) * now;
    Vec hips = BonePlace(anims, kPelvis).at;
    float stands = std::clamp((hips.y - kHips[0]) / (kHips[1] - kHips[0]), 0.0f, 1.0f);
    Vec to = settled ? kInside : (Inverse(now) * body * Place{hips + Mix(kInside, kStanding, stands)}).at;
    if (changed && !g_shown) eyes.at = to;
    eyes.Go(to, next == Carrier::kWalk ? kWalks : stands > 0.5f ? kComesOut : kGoesIn, seconds);
    g_moves = Turned(now, eyes.speed);
    seated = std::clamp(seated + (settled ? seconds : -seconds) / kLeanSeconds, 0.0f, 1.0f);
    float step = seconds / kLeanSeconds;
    lean = changed ? 0.0f : lean + std::clamp(LeanSide(player, g_yaw) - lean, -step, step);
    Vec outside = {std::copysign(kOutside.x, lean), kOutside.y, kOutside.z};
    float twist = std::clamp((std::abs(g_yaw) - kGlance) / kTwist, 0.0f, 1.0f);
    float inward = (-WindowSide(player) * g_yaw - kAheadFrom) / (kSeated.turn - kAheadFrom);
    Vec peek = {std::copysign(kPeek * Smooth(twist), g_yaw), 0, kAhead * Smooth(std::clamp(inward, 0.0f, 1.0f))};
    Place out;
    out.at = Mix(eyes.at, outside, Smooth(std::abs(lean))) + peek * Smooth(seated) - up;
    return now * out;
}

// the view on that neck, the eyes swinging about it as it turns
Place Look(const Place& neck) {
    Place view = neck * TurnedBy(g_yaw, g_pitch, 0);
    view.at = view.at + Turned(view, kEyesOffNeck);
    return view;
}

// upright under the view, facing the way he does as far as the neck allows
void HoldUpright(uint32_t player, const Place& neck, const Place& body, float seconds, bool changed) {
    Vec ahead = Unturned(neck, body.row[2]);
    float way = std::atan2(ahead.x, ahead.z);
    g_faces = changed ? way : g_faces + std::remainder(way - g_faces, kTurn) * Share(kFaceRate, seconds);
    float across = std::remainder(g_faces - g_yaw, kTurn);
    static float moving = 0.0f;  // getting in or out
    float step = Settled(player) ? -seconds / kUprightSeconds : seconds / kUprightSeconds;
    // coming from the feet, nothing of the game's pose was in view before
    moving = changed ? (Settled(player) ? 0.0f : 1.0f) : std::clamp(moving + step, 0.0f, 1.0f);
    float seated = changed ? 1 - moving : std::clamp(g_upright.seated - step, 0.0f, 1.0f);
    RaiseCarGun(player, seconds);
    float most = std::lerp(kAcross, kAcrossSeat, seated);
    g_upright.neck = neck * TurnedBy(g_yaw + std::clamp(across, -most, most), 0, 0);
    g_upright.share = std::max(moving, Smooth(CarGunUp()));
    g_upright.seated = seated;
}

// off the way he looks: tipping along as he ducks and slides in, and after his hands
Place Sways(uint32_t player, uint32_t anims, const Place& body, const Place& view, float seconds) {
    static float aside = 0.0f;
    static float down = 0.0f;
    float to_side = 0.0f;
    float to_hand = 0.0f;
    for (uint32_t hand : kHands) {
        if (Settled(player)) break;
        Vec at = (body * BonePlace(anims, hand)).at;
        Vec shoulder = {hand == kHands[0] ? -kShoulder.x : kShoulder.x, kShoulder.y, kShoulder.z};
        float reach = Length(at - (g_upright.neck * Place{shoulder}).at);
        float share = Smooth(std::clamp((reach - kReaches[0]) / (kReaches[1] - kReaches[0]), 0.0f, 1.0f));
        Vec way = Unit(Unturned(view, at - view.at));
        share *= std::clamp(way.z * 4, 0.0f, 1.0f);  // not at one beside or behind him
        to_side += std::atan2(way.x, way.z) * kLooksAlong * share;
        to_hand += std::asin(way.y) * kLooksAlong * share;
    }
    aside += (std::clamp(to_side, -kMostAside, kMostAside) - aside) * Share(kLookRate, seconds);
    down += (std::clamp(to_hand, -kMostDown, 0.0f) - down) * Share(kLookRate, seconds);
    Vec moves = Unturned(view, g_moves);
    return TurnedBy(aside, moves.y * kTilt + down, moves.x * kTilt);
}

// no further past a limit than it already was, and eased back inside
float Limit(float turned, float before, float low, float high, float share) {
    turned = std::clamp(turned, std::min(low, before), std::max(high, before));
    return turned + (std::clamp(turned, low, high) - turned) * share;
}

// back into what the neck allows, the keys and the road ahead first
void SettleHead(uint32_t player, Body kind, float speed, float seconds, bool changed) {
    static float last_yaw = 0.0f;
    static float last_pitch = 0.0f;
    static float held = 0.0f;  // seconds without the player's say
    if (changed) {
        last_yaw = g_yaw;
        last_pitch = g_pitch;
    }
    g_untouched += seconds;
    bool in_seat = kind == Body::kInSeat;
    if (in_seat && !Settled(player)) {
        held = InTransit(player) ? held + seconds : 0.0f;
        float share = Share(kFaceAhead * Smooth(std::min(held / kFaceSeconds, 1.0f)), seconds);
        g_yaw = std::remainder(g_yaw, kTurn);
        g_yaw += std::remainder((GettingIn(player) ? 0.0f : g_faces) - g_yaw, kTurn) * share;
        g_pitch -= g_pitch * share;
        last_yaw = g_yaw;
        last_pitch = g_pitch = Limit(g_pitch, last_pitch, -kMoving.down, kMoving.up, Share(kIntoLimits, seconds));
        return;
    }
    held = 0;
    float window = WindowSide(player);
    if (in_seat) {
        uint32_t keys = R32(SYM_Camera + kLookKeys);
        float behind = kStraightBack * window;
        float goal = keys == kToLeft ? -kGlance : keys == kToRight ? kGlance : keys == kBehind ? behind : 0;
        bool shooting = R32(player + XDK_Human_PoseFlags) & kGunRaised;
        bool ahead = !shooting && g_untouched > GF(SYM_LookDelay) && speed > kDriving;
        if (goal != 0 || ahead) {
            float share = Share(goal != 0 ? kKeyRate : kAheadRate, seconds);
            g_yaw += (goal - g_yaw) * share;
            g_pitch -= g_pitch * share;
        }
        if (goal != 0) g_untouched = GF(SYM_LookDelay);  // straight back once let go
    }
    const Neck& most = in_seat ? kSeated : kLimp;
    float left = in_seat && window < 0 ? kToWindow : most.turn;
    float right = in_seat && window > 0 ? kToWindow : most.turn;
    float share = Share(kIntoLimits, seconds);
    last_yaw = g_yaw = Limit(g_yaw, last_yaw, -left, right, share);
    last_pitch = g_pitch = Limit(g_pitch, last_pitch, -most.down, most.up, share);
}

// the eyes go round the neck with his head
Place Crack(const Place& head, float share) {
    static Place before;
    if (share <= 0) {
        before = head;
        return {};
    }
    Place off = head * Inverse(before);
    const auto& [right, up, ahead] = off.row;
    float yaw = std::atan2(ahead.x, ahead.z);
    float pitch = std::atan2(ahead.y, std::hypot(ahead.x, ahead.z));
    float roll = std::atan2(-right.y, up.y);
    Place turned = TurnedBy(yaw * kCrackTurns * share, pitch * kCrackTurns * share, roll * kCrackTips * share);
    turned.at = Turned(turned, kEyesOffNeck) - kEyesOffNeck;
    return turned;
}

// keeps the eyes of a body lying face down out of the ground
Vec ClearEyes(PPCContext& ctx, Vec neck, Vec eyes) {
    static const uint32_t points = mem::AllocSystem(36);
    WriteVec(points, neck);
    WriteVec(points + 12, eyes);
    CallGuest(ctx, SYM_Camera_Sweep, {points + 24, points, points + 12, SYM_Camera_SweepFilter});
    return ReadVec(points + 24);
}

}  // namespace

bool OnFeet(uint32_t player) {
    if (R32(player + XDK_Human_Vehicle) || R32(player + XDK_Human_Ragdoll)) return false;
    return R32(player + kState) <= kFalling && R32(player + kMove) != kKnockedDown;
}

const Upright& UprightBody() { return g_upright; }

Place LevelEyes() { return ReadPlace(SYM_FrameCamera, SYM_FrameCamera + kFrameRows) * Inverse(g_crack); }

float InVehicle() { return Smooth(g_in_vehicle); }

bool ByHead() { return FirstPerson() && !OnFeet(R32(SYM_Player)); }

void TurnHead(double mouse_yaw) {
    if (InTransit(R32(SYM_Player))) return;
    float turned = float(mouse_yaw) + GF(SYM_Camera + kTurned);
    g_yaw += turned;
    if (std::abs(turned) > 1e-5f) g_untouched = 0;
}

void NodHead(bool level) {
    uint32_t at = SYM_Camera + XDK_Camera_Pitch;
    float down = R8(SYM_Camera + XDK_Camera_Flags) & kPitchSet ? 0.0f : GF(at);
    WF(at, 0);
    if (InTransit(R32(SYM_Player))) return;
    g_pitch = level ? 0.0f : g_pitch - down;
    if (std::abs(down) > 1e-5f) g_untouched = 0;
}

void HoldCamera() {
    if (g_shown) WritePlace(SYM_Camera + kTarget, SYM_Camera + kTargetRows, g_view);
}

void PlaceHeadView(PPCContext& frame) {
    static Body last_kind = Body::kOnFeet;
    static Place off;           // the view before, off the one that took over
    static float left = 0.0f;   // of the way from it, 1 to 0
    static Place limp;          // the head's way, eased
    static Vec last_at{};
    uint32_t player = R32(SYM_Player);
    TurnSteeringWheel(FirstPerson() ? player : 0, FirstPerson() && AtTheWheel(player));
    if (!FirstPerson()) {
        g_shown = false;
        g_in_vehicle = 0;
        g_crack = {};
        left = 0;
        return;
    }
    if (g_shown && int32_t(R32(SYM_PauseDepth)) > 0) {
        // the world stands still, and the view with it
        WritePlace(SYM_FrameCamera, SYM_FrameCamera + kFrameRows, g_view);
        return;
    }
    PPCContext ctx = frame;  // the frame's own registers are in use
    float seconds = std::min(GF(SYM_FrameTime), kLongestFrame);
    Body kind = BodyOf(player);
    bool changed = !g_shown || kind != last_kind;
    Place view = ReadPlace(SYM_FrameCamera, SYM_FrameCamera + kFrameRows);
    if (kind != Body::kOnFeet) {
        uint32_t anims = Anims(ctx, player);
        Place body = ReadPlace(player + kPosition, player + kRows);
        bool seated = kind == Body::kInSeat;
        Place neck = seated ? SeatedNeck(player, anims, body, seconds, changed) : body * LimpNeck(anims);
        if (!seated) {
            limp = changed ? neck : Mix(limp, neck, Share(kLimpRate, seconds));
            std::copy(std::begin(limp.row), std::end(limp.row), neck.row);
        }
        if (changed) {
            // it keeps looking where it did
            Vec ahead = g_shown ? Unturned(neck, g_view.row[2]) : Vec{0, 0, 1};
            g_yaw = std::atan2(ahead.x, ahead.z);
            g_pitch = std::asin(std::clamp(ahead.y, -1.0f, 1.0f));
            g_untouched = 0;
        }
        float speed = changed || seconds <= 0 ? 0.0f : Length(neck.at - last_at) / seconds;
        last_at = neck.at;
        SettleHead(player, kind, speed, seconds, changed);
        view = Look(neck);
        if (seated) {
            HoldUpright(player, neck, body, seconds, changed);
            view = view * Sways(player, anims, body, view, seconds);
        } else {
            view.at = ClearEyes(ctx, neck.at, view.at);
        }
        g_crack = {};
    } else {
        g_crack = Crack(BonePlace(Anims(ctx, player), kHead), changed ? 0.0f : NeckCracks());
        view = view * g_crack;
    }
    bool in_vehicle = kind == Body::kInSeat && !OutsideCar(player);
    g_in_vehicle = std::clamp(g_in_vehicle + (in_vehicle ? seconds : -seconds) / kNarrow, 0.0f, 1.0f);
    if (kind != Body::kInSeat) g_upright.share = 0;
    if (changed && g_shown) {
        off = Inverse(view) * g_view;
        left = 1;
    }
    last_kind = kind;
    if (left > 0) {
        left = std::max(left - seconds / kSettle, 0.0f);
        view = view * Mix(Place{}, off, Smooth(left));
    }
    Vec dry = OverWater(player, view.at);
    bool moved = kind != Body::kOnFeet || left > 0 || NeckCracks() > 0 || dry.y > view.at.y;
    view.at = dry;
    if (moved) WritePlace(SYM_FrameCamera, SYM_FrameCamera + kFrameRows, view);
    g_view = view;
    g_shown = true;
}

}  // namespace sr
