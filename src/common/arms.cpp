// FIRST PERSON: walking and running swing the arms off the gun, so they keep the grip the game's standing animations
// have on it. Upper arms still reach for the shoulders, and a left hand that isn't on the gun is left alone
#include "common/arms.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "common/gun_view.h"
#include "common/sights.h"
#include "common/steering_wheel.h"
#include "common/swim.h"

using namespace kernel;

namespace sr {
namespace {

// anim player: 3x4 rows then place, first what the skin turns by, then the bones off the body's middle
constexpr uint32_t kBones = 0xC00;
constexpr uint32_t kBoneSize = 0x30;
constexpr uint32_t kBonePlace = 0x24;
// a human's model
constexpr uint32_t kAnimGroup = 0;  // by the weapon in hand
constexpr uint32_t kAnimSet = 4;    // its rig's
constexpr uint32_t kPalette = 0xE20;
// AnimSlots
constexpr uint32_t kSlotSize = 0x30;
constexpr uint32_t kSlotAnim = 0x10;
constexpr uint32_t kSlots = 0x1000;
// an anim
constexpr uint32_t kAnimFlags = 0xC;
constexpr uint32_t kNoKeys = 2;  // a flag
constexpr uint32_t kAnimKeys = 0x18;
// anim states
constexpr uint32_t kStand = 0;
constexpr uint32_t kStandReady = 0x3E;
constexpr uint32_t kAttack = 0x159;  // the first of an action's are 0xE3
// anim groups, the first is the AK's
constexpr uint32_t kRifles = 1;
constexpr uint32_t kSnipers = 11;
constexpr uint32_t kBats = 15;

// bones, the same on every human rig
constexpr uint32_t kGrip = 33;  // in the right hand
constexpr uint32_t kLeftGrip = 29;
struct Joint {
    uint32_t bone, parent;
};
// from the clavicles out, parents first
constexpr Joint kJoints[] = {{11, 8},  {16, 11}, {19, 16}, {21, 19}, {23, 21}, {45, 21}, {25, 23}, {27, 25}, {28, 25},
                             {30, 25}, {35, 27}, {36, 28}, {37, 30}, {13, 8},  {18, 13}, {20, 18}, {22, 20}, {24, 22},
                             {46, 22}, {26, 24}, {31, 26}, {32, 26}, {34, 26}, {38, 31}, {39, 32}, {40, 34}, {33, 26}};
constexpr uint32_t kRigBones = 64;
constexpr uint32_t kPelvis = 1;
constexpr uint32_t kChest = 8;
constexpr uint32_t kNeck = 12;
constexpr uint32_t kCollars[] = {11, 13};
// what stays straight on an upright body: back, shoulders, neck, jewellery, hood and the back and sides of a coat
constexpr uint32_t kTorso[] = {2, 5, 8, 11, 12, 13, 47, 48, 49, 54, 57, 59, 62};
constexpr float kShoulders = 0.12f;  // metres under the neck
constexpr float kReach = 0.98f;  // of a straight arm
constexpr float kHighestHand = -0.08f;  // metres over the neck of the view, so none crosses it
// on a steering wheel, radians to the right of its top. Past the ends of that the rim slides through the hand, or the
// wrist would fold over
constexpr float kOnWheel = 0.9f;
constexpr float kOnWheelEnds[] = {-0.1f, 1.3f};
constexpr float kOverRim[] = {0.2f, 1.3f};  // radians the palm goes over the rim
constexpr float kAslant = 0.4f;  // of the way across the rim his forearm goes, that his hand does too
constexpr float kFrontElbow = -0.35f;  // of the way out to the side, for the hand under a barrel
constexpr float kForearmTwists[] = {0.5f, 0.75f};  // of the hand's, halfway along it and at the sleeve
constexpr uint32_t kPasses = 3;
constexpr float kStretch[] = {1.7f, 1.95f};  // of an arm, as far as it steers and too far
// shoulder, halfway, elbow, halfway, sleeve, wrist, then the fingers
constexpr uint32_t kArmBones = 12;
constexpr uint32_t kElbow = 2;
constexpr uint32_t kForearm = 3;
constexpr uint32_t kWrist = 5;
constexpr uint32_t kIndex = 6;
constexpr uint32_t kFingers = 7;  // the other three move as one
constexpr uint32_t kThumb = 8;
constexpr uint32_t kTips = 3;  // from a digit to its outer half
constexpr uint32_t kLeft[kArmBones] = {16, 19, 21, 23, 45, 25, 27, 28, 30, 35, 36, 37};
constexpr uint32_t kRight[kArmBones] = {18, 20, 22, 24, 46, 26, 31, 32, 34, 38, 39, 40};

// metres from the barrel's line, a left hand on the gun and one that isn't
constexpr float kOnGun = 0.18f;
constexpr float kOffGun = 0.3f;
constexpr float kBarrel = 0.7f;
constexpr Vec kFromBelow = {0, -0.08f, 0};  // off the shoulder, keeps a straight arm's upper half out of view
constexpr float kDropElbow = 0.6f;  // radians at most, keeps elbows under the view with a long gun
constexpr float kOwnElbow = 0.6f;  // of an idle's turn that his wrist takes and the elbow doesn't
constexpr float kRegrip = 0.25f;   // radians his fingers open while the gun turns in them
// with something to swing the arms come from further to the side and up, metres, and a handle runs slanted through the
// palm, radians. Square to it the wrist would bend over
constexpr float kElbowsOut = 0.15f;
constexpr float kElbowsUp = 0.1f;
constexpr float kShoulderAlong = 0.8f;  // of how far a meal is off his face, more would show it
constexpr float kArmTurns = 0.7f;  // of how far a meal is turned
constexpr float kSlant = 0.44f;
// Swimming, his hands are this much higher and further ahead than the game's, which stay under the view. Treading
// water, then lying on his front with the neck that far ahead
constexpr Vec kStrokes[] = {{0, 0.24f, 0.36f}, {0, 0.17f, 0.36f}};
constexpr float kLies = 0.35f;
constexpr Vec kStrokeFrom = {0, 0.05f, 0.26f};  // his shoulders
constexpr float kStrokeTurns = 0.4f;  // of the way his hand stays turned as the game has it, the rest goes along
// metres from the food, a left hand on it and one that isn't
constexpr float kOnFood = 0.07f;
constexpr float kOffFood = 0.2f;
constexpr float kToHandle = 0.085f;  // metres from the wrist
constexpr float kMostBent = 0.6f;  // a wrist in a reload or at a car door

constexpr Fingers kFist = {1.55f, 3.35f, 1.55f, 3.1f, {0.97f, 0.2f, 0.14f}, {0.5f, 0.2f, -0.84f}};
constexpr Fingers kSlideGrip = {0.5f, 0.69f, 0.49f, 0.94f, {0.44f, 0.86f, -0.27f}, {0.96f, 0.24f, -0.13f}};
constexpr Vec kLeftAway = {-0.2f, -0.32f, -0.1f};  // where a left hand that works on a short gun comes from
// an open hand with the index finger straight for a gun to spin on, thumb up. The mesh has that finger bent, less than
// 0 undoes it
constexpr Fingers kPointing = {0.3f, 1.0f, -0.49f, -0.86f, {0.4f, 0.15f, 0.9f}, {0.35f, 0.05f, 0.94f}};
// palm up for something to land in
constexpr Fingers kOpen = {0.3f, 0.75f, 0.12f, 0.5f, {0.55f, 0.35f, 0.75f}, {0.6f, 0.2f, 0.75f}};
constexpr Vec kThumbOut = {-0.5f, 0.9f, 1.2f};
constexpr float kThroughHole = 0.066f;  // metres from its knuckle
// around a rim, then metres from the wrist to its middle, along the hand and out of the palm. By how thick the rim is,
// the cars have 15 to 52 mm. The thumbs are close to those the game's animations have on a gun
struct RimGrip {
    Fingers closed;
    float along, palm;
};
constexpr RimGrip kThinGrip = {
    {0.95f, 2.37f, 0.91f, 2.39f, {0.92f, 0.02f, 0.38f}, {0.98f, -0.15f, -0.12f}}, 0.079f, 0.003f};
constexpr RimGrip kThickGrip = {
    {0.8f, 1.13f, 0.47f, 0.94f, {0.78f, 0.57f, 0.24f}, {0.94f, 0.31f, -0.16f}}, 0.085f, 0.027f};
constexpr float kThin = 0.02f;
constexpr float kThick = 0.05f;
constexpr float kThicknesses[] = {0.015f, 0.052f};
constexpr float kThumbAhead = 0.053f;  // metres along the rim to where the thumb crosses it
constexpr float kThumbLean = 14.5f;    // into the palm for each metre the rim goes that way by then
constexpr float kMostLean = 0.25f;
constexpr float kCloseFist = 3.0f;  // closed a third of the way into a sprint

// a standing animation's arms, off the grip
struct Hold {
    bool known = false;
    Place bones[kRigBones];
};

// the game's rows are as long as the body is large, and it shrinks anyone tall in a seat to fit (8244C468)
Place Bone(uint32_t anims, uint32_t bone) {
    uint32_t at = anims + kBones + bone * kBoneSize;
    Place posed = ReadPlace(at + kBonePlace, at);
    for (Vec& row : posed.row) row = Unit(row);
    return posed;
}

float RowSize(uint32_t anims, uint32_t bone, uint32_t row) {
    return Length(ReadVec(anims + kBones + bone * kBoneSize + row * 12));
}

// where the bone is on the unposed mesh, at the body's size
Vec Rest(uint32_t anims, uint32_t bone) {
    Place posed = Bone(anims, bone);
    return Unturned(posed, posed.at - ReadVec(anims + bone * kBoneSize + kBonePlace));
}

void WriteSkin(uint32_t anims, uint32_t palette, uint32_t bone, Place posed) {
    posed.at = posed.at - Turned(posed, Rest(anims, bone));
    for (uint32_t i = 0; i < 3; i++) posed.row[i] = posed.row[i] * RowSize(anims, bone, i);
    uint32_t at = palette + bone * kBoneSize;
    WritePlace(at + kBonePlace, at, posed);
}

// the turn that takes a onto b, unit both
Place Between(Vec a, Vec b) {
    Vec axis = Cross(a, b);
    float c = Dot(a, b);
    float k = 1 / std::max(1 + c, 1e-3f);
    auto turned = [&](Vec v) { return v * c + Cross(axis, v) + axis * (Dot(axis, v) * k); };
    return {{}, {turned({1, 0, 0}), turned({0, 1, 0}), turned({0, 0, 1})}};
}

Place FromQuaternion(uint32_t at) {
    float x = GF(at), y = GF(at + 4), z = GF(at + 8), w = GF(at + 12);
    return {{},
            {{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
             {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
             {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}}};
}

// the first frame of a weapon group's animation for the state
Hold ReadHold(PPCContext& ctx, uint32_t model, uint32_t anims, uint32_t group, uint32_t state) {
    static const uint32_t out = mem::AllocSystem(16);
    Hold hold;
    uint32_t slot = uint32_t(CallGuest(ctx, SYM_AnimSet_Slot, {R32(model + kAnimSet), group, state}));
    if (slot >= kSlots) return hold;
    uint32_t handle = R32(SYM_AnimSlots + slot * kSlotSize + kSlotAnim);
    uint32_t anim = uint32_t(CallGuest(ctx, SYM_Anim_Find, {handle}));
    if (!anim || !R32(anim + kAnimKeys) || (R32(anim + kAnimFlags) & kNoKeys)) return hold;
    for (const Joint& joint : kJoints) {
        CallGuest(ctx, SYM_Anim_BoneTurn, {anim, out, joint.bone, 0});
        Place turn = FromQuaternion(out);
        CallGuest(ctx, SYM_Anim_BoneMove, {anim, out, joint.bone, 0});
        turn.at = Rest(anims, joint.bone) - Rest(anims, joint.parent) + ReadVec(out) * RowSize(anims, kChest, 0);
        hold.bones[joint.bone] = hold.bones[joint.parent] * turn;
    }
    Place off_grip = Inverse(hold.bones[kGrip]);
    for (const Joint& joint : kJoints) hold.bones[joint.bone] = off_grip * hold.bones[joint.bone];
    hold.bones[kChest] = off_grip;
    hold.known = true;
    return hold;
}

struct Holds {
    Hold carry, fire;
};

const Holds& StandingHolds(PPCContext& ctx, uint32_t model, uint32_t anims) {
    static uint32_t last_set = 0;
    static uint32_t last_group = 0;
    static float last_size = 0.0f;
    static Holds holds;
    float size = RowSize(anims, kChest, 0);
    uint32_t group = R32(model + kAnimGroup);
    bool same = R32(model + kAnimSet) == last_set && group == last_group;
    same = same && std::abs(size - last_size) < 0.0001f;
    if (!same || !holds.carry.known || !holds.fire.known) {
        last_set = R32(model + kAnimSet);
        last_group = group;
        last_size = size;
        // a sniper's own has the left forearm come up from straight below, which folds the wrist
        uint32_t ready = group == kSnipers ? kRifles : group;
        // a bat is in both hands only as he swings it
        uint32_t state = group == kBats ? kAttack : kStandReady;
        holds = {ReadHold(ctx, model, anims, group, kStand), ReadHold(ctx, model, anims, ready, state)};
    }
    return holds;
}

// two poses mixed bone by bone leave a forearm short and pointing past its hand. This makes it whole again and lines it
// up with the wrist, which stays
void JoinForearm(uint32_t anims, const uint32_t (&arm)[kArmBones], Place (&bones)[kArmBones]) {
    Vec rest = Rest(anims, arm[kElbow]);
    Vec whole = Rest(anims, arm[kWrist]) - rest;
    float size = RowSize(anims, arm[kElbow], 0);
    Vec wrist = bones[kWrist].at;
    Vec along = Unit(wrist - bones[kElbow].at);
    Vec elbow = wrist - along * (Length(whole) * size);
    Vec moved = elbow - bones[kElbow].at;
    for (uint32_t i = 0; i < kElbow; i++) bones[i].at = bones[i].at + moved;
    for (uint32_t i = kElbow; i < kWrist; i++) {
        bones[i] = Between(Unit(Turned(bones[i], Unit(whole))), along) * bones[i];
        bones[i].at = elbow + along * (Length(Rest(anims, arm[i]) - rest) * size);
    }
}

// turned that far to straight down, no further
Vec Lowered(Vec way, float by) {
    float angle = std::min(by, std::acos(std::clamp(-way.y, -1.0f, 1.0f)));
    return way * std::cos(angle) + Unit(Vec{0, -1, 0} + way * way.y) * std::sin(angle);
}

// lowers a whole arm about its knuckles, so the wrist stays as it was
void LowerArm(Place (&bones)[kArmBones], float by) {
    Vec knuckles = bones[kFingers].at;
    Vec way = Unit(bones[kElbow].at - bones[kWrist].at);
    Place turn = Between(way, Lowered(way, by));
    turn.at = knuckles - Turned(turn, knuckles);
    for (Place& bone : bones) bone = turn * bone;
}

// a wrist bent too far straightens about the knuckles and the arm moves along, or it looks broken up close
void EaseWrist(Place (&bones)[kArmBones], float share) {
    Vec wrist = bones[kWrist].at;
    Vec knuckles = bones[kFingers].at;
    Vec along = Unit(wrist - bones[kElbow].at);
    Vec hand = Unit(knuckles - wrist);
    float bent = std::acos(std::clamp(Dot(along, hand), -1.0f, 1.0f));
    if (bent <= kMostBent) return;
    Place turn = Between(hand, Unit(Mix(hand, along, (1 - kMostBent / bent) * share)));
    turn.at = knuckles - Turned(turn, knuckles);
    for (uint32_t i = kWrist; i < kArmBones; i++) bones[i] = turn * bones[i];
    Vec moved = bones[kWrist].at - wrist;
    for (uint32_t i = 0; i < kWrist; i++) bones[i].at = bones[i].at + moved;
}

// drops the elbow about the wrist or straightens the arm, turns the upper arm to the shoulder and writes the skin
void WriteArm(uint32_t anims, uint32_t palette, const uint32_t (&arm)[kArmBones], Place (&bones)[kArmBones],
              float drop, float straight) {
    Vec elbow = bones[kElbow].at;
    Vec wrist = bones[kWrist].at;
    Vec shoulder = Bone(anims, arm[0]).at + kFromBelow * straight;
    if (drop > 0 || straight > 0) {
        Vec way = Unit(elbow - wrist);
        Vec lower = Lowered(way, drop);
        Place bend = Between(way, Unit(Mix(lower, Unit(shoulder - wrist), straight)));
        bend.at = wrist - Turned(bend, wrist);
        for (uint32_t i = 0; i < kWrist; i++) bones[i] = bend * bones[i];
    }
    elbow = bones[kElbow].at;
    Place turn = Between(Unit(bones[0].at - elbow), Unit(shoulder - elbow));
    turn.at = elbow - Turned(turn, elbow);
    for (uint32_t i = 0; i < kElbow; i++) bones[i] = turn * bones[i];

    for (uint32_t i = 0; i < kArmBones; i++) WriteSkin(anims, palette, arm[i], bones[i]);
}

// brings an arm to another shoulder and its hand to a place, on_gun as that turns it and not as the forearm does.
// Returns how far short of it the hand stays
Vec ReachArm(Place (&bones)[kArmBones], Vec shoulder, const Place& hand, float on_gun, Vec out) {
    Vec elbow = bones[kElbow].at;
    Vec wrist = bones[kWrist].at;
    float upper = Length(elbow - bones[0].at);
    float lower = Length(wrist - elbow);
    Vec way = Unit(hand.at - shoulder);
    float far = std::clamp(Length(hand.at - shoulder), std::abs(upper - lower) + 0.01f, (upper + lower) * kReach);
    float along = (far * far + upper * upper - lower * lower) / (2 * far);
    // the elbow goes out the way the pose has it, or down and out under a gun
    Vec bow = Mix(Unit(elbow - shoulder), out, on_gun);
    bow = Unit(bow - way * Dot(bow, way));
    Vec new_elbow = shoulder + way * along + bow * std::sqrt(std::max(upper * upper - along * along, 0.0f));
    Vec new_wrist = shoulder + way * far;
    auto move = [&](uint32_t from, uint32_t to, Vec a, Vec b, Vec new_a, Vec new_b) {
        Place turn = Between(Unit(b - a), Unit(new_b - new_a));
        turn.at = new_a - Turned(turn, a);
        for (uint32_t i = from; i < to; i++) bones[i] = turn * bones[i];
    };
    Vec from = bones[0].at;
    move(kElbow, kArmBones, elbow, wrist, new_elbow, new_wrist);
    move(0, kElbow, from, elbow, shoulder, new_elbow);
    Place held = Mix(bones[kWrist], hand, on_gun);
    held.at = new_wrist;
    Place turn = held * Inverse(bones[kWrist]);
    for (uint32_t i = kWrist; i < kArmBones; i++) bones[i] = turn * bones[i];
    return new_wrist - hand.at;
}

// turns a hand towards its thumb about what it holds
void SlantHand(Place (&bones)[kArmBones], float by) {
    Vec wrist = bones[kWrist].at;
    Vec thumb = bones[kWrist].row[2];
    Vec fingers = bones[kFingers].at - wrist;
    fingers = Unit(fingers - thumb * Dot(fingers, thumb));
    Place turn = Between(fingers, fingers * std::cos(by) + thumb * std::sin(by));
    Vec handle = wrist + fingers * kToHandle;
    turn.at = handle - Turned(turn, handle);
    for (uint32_t i = kWrist; i < kArmBones; i++) bones[i] = turn * bones[i];
}

// takes a whole arm to where its hand is, thumb up and forward along the forearm
void RunArm(Place (&bones)[kArmBones], const Place& hand, float share) {
    const Place& wrist = bones[kWrist];
    Vec along = Unit(wrist.at - bones[kElbow].at);
    Vec side = Unit(Cross(wrist.row[2], along));  // forward on a hand is its thumb's side
    Place now{wrist.at, {side, Cross(along, side), along}};
    Place move = Mix(now, hand, share) * Inverse(now);
    for (Place& bone : bones) bone = move * bone;
}

// on the unposed mesh a hand's forward is its thumb's side
void Curl(uint32_t anims, const uint32_t (&arm)[kArmBones], Place (&bones)[kArmBones], const Fingers& to,
          float share) {
    if (share <= 0) return;
    Vec wrist = Rest(anims, arm[kWrist]);
    auto rest = [&](uint32_t i) { return Rest(anims, arm[i]) - wrist; };
    Vec along = rest(kFingers);
    along = Unit({along.x, along.y, 0});
    Vec palm = {along.x < 0 ? -along.y : along.y, -std::abs(along.x), 0};
    auto curled = [&](float angle) {
        Place half = Between(along, along * std::cos(angle / 2) + palm * std::sin(angle / 2));
        return half * half;  // Between can't turn right round
    };
    auto close = [&](uint32_t digit, Place inner, Place outer) {
        inner.at = rest(digit);
        outer.at = inner.at + Turned(inner, rest(digit + kTips) - rest(digit));
        bones[digit] = Mix(bones[digit], bones[kWrist] * inner, share);
        bones[digit + kTips] = Mix(bones[digit + kTips], bones[kWrist] * outer, share);
    };
    close(kFingers, curled(to.knuckles), curled(to.curled));
    close(kIndex, curled(to.index), curled(to.index_curled));

    Vec thumb = Unit(rest(kThumb + kTips) - rest(kThumb));
    auto turned = [&](Vec v) { return Between(thumb, Unit(along * v.x + palm * v.y + Vec{0, 0, v.z})); };
    close(kThumb, turned(to.thumb), turned(to.thumb_tip));
}

// takes a hand to a thing and closes it on that
void TakeHold(uint32_t anims, const uint32_t (&arm)[kArmBones], Place (&bones)[kArmBones], const Place& thing,
              const Grasp& grasp, float share) {
    Place turn = Mix(bones[kWrist], thing * grasp.wrist, share) * Inverse(bones[kWrist]);
    for (uint32_t i = kWrist; i < kArmBones; i++) bones[i] = turn * bones[i];
    Curl(anims, arm, bones, grasp.closed, share);
}

// three fingers let go that much, the thumb and index finger keep the gun
Fingers Opened(Fingers grip, float by) {
    grip.knuckles -= by * 0.4f;
    grip.curled -= by;
    return grip;
}

RimGrip GripOf(float thick) {
    float share = (std::clamp(thick, kThicknesses[0], kThicknesses[1]) - kThin) / (kThick - kThin);
    auto mix = [&](float a, float b) { return std::lerp(a, b, share); };
    const Fingers& thin = kThinGrip.closed;
    const Fingers& wide = kThickGrip.closed;
    Fingers closed = {mix(thin.knuckles, wide.knuckles), mix(thin.curled, wide.curled),
                      mix(thin.index, wide.index),       mix(thin.index_curled, wide.index_curled),
                      Mix(thin.thumb, wide.thumb, share), Mix(thin.thumb_tip, wide.thumb_tip, share)};
    return {closed, mix(kThinGrip.along, kThickGrip.along), mix(kThinGrip.palm, kThickGrip.palm)};
}

// the right hand on the rim, off the wheel, by the way its fingers go, out of its palm and to its thumb's side
struct HandOnRim {
    Vec fingers, palm, thumb;
    Place wrist;
};

// a right wrist at 0, by the way its fingers go, out of its palm and to its thumb's side
Place TurnedHand(uint32_t anims, Vec fingers, Vec palm, Vec thumb) {
    // the unposed one points down to the side
    Vec rest = Rest(anims, kRight[kFingers]) - Rest(anims, kRight[kWrist]);
    rest = Unit({rest.x, rest.y, 0});
    return {{}, {fingers * rest.x + palm * rest.y, fingers * rest.y - palm * rest.x, thumb}};
}

// the right wrist on the gun with his index finger through the trigger hole from the right, thumb up. The palm is to
// the back, where the grip swings into it
Place FingerThrough(uint32_t anims, Vec hole) {
    Vec fingers = {-1, 0, 0};
    Place wrist = TurnedHand(anims, fingers, {0, 0, -1}, {0, 1, 0});
    Vec knuckle = Rest(anims, kRight[kIndex]) - Rest(anims, kRight[kWrist]);
    wrist.at = hole - fingers * kThroughHole - Turned(wrist, knuckle);
    return wrist;
}

// it follows the way his forearm goes, turning about the rim, with its thumb up along that
HandOnRim OnRim(uint32_t anims, float on, const RimCut& cut, Vec forearm) {
    float s = std::sin(on), c = std::cos(on);
    Vec out = {s, c, 0};
    Vec up = {-c, s, 0};
    float over = std::clamp(std::atan2(Dot(forearm, out), forearm.z), kOverRim[0], kOverRim[1]);
    HandOnRim hand;
    hand.fingers = Unit(Vec{0, 0, std::cos(over)} + out * std::sin(over) + up * (Dot(forearm, up) * kAslant));
    hand.thumb = Unit(up - hand.fingers * Dot(up, hand.fingers));
    hand.palm = Cross(hand.fingers, hand.thumb);
    RimGrip grip = GripOf(cut.thick);
    hand.wrist = TurnedHand(anims, hand.fingers, hand.palm, hand.thumb);
    hand.wrist.at = cut.at - hand.fingers * grip.along - hand.palm * grip.palm;
    return hand;
}

// the thumb leans after a rim that bends away from it, as a whole and no further than a real one
Fingers CloseOnRim(const HandOnRim& hand, float on, const RimCut& cut) {
    float radius = std::hypot(cut.at.x, cut.at.y);
    Vec bends = CutRim(on - kThumbAhead / radius).at - cut.at;
    float lean = std::clamp(Dot(bends, hand.palm) * kThumbLean, -kMostLean, kMostLean);
    Fingers closed = GripOf(cut.thick).closed;
    closed.thumb.y += lean;
    closed.thumb_tip.y += lean;
    return closed;
}

// a forearm turns along its length with the hand, or all of it is at the wrist
void TwistForearm(Place (&bones)[kArmBones], float share) {
    Vec elbow = bones[kElbow].at;
    Vec along = Unit(bones[kWrist].at - elbow);
    auto twist = [&](const Place& bone) {
        Vec from = bones[kElbow].row[2] - along * Dot(bones[kElbow].row[2], along);
        Vec to = bone.row[2] - along * Dot(bone.row[2], along);
        return std::atan2(Dot(along, Cross(from, to)), Dot(from, to));
    };
    float hand = twist(bones[kWrist]);
    for (uint32_t i = kForearm; i < kWrist; i++) {
        float angle = (hand * kForearmTwists[i - kForearm] - twist(bones[i])) * share;
        float c = std::cos(angle), s = std::sin(angle);
        auto turned = [&](Vec v) { return v * c + Cross(along, v) * s + along * (Dot(along, v) * (1 - c)); };
        Place turn{{}, {turned({1, 0, 0}), turned({0, 1, 0}), turned({0, 0, 1})}};
        turn.at = elbow - Turned(turn, elbow);
        bones[i] = turn * bones[i];
    }
}

// an elbow bends one way only. This turns the upper arm and the elbow so it does, what is left of a hand's turn goes
// along the forearm
void SquareElbow(uint32_t anims, const uint32_t (&arm)[kArmBones], Place (&bones)[kArmBones]) {
    Vec upper = Unit(bones[kElbow].at - bones[0].at);
    Vec lower = Unit(bones[kWrist].at - bones[kElbow].at);
    Vec hinge = Unit(Cross(upper, lower));
    auto square = [&](uint32_t from, uint32_t to, Vec along) {
        Vec rest = Unit(Rest(anims, arm[to]) - Rest(anims, arm[from]));
        Vec across = Unit({rest.y, -rest.x, 0});  // the hinge on the unposed mesh
        Place unposed{{}, {rest, across, Cross(rest, across)}};
        return Place{{}, {along, hinge, Cross(along, hinge)}} * Inverse(unposed);
    };
    Place turned = square(0, kElbow, upper);
    for (uint32_t i = 0; i < kElbow; i++) std::copy(turned.row, turned.row + 3, bones[i].row);
    turned = square(kElbow, kWrist, lower);
    std::copy(turned.row, turned.row + 3, bones[kElbow].row);
}

float OnGun(const Place& gun, Vec wrist) {
    Vec off = Unturned(gun, wrist - gun.at);
    off.z -= std::clamp(off.z, 0.0f, kBarrel);
    return std::clamp((kOffGun - Length(off)) / (kOffGun - kOnGun), 0.0f, 1.0f);
}

}  // namespace

Place OffReady(PPCContext& ctx, uint32_t model, uint32_t anims) {
    const Hold& fire = StandingHolds(ctx, model, anims).fire;
    if (!fire.known) return {};
    Place ready = Bone(anims, kChest) * Inverse(fire.bones[kChest]);
    Place grip = Bone(anims, kGrip);
    Vec moved = grip.at - ready.at;
    ready.at = grip.at = {};
    grip = grip * Inverse(ready);
    grip.at = moved;
    return grip;
}

void PoseArms(PPCContext& ctx, uint32_t model, uint32_t anims, const Place& eyes, const Place& gun,
              const Place& held, const Place& prop) {
    const Holds& holds = StandingHolds(ctx, model, anims);
    const Hold& carry = holds.carry;
    const Hold& fire = holds.fire;
    float steady = carry.known && fire.known ? GunHeld() : 0.0f;
    float spins = GunSpinning();

    Place move = eyes * held * Inverse(eyes * gun);
    Place grip = move * Bone(anims, kGrip);
    auto posed = [&](uint32_t bone, float share) {
        Place standing = grip * Mix(carry.bones[bone], fire.bones[bone], share);
        return Mix(move * Bone(anims, bone), standing, steady);
    };
    // a gun carried in one hand is fired in one too
    float on_gun = BareHands() ? 0.0f : OnGun(eyes * held, posed(kLeft[kWrist], 0).at);
    uint32_t melee = MeleeHands();
    if (melee) on_gun = melee == 2 ? 1.0f : 0.0f;
    on_gun *= 1 - GunLetGo();
    // the firing hold has the left hand up against a long gun, the carry leaves it well under
    float firing = std::max({GunFiring(), GunAimed(), melee == 2 ? 1.0f : on_gun});
    Place left[kArmBones], right[kArmBones];
    float busy = OnGun(eyes * gun, Bone(anims, kLeft[kWrist]).at);
    float handled = GunHandled() * (1 - on_gun);
    static float last_handled = 0.0f;
    static Place working[kArmBones];  // the left arm off the gun, it leaves as it is
    if (handled >= last_handled) {
        for (uint32_t i = 0; i < kArmBones; i++) working[i] = Inverse(eyes * gun) * Bone(anims, kLeft[i]);
    }
    Place left_wrist = GunLeftHand().wrist;
    if (GunLeftHand().passes) {
        Place hand[kArmBones];
        for (uint32_t i = 0; i < kArmBones; i++) {
            hand[i] = Inverse(eyes * held) * posed(kRight[i], firing);
            hand[i].at = hand[i].at + HandShift(true);
        }
        SlantHand(hand, kSlant);
        left_wrist = left_wrist * Mirrored(hand[kWrist]);
    }
    Place onto_it = left_wrist * Inverse(working[kWrist]);
    last_handled = handled;
    for (uint32_t i = 0; i < kArmBones; i++) {
        // a hand busy with the gun goes along with it
        left[i] = Mix(move * Bone(anims, kLeft[i]), Bone(anims, kLeft[i]), GunHeld());
        if (handled > 0) {
            left[i] = eyes * held * onto_it * working[i];
            left[i].at = left[i].at + Turned(eyes, kLeftAway * (1 - handled));
        }
        right[i] = posed(kRight[i], firing);
    }
    if (FreeHandHangs() && carry.known) {
        // the game's swings throw the free hand up into the view, it hangs down as he stands instead
        Place hangs = Bone(anims, kChest) * Inverse(carry.bones[kChest]);
        for (uint32_t i = 0; i < kArmBones; i++) left[i] = hangs * carry.bones[kLeft[i]];
    }
    RunArm(left, eyes * RunningHand(false), GunSprint());
    float fist = std::min(GunSprint() * kCloseFist, 1.0f);
    Curl(anims, kLeft, left, kFist, fist);
    Curl(anims, kLeft, left, melee ? kOpen : kSlideGrip, (melee ? 1.0f : GunLeftHand().on_slide) * handled);
    Curl(anims, kLeft, left, melee == 2 ? LeftFingers() : RightFingers(), GunLeftHand().closed * handled);
    if (BareHands()) {
        RunArm(right, eyes * RunningHand(true), GunSprint());
        Curl(anims, kRight, right, kFist, fist);
    } else {
        Curl(anims, kRight, right, Opened(RightFingers(), GunTurning() * kRegrip), GunGripped());
        Curl(anims, kRight, right, kOpen, HandOpen());
    }
    Vec grip_shift = Turned(eyes * held, HandShift(true)) * (GunGripped() * (1 - spins));
    for (Place& bone : right) bone.at = bone.at + grip_shift;
    if (spins > 0) {
        Place pointing = Mix(right[kWrist], eyes * held * FingerThrough(anims, TriggerHole()), spins);
        Place move_hand = pointing * Inverse(right[kWrist]);
        for (uint32_t i = kWrist; i < kArmBones; i++) right[i] = move_hand * right[i];
        // open before the gun leaves the palm, closed once it is back there. The thumb goes round behind the grip
        Fingers open = kPointing;
        open.thumb = Mix(open.thumb, kThumbOut, std::min(3 * (1 - spins), 1.0f));
        open.thumb_tip = Mix(open.thumb_tip, kThumbOut, std::min(3 * (1 - spins), 1.0f));
        Curl(anims, kRight, right, open, std::min(6 * spins, 1.0f));
    }
    Vec onto = Turned(eyes * held, HandShift(false)) * steady;
    for (uint32_t i = 0; i < kArmBones; i++) {
        Place on = Mix(posed(kLeft[i], firing), move * Bone(anims, kLeft[i]), GunWorked());
        on.at = on.at + onto;
        left[i] = Mix(left[i], on, on_gun);
    }
    Fingers around = Opened(LeftFingers(), GunTurning() * kRegrip);
    Curl(anims, kLeft, left, around, on_gun * steady * std::lerp(1.0f, busy, GunWorked()));
    const Meal& meal = MealHands();
    if (meal.held > 0) {
        if (meal.right) TakeHold(anims, kRight, right, move * prop, *meal.right, meal.held);
        if (meal.left) {
            // it comes to the food and leaves as the animation has it
            float off = Length((move * prop * meal.left->wrist).at - left[kWrist].at);
            float on = std::clamp((kOffFood - off) / (kOffFood - kOnFood), 0.0f, 1.0f);
            TakeHold(anims, kLeft, left, move * prop, *meal.left, on * meal.held);
        }
    }
    // from under the view, or the game's bent elbows come up into it
    for (bool right_one : {false, true}) {
        float works = handled > 0 ? 1.0f : 0.0f;
        if (right_one) works = std::max(spins, GunLooked() * kOwnElbow);
        if (Consumes()) works = 1;
        if (melee && (right_one || melee == 2)) works = steady;
        float from_below = std::max(GunSwung(), works);
        bool hangs = melee == 1 && !right_one && handled <= 0;
        if (from_below <= 0 || hangs) continue;
        const auto& arm = right_one ? kRight : kLeft;
        auto& bones = right_one ? right : left;
        float side = right_one ? 1.0f : -1.0f;
        Vec shoulder = Bone(anims, arm[0]).at;
        Vec out = Unit({side, -1.5f, 0});
        if (melee) {
            shoulder = shoulder + Vec{side * kElbowsOut, kElbowsUp, 0};
            out = Unit({right_one || melee == 2 ? side : 0, -1, 0});
            if (right_one || melee == 2) SlantHand(bones, kSlant * steady);
        }
        if (Consumes()) {
            // his elbow goes where the animation has it, or the wrist folds
            Vec wrist = Bone(anims, arm[kWrist]).at;
            Vec from = Bone(anims, arm[0]).at;
            Place turned = Mix(Place{}, Place{{}, {move.row[0], move.row[1], move.row[2]}}, kArmTurns);
            shoulder = Mix(shoulder, bones[kWrist].at + Turned(turned, from - wrist), kShoulderAlong);
            out = Unit(Turned(turned, Bone(anims, arm[kElbow]).at - from));
        }
        Place reach[kArmBones];
        std::copy(std::begin(bones), std::end(bones), reach);
        Vec missed = ReachArm(reach, shoulder, bones[kWrist], 1, out);
        ReachArm(reach, shoulder - missed, bones[kWrist], 1, out);
        if (melee || Consumes() || (!right_one && handled > 0)) SquareElbow(anims, arm, reach);
        if (melee || Consumes()) TwistForearm(reach, 1);
        else if (!right_one) TwistForearm(reach, handled);
        for (uint32_t i = 0; i < kArmBones; i++) bones[i] = Mix(bones[i], reach[i], from_below);
    }
    Vec stroke = Mix(kStrokes[0], kStrokes[1], std::clamp(Bone(anims, kNeck).at.z / kLies, 0.0f, 1.0f));
    for (bool right_one : {false, true}) {
        if (Swimming() <= 0) break;
        const auto& arm = right_one ? kRight : kLeft;
        auto& bones = right_one ? right : left;
        Place reach[kArmBones];
        for (uint32_t i = 0; i < kArmBones; i++) reach[i] = Bone(anims, arm[i]);
        Vec shoulder = reach[0].at;
        Vec out = Unit(reach[kElbow].at - shoulder);
        Place hand = reach[kWrist];
        hand.at = hand.at + stroke;
        ReachArm(reach, shoulder + kStrokeFrom, hand, kStrokeTurns, out);
        SquareElbow(anims, arm, reach);
        TwistForearm(reach, 1);
        for (uint32_t i = 0; i < kArmBones; i++) bones[i] = Mix(bones[i], reach[i], Swimming());
    }
    float reloads = GunReloads();
    JoinForearm(anims, kLeft, left);
    JoinForearm(anims, kRight, right);
    TwistForearm(left, reloads);
    uint32_t palette = R32(model + kPalette);
    float drop = melee ? 0.0f : on_gun * kDropElbow;
    LowerArm(left, drop * reloads);
    EaseWrist(left, reloads);
    WriteArm(anims, palette, kLeft, left, drop * (1 - reloads), 0);
    // the right elbow stays down while the left hand is off for a reload
    float down = std::lerp(on_gun, OnGun(eyes * held, (grip * carry.bones[kLeft[kWrist]]).at), reloads);
    // one hand holds the gun out on a straight arm to aim
    if (melee) down = 0;
    WriteArm(anims, palette, kRight, right, down * kDropElbow, GunAimed() * (1 - on_gun));
}

Vec PoseUpright(PPCContext& ctx, uint32_t model, uint32_t anims, const Place& own, const Upright& upright,
                const SteeringWheel& wheel, HeldGun& gun) {
    // everything off own
    float share = upright.share;
    Vec hips = Bone(anims, kPelvis).at;
    Vec to_rest = hips - Rest(anims, kPelvis);
    Vec back = Rest(anims, kNeck) - Rest(anims, kPelvis);
    Place body = Inverse(own) * upright.neck;
    Vec neck = body.at;
    // in a seat his back goes from the hips to the neck, as long as it takes, with the shoulders level on top
    Place seat;
    seat.row[1] = Unit(neck - hips);
    seat.row[0] = Unit(Cross(seat.row[1], body.row[2]));
    seat.row[2] = Cross(seat.row[0], seat.row[1]);
    float length = Length(neck - hips) / Length(back);
    body.at = body.at - Turned(body, Rest(anims, kNeck) + to_rest);
    auto straight = [&](uint32_t bone) {
        Vec off = Rest(anims, bone) - Rest(anims, kPelvis);
        seat.at = hips + Turned(seat, {off.x, off.y * length, off.z});
        float leans = std::clamp((back.y - off.y) / kShoulders - 1, 0.0f, 1.0f);
        return Mix(body * Place{Rest(anims, bone) + to_rest}, seat, upright.seated * leans);
    };
    Place bones[kRigBones];
    for (uint32_t i = 0; i < kRigBones; i++) {
        Place bone = Bone(anims, i);
        bones[i] = Mix(bone, body * bone, share * (1 - upright.seated));
    }
    for (uint32_t i : kTorso) bones[i] = Mix(Bone(anims, i), straight(i), share);

    Place move = gun.to * Inverse(gun.from);
    // both hands grip like on foot, the game's own from a seat hover off the gun
    uint32_t grip = gun.left ? kLeftGrip : kGrip;
    static const Hold none;
    const Hold& fire = gun.share > 0 ? StandingHolds(ctx, model, anims).fire : none;
    float both = fire.known ? CarGunBothHands() : 0.0f;
    // the hand that has it first, the gun stays in that one
    for (bool left : {gun.left, !gun.left}) {
        const auto& arm = left ? kLeft : kRight;
        Place reach[kArmBones];
        for (uint32_t i = 0; i < kArmBones; i++) reach[i] = Bone(anims, arm[i]);
        const Place& wrist = reach[kWrist];
        bool grips = left == gun.left;
        float steers = left ? 0.0f : wheel.held;
        EaseWrist(reach, share * (1 - std::max(gun.share, steers)));
        // the game's poses bring a gun up close to the hand on the wheel, which doesn't let go for it
        float near_gun = OnGun(gun.from, wrist.at) * (1 - steers);
        float on_gun = gun.share * (grips ? 1.0f : std::max(near_gun, both));
        Place hand = wrist;
        hand.at.y = std::min(hand.at.y, neck.y + kHighestHand);
        Place off_grip{Rest(anims, arm[kWrist]) - Rest(anims, grip)};
        if (!grips) off_grip = gun.left ? Mirrored(fire.bones[kLeft[kWrist]]) : fire.bones[kLeft[kWrist]];
        Place on = move * Bone(anims, grip) * off_grip;
        Vec onto = HandShift(grips);
        on.at = on.at + Turned(gun.to, {gun.left ? -onto.x : onto.x, onto.y, onto.z});
        Place chest = straight(kChest);
        Vec out = Unit(Turned(chest, {left ? -1.0f : 1.0f, -0.8f, 0}));
        Vec shoulder = Mix(reach[0].at, straight(arm[0]).at, share);
        // his body turns after the view, an arm on the gun would swing under it
        float holds = gun.share * (grips ? 1.0f : both);
        Place level = gun.eyes * Place{kEyesOffNeck * -1.0f - Rest(anims, kNeck)};
        shoulder = Mix(shoulder, (level * Place{Rest(anims, arm[0])}).at, holds);
        // palm up under a barrel, an elbow out to the side wrings the forearm
        float aside = grips ? 1.0f : kFrontElbow;
        out = Unit(Mix(out, Turned(level, Unit({left ? -aside : aside, -0.8f, 0})), holds));
        Fingers around_rim{};
        if (steers > 0) {
            Vec forearm = Unit(Unturned(wheel.at, wheel.at.at - shoulder));
            float spot = std::clamp(kOnWheel + wheel.turned, kOnWheelEnds[0], kOnWheelEnds[1]) - wheel.turned;
            RimCut cut = CutRim(spot);
            // where the elbow goes depends on the hand, and the other way round
            for (uint32_t pass = 0; pass < kPasses; pass++) {
                Place tried[kArmBones];
                std::copy(std::begin(reach), std::end(reach), tried);
                Place rim = wheel.at * OnRim(anims, spot, cut, forearm).wrist;
                Vec missed = ReachArm(tried, shoulder, rim, 1, out);
                ReachArm(tried, shoulder - missed, rim, 1, out);
                forearm = Unit(Unturned(wheel.at, tried[kWrist].at - tried[kElbow].at));
            }
            HandOnRim on_rim = OnRim(anims, spot, cut, forearm);
            around_rim = CloseOnRim(on_rim, spot, cut);
            Place rim = wheel.at * on_rim.wrist;
            float length = Length(reach[kElbow].at - reach[0].at) + Length(wrist.at - reach[kElbow].at);
            float far = Length(rim.at - shoulder) / length;
            steers *= std::clamp((kStretch[1] - far) / (kStretch[1] - kStretch[0]), 0.0f, 1.0f);
            steers *= steers * (3 - 2 * steers);
            hand = Mix(hand, rim, steers);
        }
        hand = Mix(hand, Mix(move * wrist, on, grips ? 1.0f : both), on_gun);
        float held = std::max(on_gun, steers);
        Vec missed = ReachArm(reach, shoulder, hand, held, out);
        // a barrel or a wheel can be out of reach from the seat, so that arm starts further ahead under the view
        float ahead = grips ? steers * (1 - on_gun) : std::max(both, steers);
        if (ahead > 0) ReachArm(reach, shoulder - missed * ahead, hand, held, out);
        // at a car door the game turns the sleeve against the hand
        TwistForearm(reach, share * (1 - on_gun));
        if (holds > 0) {
            // and the game's poses to each side roll it
            Place squared[kArmBones];
            std::copy(std::begin(reach), std::end(reach), squared);
            SquareElbow(anims, arm, squared);
            TwistForearm(squared, 1);
            for (uint32_t i = 0; i < kArmBones; i++) reach[i] = Mix(reach[i], squared[i], holds);
        }
        Curl(anims, arm, reach, around_rim, steers * (1 - on_gun));
        Curl(anims, arm, reach, grips ? kOnGrip : LeftFingers(), grips ? on_gun : on_gun * both);
        if (grips) {
            gun.to.at = gun.to.at + missed * on_gun;
            move = gun.to * Inverse(gun.from);
        }
        for (uint32_t i = 0; i < kArmBones; i++) bones[arm[i]] = reach[i];
    }
    uint32_t palette = R32(model + kPalette);
    for (uint32_t i = 0; i < kRigBones; i++) WriteSkin(anims, palette, i, bones[i]);
    return bones[kNeck].at;
}

void SplitArms(uint32_t anims, uint32_t palette, bool gun_in_left, bool arms) {
    auto joint = [&](uint32_t bone) {
        uint32_t at = palette + bone * kBoneSize;
        Place skin = ReadPlace(at + kBonePlace, at);
        for (Vec& row : skin.row) row = Unit(row);
        return skin.at + Turned(skin, Rest(anims, bone));
    };
    auto in = [](const uint32_t (&arm)[kArmBones], uint32_t bone) {
        return std::find(std::begin(arm), std::end(arm), bone) != std::end(arm);
    };
    bool both = CarGunBothHands() > 0;
    bool left_holds = gun_in_left || both;
    bool right_holds = !gun_in_left || both;
    Vec left = joint(kLeft[0]);
    Vec right = joint(kRight[0]);
    Vec middle = both ? joint(kNeck) : left_holds ? left : right;
    bool split = !arms || both;  // a single arm keeps nothing of the other shoulder
    for (uint32_t bone = 0; bone < kRigBones; bone++) {
        bool on_left = in(kLeft, bone);
        bool on_right = in(kRight, bone);
        bool holds = (on_left && left_holds) || (on_right && right_holds);
        if (holds == arms) continue;
        Vec to = middle;
        if (split && (on_left || bone == kCollars[0])) to = left;
        if (split && (on_right || bone == kCollars[1])) to = right;
        uint32_t at = palette + bone * kBoneSize;
        WritePlace(at + kBonePlace, at, {to, {}});
    }
}

}  // namespace sr
