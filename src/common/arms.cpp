// FIRST PERSON: walking and running swing the arms off the gun, so they keep the grip the game's standing animations
// have on it. Upper arms still reach for the shoulders, and a left hand that isn't on the gun is left alone
#include "common/arms.h"

#include <algorithm>
#include <cmath>
#include <functional>

#include "common/gun_view.h"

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

// bones, the same on every human rig
constexpr uint32_t kGrip = 33;  // in the right hand
struct Joint {
    uint32_t bone, parent;
};
// from the clavicles out, parents first
constexpr Joint kJoints[] = {{11, 8},  {16, 11}, {19, 16}, {21, 19}, {23, 21}, {45, 21}, {25, 23}, {27, 25}, {28, 25},
                             {30, 25}, {35, 27}, {36, 28}, {37, 30}, {13, 8},  {18, 13}, {20, 18}, {22, 20}, {24, 22},
                             {46, 22}, {26, 24}, {31, 26}, {32, 26}, {34, 26}, {38, 31}, {39, 32}, {40, 34}, {33, 26}};
constexpr uint32_t kRigBones = 64;
constexpr uint32_t kPelvis = 1;
constexpr uint32_t kNeck = 12;
// what stays straight on an upright body: back, shoulders, neck, jewellery, hood and the back and sides of a coat
constexpr uint32_t kTorso[] = {2, 5, 8, 11, 12, 13, 47, 48, 49, 54, 57, 59, 62};
constexpr float kReach = 0.98f;  // of a straight arm
constexpr float kHighestHand = -0.08f;  // metres over the neck of the view, so none crosses it
// shoulder, halfway, elbow, halfway, sleeve, wrist, then the fingers
constexpr uint32_t kArmBones = 12;
constexpr uint32_t kElbow = 2;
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

// radians the fingers turn at the knuckles and in all past the middle, the index finger's own, then the thumb's halves
// by how far they go along the hand, into the palm and to the thumb's side
struct Fingers {
    float knuckles, curled;
    float index, index_curled;
    Vec thumb, thumb_tip;
};
constexpr Fingers kFist = {1.55f, 3.35f, 1.55f, 3.1f, {0.97f, 0.2f, 0.14f}, {0.5f, 0.2f, -0.84f}};
constexpr Fingers kUnderBarrel = {0.66f, 1.15f, 0.52f, 1.05f, {0.8f, 0.27f, 0.53f}, {0.72f, 0.33f, 0.61f}};
constexpr Fingers kOnGrip = {0.77f, 2.09f, 0.02f, 1.01f, {0.95f, 0.18f, 0.22f}, {0.98f, 0.14f, -0.1f}};
constexpr float kCloseFist = 3.0f;  // closed a third of the way into a sprint

// a standing animation's arms, off the grip
struct Hold {
    bool known = false;
    Place bones[kRigBones];
};

Place Skin(uint32_t anims, uint32_t bone) {
    uint32_t at = anims + bone * kBoneSize;
    return ReadPlace(at + kBonePlace, at);
}

Place Bone(uint32_t anims, uint32_t bone) { return Skin(anims + kBones, bone); }

