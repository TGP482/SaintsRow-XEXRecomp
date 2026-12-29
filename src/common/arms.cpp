// FIRST PERSON: walking and running swing the arms off the gun, so they keep the grip the game's standing animations
// have on it. Upper arms still reach for the shoulders, and a left hand that isn't on the gun is left alone
#include "common/arms.h"

#include <algorithm>
#include <cmath>

using namespace kernel;

namespace sr {
namespace {

// anim player: 3x4 rows then place, first what the skin turns by, then the bones off the body's middle
constexpr uint32_t kBones = 0xC00;
constexpr uint32_t kBoneSize = 0x30;
constexpr uint32_t kBonePlace = 0x24;
// a human's model
constexpr uint32_t kAnimSet = 0;
constexpr uint32_t kAnimGroup = 4;  // by the weapon in hand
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
// shoulder, halfway, elbow, halfway, sleeve, wrist, then the fingers
constexpr uint32_t kArmBones = 12;
constexpr uint32_t kElbow = 2;
constexpr uint32_t kWrist = 5;
constexpr uint32_t kLeft[kArmBones] = {16, 19, 21, 23, 45, 25, 27, 28, 30, 35, 36, 37};
constexpr uint32_t kRight[kArmBones] = {18, 20, 22, 24, 46, 26, 31, 32, 34, 38, 39, 40};

// metres from the barrel's line, a left hand on the gun and one that isn't
constexpr float kOnGun = 0.18f;
constexpr float kOffGun = 0.3f;
constexpr float kBarrel = 0.7f;
constexpr float kDropElbow = 0.6f;  // radians at most, keeps elbows under the view with a long gun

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
    uint32_t slot = uint32_t(CallGuest(ctx, SYM_AnimSet_Slot, {R32(model + kAnimGroup), R32(model + kAnimSet), state}));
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

// drops the elbow about the wrist, turns the upper arm to the shoulder and writes the arm's skin
void WriteArm(uint32_t anims, uint32_t palette, const uint32_t (&arm)[kArmBones], Place (&bones)[kArmBones],
              float drop) {
    Vec elbow = bones[kElbow].at;
    Vec wrist = bones[kWrist].at;
    if (drop > 0) {
        Vec way = Unit(elbow - wrist);
        float angle = std::min(drop, std::acos(std::clamp(-way.y, -1.0f, 1.0f)));
        Vec lower = way * std::cos(angle) + Unit(Vec{0, -1, 0} + way * way.y) * std::sin(angle);
        Place bend = Between(way, lower);
        bend.at = wrist - Turned(bend, wrist);
        for (uint32_t i = kElbow; i < kWrist; i++) bones[i] = bend * bones[i];
    }
    Vec shoulder = Bone(anims, arm[0]).at;
    Place turn = Between(Unit(bones[0].at - elbow), Unit(shoulder - bones[kElbow].at));
    turn.at = bones[kElbow].at - Turned(turn, elbow);
    for (uint32_t i = 0; i < kElbow; i++) bones[i] = turn * bones[i];

    for (uint32_t i = 0; i < kArmBones; i++) {
        Place skin = bones[i];
        skin.at = skin.at - Turned(skin, Rest(anims, arm[i]));
        uint32_t at = palette + arm[i] * kBoneSize;
        WritePlace(at + kBonePlace, at, skin);
    }
}

float OnGun(const Place& gun, Vec wrist) {
    Vec off = Unturned(gun, wrist - gun.at);
    off.z -= std::clamp(off.z, 0.0f, kBarrel);
    return std::clamp((kOffGun - Length(off)) / (kOffGun - kOnGun), 0.0f, 1.0f);
}

}  // namespace

void PoseArms(PPCContext& ctx, uint32_t model, uint32_t anims, const Place& gun, const Place& held, float steady,
              float firing) {
    static uint32_t last_set = 0;
    static uint32_t last_group = 0;
    static Hold carry, fire;
    if (R32(model + kAnimSet) != last_set || R32(model + kAnimGroup) != last_group || !carry.known || !fire.known) {
        last_set = R32(model + kAnimSet);
        last_group = R32(model + kAnimGroup);
        carry = ReadHold(ctx, model, anims, kStand);
        fire = ReadHold(ctx, model, anims, kStandReady);
    }
    if (!carry.known || !fire.known) steady = 0;

    Place move = held * Inverse(gun);
    Place grip = move * Bone(anims, kGrip);
    auto posed = [&](uint32_t bone, float share) {
        Place standing = grip * Mix(carry.bones[bone], fire.bones[bone], share);
        return Mix(move * Bone(anims, bone), standing, steady);
    };
    // a gun carried in one hand is fired in one too
    float on_gun = OnGun(held, posed(kLeft[kWrist], 0).at);
    Place left[kArmBones], right[kArmBones];
    for (uint32_t i = 0; i < kArmBones; i++) {
        left[i] = Mix(Bone(anims, kLeft[i]), posed(kLeft[i], firing), on_gun);
        right[i] = posed(kRight[i], firing);
    }
    uint32_t palette = R32(model + kPalette);
    WriteArm(anims, palette, kLeft, left, on_gun * kDropElbow);
    WriteArm(anims, palette, kRight, right, on_gun * kDropElbow);
}

}  // namespace sr
