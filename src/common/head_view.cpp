// The game's camera keeps running and only its look input is used. The view is worked out from the pose about to be
// drawn, so it never lags behind a fast car
#include "common/head_view.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "common/first_person.h"
#include "common/lean_out.h"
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
constexpr uint32_t kNeck = 12;
constexpr uint32_t kHead = 17;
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
constexpr float kSeatRate = 8.0f;  // how closely they follow him in and out of the car
constexpr float kLeanSeconds = 0.45f;
constexpr float kKeyRate = 10.0f;     // shares a second
constexpr float kAheadRate = 3.0f;    // back to the road
constexpr float kDriving = 2.0f;      // metres a second
constexpr float kLimpRate = 12.0f;    // how closely the view follows a tumbling head
constexpr float kSettle = 0.35f;      // seconds from one kind of view to the next
constexpr float kLongestFrame = 0.1f;

enum class Body { kOnFeet, kInSeat, kDown };

float g_yaw = 0.0f;  // of the head, to the right and up
float g_pitch = 0.0f;
float g_untouched = 0.0f;  // seconds since the player looked around
Place g_view;              // as last drawn
bool g_shown = false;      // the frame before was in first person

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

// in a seat it faces the way the car does and the eyes stay put, he leans forward to shoot and that looks like a zoom
Place SeatedNeck(uint32_t player, uint32_t anims, float seconds, bool changed) {
    static Vec eased{};
    static float lean = 0.0f;  // -1 all the way out to the left, 1 to the right
    Vec neck = BonePlace(anims, kNeck).at;
    Vec head = neck + (BonePlace(anims, kHead).at - neck) * 2;  // as far over its joint as that is over the neck
    Vec eyes = Settled(player) ? kInside : head;
    eased = Mix(eased, eyes, changed ? 1.0f : Share(kSeatRate, seconds));
    float step = seconds / kLeanSeconds;
    lean = changed ? 0.0f : lean + std::clamp(LeanSide(player, g_yaw) - lean, -step, step);
    Vec outside = {std::copysign(kOutside.x, lean), kOutside.y, kOutside.z};
    float twist = std::clamp((std::abs(g_yaw) - kGlance) / kTwist, 0.0f, 1.0f);
    Place out;
    out.at = Mix(eased, outside, Smooth(std::abs(lean))) - Vec{0, kEyesOffNeck.y, 0};
    out.at.x += std::copysign(kPeek * Smooth(twist), g_yaw);
    float inward = (-WindowSide(player) * g_yaw - kAheadFrom) / (kSeated.turn - kAheadFrom);
    out.at.z += kAhead * Smooth(std::clamp(inward, 0.0f, 1.0f));
    return out;
}

// the view on that neck, the eyes swinging about it as it turns
Place Look(const Place& neck) {
    Place view = neck * TurnedBy(g_yaw, g_pitch, 0);
    view.at = view.at + Turned(view, kEyesOffNeck);
    return view;
}

// back into what the neck allows, the keys and the road ahead first
void SettleHead(uint32_t player, Body kind, float speed, float seconds) {
    g_untouched += seconds;
    float window = WindowSide(player);
    if (kind == Body::kInSeat) {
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
    const Neck& most = kind == Body::kInSeat ? kSeated : kLimp;
    float left = kind == Body::kInSeat && window < 0 ? kToWindow : most.turn;
    float right = kind == Body::kInSeat && window > 0 ? kToWindow : most.turn;
    g_yaw = std::clamp(g_yaw, -left, right);
    g_pitch = std::clamp(g_pitch, -most.down, most.up);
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

bool ByHead() { return FirstPerson() && !OnFeet(R32(SYM_Player)); }

void TurnHead(double mouse_yaw) {
    float turned = float(mouse_yaw) + GF(SYM_Camera + kTurned);
    g_yaw += turned;
    if (std::abs(turned) > 1e-5f) g_untouched = 0;
}

void NodHead(bool level) {
    uint32_t at = SYM_Camera + XDK_Camera_Pitch;
    float down = R8(SYM_Camera + XDK_Camera_Flags) & kPitchSet ? 0.0f : GF(at);
    WF(at, 0);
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
    if (!FirstPerson()) {
        g_shown = false;
        left = 0;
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
        Place neck = body * (seated ? SeatedNeck(player, anims, seconds, changed) : LimpNeck(anims));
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
        SettleHead(player, kind, speed, seconds);
        view = Look(neck);
        if (!seated) view.at = ClearEyes(ctx, neck.at, view.at);
    }
    if (changed && g_shown) {
        off = Inverse(view) * g_view;
        left = 1;
    }
    last_kind = kind;
    if (left > 0) {
        left = std::max(left - seconds / kSettle, 0.0f);
        view = view * Mix(Place{}, off, Smooth(left));
    }
    if (kind != Body::kOnFeet || left > 0) WritePlace(SYM_FrameCamera, SYM_FrameCamera + kFrameRows, view);
    g_view = view;
    g_shown = true;
}

}  // namespace sr