// where the bone is on the unposed mesh
Vec Rest(uint32_t anims, uint32_t bone) {
    Place posed = Bone(anims, bone);
    return Unturned(posed, posed.at - Skin(anims, bone).at);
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

// the first frame of the state's animation for the weapon in hand
Hold ReadHold(PPCContext& ctx, uint32_t model, uint32_t anims, uint32_t state) {
    static const uint32_t out = mem::AllocSystem(16);
    Hold hold;
    uint32_t slot = uint32_t(CallGuest(ctx, SYM_AnimSet_Slot, {R32(model + kAnimSet), R32(model + kAnimGroup), state}));
    if (slot >= kSlots) return hold;
    uint32_t handle = R32(SYM_AnimSlots + slot * kSlotSize + kSlotAnim);
    uint32_t anim = uint32_t(CallGuest(ctx, SYM_Anim_Find, {handle}));
    if (!anim || !R32(anim + kAnimKeys) || (R32(anim + kAnimFlags) & kNoKeys)) return hold;
    for (const Joint& joint : kJoints) {
        CallGuest(ctx, SYM_Anim_BoneTurn, {anim, out, joint.bone, 0});
        Place turn = FromQuaternion(out);
        CallGuest(ctx, SYM_Anim_BoneMove, {anim, out, joint.bone, 0});
        turn.at = Rest(anims, joint.bone) - Rest(anims, joint.parent) + ReadVec(out);
        hold.bones[joint.bone] = hold.bones[joint.parent] * turn;
    }
    Place off_grip = Inverse(hold.bones[kGrip]);
    for (const Joint& joint : kJoints) hold.bones[joint.bone] = off_grip * hold.bones[joint.bone];
    hold.known = true;
    return hold;
}

// drops the elbow about the wrist or straightens the arm, turns the upper arm to the shoulder and writes the skin
void WriteArm(uint32_t anims, uint32_t palette, const uint32_t (&arm)[kArmBones], Place (&bones)[kArmBones],
              float drop, float straight) {
    Vec elbow = bones[kElbow].at;
    Vec wrist = bones[kWrist].at;
    Vec shoulder = Bone(anims, arm[0]).at + kFromBelow * straight;
    if (drop > 0 || straight > 0) {
        Vec way = Unit(elbow - wrist);
        float angle = std::min(drop, std::acos(std::clamp(-way.y, -1.0f, 1.0f)));
        Vec lower = way * std::cos(angle) + Unit(Vec{0, -1, 0} + way * way.y) * std::sin(angle);
        Place bend = Between(way, Unit(Mix(lower, Unit(shoulder - wrist), straight)));
        bend.at = wrist - Turned(bend, wrist);
        for (uint32_t i = 0; i < kWrist; i++) bones[i] = bend * bones[i];
    }
    elbow = bones[kElbow].at;
    Place turn = Between(Unit(bones[0].at - elbow), Unit(shoulder - elbow));
    turn.at = elbow - Turned(turn, elbow);
    for (uint32_t i = 0; i < kElbow; i++) bones[i] = turn * bones[i];

    for (uint32_t i = 0; i < kArmBones; i++) {
        Place skin = bones[i];
        skin.at = skin.at - Turned(skin, Rest(anims, arm[i]));
        uint32_t at = palette + arm[i] * kBoneSize;
        WritePlace(at + kBonePlace, at, skin);
    }
}

// brings an arm to another shoulder, the hand stays where it is as far as it reaches
void ReachArm(Place (&bones)[kArmBones], Vec shoulder, float highest) {
    Vec elbow = bones[kElbow].at;
    Vec wrist = bones[kWrist].at;
    float upper = Length(elbow - bones[0].at);
    float lower = Length(wrist - elbow);
    Vec to = {wrist.x, std::min(wrist.y, highest), wrist.z};
    Vec way = Unit(to - shoulder);
    float far = std::clamp(Length(to - shoulder), std::abs(upper - lower) + 0.01f, (upper + lower) * kReach);
    float along = (far * far + upper * upper - lower * lower) / (2 * far);
    Vec bow = elbow - shoulder;
    bow = Unit(bow - way * Dot(bow, way));
    Vec new_elbow = shoulder + way * along + bow * std::sqrt(std::max(upper * upper - along * along, 0.0f));
    Vec new_wrist = shoulder + way * far;
    auto move = [&](uint32_t from, uint32_t to, Vec a, Vec b, Vec new_a, Vec new_b) {
        Place turn = Between(Unit(b - a), Unit(new_b - new_a));
        turn.at = new_a - Turned(turn, a);
        for (uint32_t i = from; i < to; i++) bones[i] = turn * bones[i];
    };
    move(kElbow, kArmBones, elbow, wrist, new_elbow, new_wrist);
    move(0, kElbow, Vec(bones[0].at), elbow, shoulder, new_elbow);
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

float OnGun(const Place& gun, Vec wrist) {
    Vec off = Unturned(gun, wrist - gun.at);
    off.z -= std::clamp(off.z, 0.0f, kBarrel);
    return std::clamp((kOffGun - Length(off)) / (kOffGun - kOnGun), 0.0f, 1.0f);
}

}  // namespace

void PoseArms(PPCContext& ctx, uint32_t model, uint32_t anims, const Place& eyes, const Place& gun,
              const Place& held) {
    static uint32_t last_set = 0;
    static uint32_t last_group = 0;
    static Hold carry, fire;
    if (R32(model + kAnimSet) != last_set || R32(model + kAnimGroup) != last_group || !carry.known || !fire.known) {
        last_set = R32(model + kAnimSet);
        last_group = R32(model + kAnimGroup);
        carry = ReadHold(ctx, model, anims, kStand);
        fire = ReadHold(ctx, model, anims, kStandReady);
    }
    float steady = carry.known && fire.known ? GunHeld() : 0.0f;

    Place move = eyes * held * Inverse(eyes * gun);
    Place grip = move * Bone(anims, kGrip);
    auto posed = [&](uint32_t bone, float share) {
        Place standing = grip * Mix(carry.bones[bone], fire.bones[bone], share);
        return Mix(move * Bone(anims, bone), standing, steady);
    };
    // a gun carried in one hand is fired in one too
    float on_gun = BareHands() ? 0.0f : OnGun(eyes * held, posed(kLeft[kWrist], 0).at);
    // the firing hold has the left hand up against a long gun, the carry leaves it well under
    float firing = std::max({GunFiring(), GunAimed(), on_gun});
    Place left[kArmBones], right[kArmBones];
    for (uint32_t i = 0; i < kArmBones; i++) {
        // a hand busy with the gun goes along with it
        left[i] = Mix(move * Bone(anims, kLeft[i]), Bone(anims, kLeft[i]), GunHeld());
        right[i] = posed(kRight[i], firing);
    }
    RunArm(left, eyes * RunningHand(false), GunSprint());
    float fist = std::min(GunSprint() * kCloseFist, 1.0f);
    Curl(anims, kLeft, left, kFist, fist);
    if (BareHands()) {
        RunArm(right, eyes * RunningHand(true), GunSprint());
        Curl(anims, kRight, right, kFist, fist);
    } else {
        Curl(anims, kRight, right, kOnGrip, GunGripped());
    }
    Vec grip_shift = Turned(eyes * held, HandShift(true)) * GunGripped();
    for (Place& bone : right) bone.at = bone.at + grip_shift;
    Vec onto = Turned(eyes * held, HandShift(false)) * steady;
    for (uint32_t i = 0; i < kArmBones; i++) {
        Place on = posed(kLeft[i], firing);
        on.at = on.at + onto;
        left[i] = Mix(left[i], on, on_gun);
    }
    Curl(anims, kLeft, left, kUnderBarrel, on_gun * steady);
    uint32_t palette = R32(model + kPalette);
    WriteArm(anims, palette, kLeft, left, on_gun * kDropElbow, 0);
    // one hand holds the gun out on a straight arm to aim
    WriteArm(anims, palette, kRight, right, on_gun * kDropElbow, GunAimed() * (1 - on_gun));
}

Vec PoseUpright(uint32_t palette, uint32_t anims, const Place& own, const Place& neck, float share) {
    // everything off own
    Vec hips = Bone(anims, kPelvis).at;
    Vec to_rest = hips - Rest(anims, kPelvis);
    Place body = Inverse(own) * neck;
    float highest = body.at.y + kHighestHand;
    body.at = body.at - Turned(body, Rest(anims, kNeck) + to_rest);
    Place bones[kRigBones];
    for (uint32_t i = 0; i < kRigBones; i++) {
        Place bone = Bone(anims, i);
        bones[i] = Mix(bone, body * bone, share);
    }
    for (uint32_t i : kTorso) {
        bones[i] = Mix(Bone(anims, i), body * Place{Rest(anims, i) + to_rest}, share);
    }
    for (const auto& arm : {std::cref(kLeft), std::cref(kRight)}) {
        Place reach[kArmBones];
        for (uint32_t i = 0; i < kArmBones; i++) reach[i] = Bone(anims, arm.get()[i]);
        Vec shoulder = body.at + Turned(body, Rest(anims, arm.get()[0]) + to_rest);
        ReachArm(reach, Mix(reach[0].at, shoulder, share), highest);
        for (uint32_t i = 0; i < kArmBones; i++) bones[arm.get()[i]] = reach[i];
    }
    for (uint32_t i = 0; i < kRigBones; i++) {
        Place skin = bones[i];
        skin.at = skin.at - Turned(skin, Rest(anims, i));
        WritePlace(palette + i * kBoneSize + kBonePlace, palette + i * kBoneSize, skin);
    }
    return bones[kNeck].at;
}

}  // namespace sr
