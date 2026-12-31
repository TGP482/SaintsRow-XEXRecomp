// FIRST PERSON: the game's cameras still run and turn as they do, only their spot moves to the player's eyes. The
// body is drawn twice. Once in its place, for its shadow and reflections, and once without its head. On foot that one
// is held to the eyes, its arms and gun as arms.cpp and gun_view.cpp hold them, always at the game's own field of
// view. Off the feet it stays in its place and head_view.cpp has the view. How fast it moves, jumps and tires is the
// game's own
#include "common/first_person.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>
#include <utility>

#include "app/app.h"
#include "common/arms.h"
#include "common/aspect.h"
#include "common/between_ticks.h"
#include "common/body_shadow.h"
#include "common/gun_pump.h"
#include "common/gun_view.h"
#include "common/head_view.h"
#include "common/keys.h"
#include "common/lean_out.h"
#include "common/mesh_parts.h"
#include "common/place.h"
#include "common/settings.h"
#include "common/steering_wheel.h"
#include "common/swim.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;
using namespace sr;

namespace {

// human
constexpr uint32_t kPosition = 0x14;  // its feet, then 3x3 rows: right, up, forward
constexpr uint32_t kRows = 0x20;
constexpr uint32_t kHandle = 0x44;
constexpr uint32_t kState = 0x1FC;
constexpr uint32_t kPlays = 0x2F8;  // the action's track, then its number from bit 8
constexpr uint32_t kGait = 0x200;
constexpr uint32_t kConsumed = 0x94C;   // the item he eats, drinks or smokes
constexpr uint32_t kHandTaken = 0x918;  // u8, the gun in it isn't drawn
constexpr uint32_t kModel = 0x238;
constexpr uint32_t kAlpha = 0x9B4;  // float, the camera fades it as it gets close
constexpr uint32_t kFades = 0xD4;
constexpr uint32_t kComesOrGoes = 0x180;  // kFades bits, it appears or disappears on its own
constexpr uint32_t kRightProp = 0x91C;  // of its rig, what a hand holds
constexpr uint32_t kLeftProp = 0x920;
constexpr uint32_t kGunRaised = 0x80000000;  // an XDK_Human_PoseFlags bit
constexpr uint32_t kGunHidden = 0x8000;      // a kFades one
constexpr uint32_t kItemGun = 0x10;  // the held item's, then that one's type and what it does
constexpr uint32_t kGunType = 8;
constexpr uint32_t kTypeUse = 0x64;
constexpr uint32_t kLaunches = 1;
constexpr uint32_t kStickRight = 0x1144;
constexpr uint32_t kStickAhead = 0x1148;
// kState
constexpr uint32_t kStanding = 0;  // moving too
constexpr uint32_t kClimbing = 3;
constexpr uint32_t kFalling = 4;   // 1 and 2 swim and jump, past it are vehicles, falls and death
constexpr uint32_t kSprint = 3;    // a kGait

// a human's model
constexpr uint32_t kAnims = 0xE08;    // handle of its anim player
constexpr uint32_t kPalette = 0xE20;  // the bones this frame's draws share, 0 until the first
// anim player: 3x4 bones from the body's middle, their places last
constexpr uint32_t kBones = 0xC00;
constexpr uint32_t kBoneSize = 0x30;
constexpr uint32_t kBonePlace = 0x24;
// what an anim player plays (826F47C0): its number, +0xC how far into it, +0x10 flags
constexpr uint32_t kTracks = 0x1C5C;
constexpr uint32_t kTrackSize = 0x54;
constexpr uint32_t kMostTracks = 9;
constexpr uint32_t kTrackTime = 0xC;
constexpr uint32_t kTrackFlags = 0x10;
constexpr uint32_t kTrackOn = 0x400;
constexpr float kTrackTicks = 4800.0f;  // a second
constexpr float kLongestStep = 0.1f;  // seconds an animation goes on in one
constexpr uint32_t kTrackAnim = 4;
constexpr float kSpinStep = 0.1f;  // seconds, how far apart an animation is looked at for a spin
constexpr int kSpinSteps = 60;
constexpr float kSpinLeast = 0.998f;  // cosine of half the least turn that counts
// the same on every human rig
constexpr uint32_t kChest = 8;
constexpr uint32_t kNeck = 12;
constexpr uint32_t kGrip = 33;  // in the right hand
constexpr uint32_t kLeftGrip = 29;
constexpr uint32_t kHeadBones[] = {17, 43, 44, 49};  // head, both sides of the hair, hood

// Camera
constexpr uint32_t kTarget = 0x38;  // where its type's update puts it, then the rows it turns to
constexpr uint32_t kTargetRight = 0x74;
constexpr uint32_t kTargetForward = 0x8C;
constexpr uint32_t kFollows = 0xC8;    // handle of what it looks at
constexpr uint32_t kPulledIn = 0x1B0;  // metres a wall has pushed it in by, out of kReach
constexpr uint32_t kReach = 0xA64;
constexpr uint32_t kPitchUp = 0xA54;
constexpr uint32_t kPitchDown = 0xA58;
constexpr uint32_t kFollowCamera = 0;  // its types
constexpr uint32_t kShoulderCamera = 8;

// FrameCamera, after its place
constexpr uint32_t kFrameRows = 0xC;
constexpr uint32_t kFrameFov = 0x30;  // horizontal degrees
constexpr uint32_t kStateToClip = 0x1430;  // of what RenderState returns, view times projection

// what the game queues to draw
constexpr uint32_t kNoShadow = 1;  // a bit of the first word it is queued with
constexpr uint32_t kInView = 0xC;  // u8s of its entry
constexpr uint32_t kReflected = 0x18;

constexpr float kEyes[] = {1.6f, 1.05f};  // over the feet, standing then crouched
constexpr float kCrouchSeconds = 0.25f;
constexpr float kSteepest = 1.4835f;  // 85 degrees
constexpr float kSteepestAfloat = 0.8727f;  // 50, further down his body comes into view without its head
constexpr float kClimbSeconds = 0.15f;
constexpr float kElsewhere = 0.3f;  // seconds
constexpr float kClimbEyes = 0.15f;  // off the neck
constexpr float kClimbShare = 0.6f;  // of how far the climb moves the head

constexpr uint32_t kFading = 6;  // of CameraFades

bool g_on = false;

// the frame's draws of the player, which may run on a job thread
enum class Pass { kWhole, kUnseen, kArms, kHeadless, kCarGun };
thread_local Pass g_pass = Pass::kWhole;

// off the eyes, where the gun is held and where the game's pose has it
Place g_gun;
Place g_game_gun;
Place g_grip;  // g_gun without its spin around a finger, his hands stay on that
Place g_prop;  // what his right hand has, off his body
bool g_gun_moved = false;  // the two differ
HeldGun g_car_gun;         // the same from a seat, off his place. A fast car would leave one off the eyes behind
thread_local bool g_at_gun = false;  // the game asks for its muzzle or a shell's way out

// seen by a camera the player turns, or was a moment ago as that goes between him and his car
bool Wanted() {
    uint32_t player = R32(SYM_Player);
    if (!SYM_FollowCamera_Update) return false;  // the demo
    if (!sr::Get().first_person || !player || R16(SYM_CustomizeView) || R8(SYM_CutsceneOn)) return false;
    static float elsewhere = 0.0f;
    uint32_t follows = R32(SYM_Camera + kFollows);
    uint32_t vehicle = R32(player + XDK_Human_Vehicle);
    bool on_him = follows == R32(player + kHandle) || (vehicle && follows == vehicle);
    elsewhere = on_him ? 0.0f : elsewhere + GF(SYM_FrameTime);
    return on_him || (g_on && elsewhere < kElsewhere);
}

float EyeHeight(uint32_t player) {
    static float crouch = 0.0f;
    bool crouched = R32(player + XDK_Human_PoseFlags) & uint32_t(XDK_Human_Crouched);
    float step = GF(SYM_FrameTime) / kCrouchSeconds;
    crouch = std::clamp(crouch + (crouched ? step : -step), 0.0f, 1.0f);
    return std::lerp(kEyes[0], kEyes[1], crouch);
}

// anyone close to a third person camera goes invisible, which in first person is whoever he pulls out of a car
bool FadedByCamera(uint32_t human) {
    if (R32(human + kFades) & kComesOrGoes) return false;
    for (uint32_t i = 0; i < kFading; i++) {
        if (R32(SYM_CameraFades + i * 4) == human) return true;
    }
    return false;
}

// The body faces the view, so shots and punches go where it looks. A sprint runs the way the body faces, so there it
// takes the stick's way
void FaceView(uint32_t player) {
    uint32_t state = R32(player + kState);
    if (state != kStanding && state != kFalling) return;
    Vec right = ReadVec(SYM_Camera + kTargetRight);
    Vec ahead = ReadVec(SYM_Camera + kTargetForward);
    float x = GF(player + kStickRight);
    float y = GF(player + kStickAhead);
    float push = std::hypot(x, y);
    if (R32(player + kGait) == kSprint && push > 0) {
        x /= push;
        y /= push;
    } else {
        x = 0;
        y = 1;
    }
    right = right * (1 / std::hypot(right.x, right.z));
    ahead = ahead * (1 / std::hypot(ahead.x, ahead.z));
    Vec faces = right * x + ahead * y;
    Vec side = right * y - ahead * x;
    WriteVec(player + kRows, {side.x, 0, side.z});
    WriteVec(player + kRows + 12, {0, 1, 0});
    WriteVec(player + kRows + 24, {faces.x, 0, faces.z});
}

Vec BoneAt(uint32_t anims, uint32_t bone) { return ReadVec(anims + kBones + bone * kBoneSize + kBonePlace); }

// off the body's middle, where the camera is
Place EyesOnBody(uint32_t anims) {
    Place p;
    p.at = BoneAt(anims, kNeck) + kEyesOffNeck;
    return p;
}

// climbing over something, the eyes dip and swing with the head
Vec ClimbingEyes(PPCContext& ctx, uint32_t player, Vec eyes) {
    static float share = 0.0f;
    float step = GF(SYM_FrameTime) / kClimbSeconds;
    share = std::clamp(share + (R32(player + kState) == kClimbing ? step : -step), 0.0f, 1.0f);
    if (share <= 0) return eyes;
    Place body = ReadPlace(player + kPosition, player + kRows);
    Vec head = body.at + Turned(body, BoneAt(Anims(ctx, player), kNeck)) + Vec{0, kClimbEyes, 0};
    return Mix(eyes, head, share * share * (3 - 2 * share) * kClimbShare);
}

// the body as its own eyes see it: all of the head goes to one point in the neck, which leaves nothing of it to draw
void HideHead(PPCContext& ctx, uint32_t human) {
    uint32_t model = R32(human + kModel);
    uint32_t palette = R32(model + kPalette);
    if (!palette) return;
    uint32_t anims = Anims(ctx, human);
    Vec neck = BoneAt(anims, kNeck);
    const Upright& upright = UprightBody();
    SteeringWheel wheel = WheelInHand();
    if (g_pass != Pass::kArms && (upright.share > 0 || wheel.held > 0)) {
        Place own = ReadPlace(human + kPosition, human + kRows);
        wheel.at = Inverse(own) * wheel.at;
        neck = PoseUpright(ctx, model, anims, own, upright, wheel, g_car_gun);
    }
    for (uint32_t bone : kHeadBones) {
        uint32_t at = palette + bone * kBoneSize;
        for (uint32_t i = 0; i < kBonePlace; i += 4) W32(at + i, 0);
        WriteVec(at + kBonePlace, neck);
    }
    if (g_pass != Pass::kArms && g_gun_moved) SplitArms(anims, palette, g_car_gun.left, g_pass == Pass::kCarGun);
}

// the pass draws what only the player's own eyes see
bool OwnView() { return g_pass != Pass::kWhole && g_pass != Pass::kUnseen; }

// an entry just queued by the pass, 0 when the game left it out
void MarkEntry(uint32_t entry) {
    if (!entry) return;
    if (g_pass == Pass::kUnseen) {
        W8(entry + kInView, 0);
        sr::AddUnseen(entry);
    }
    if (OwnView()) W8(entry + kReflected, 0);
    if (g_pass == Pass::kArms || g_pass == Pass::kCarGun) sr::AddHeld(entry);
}

// how much wider than the game's 60 degrees at 4:3 the frame sees
float Widened() {
    constexpr float kHalf = std::numbers::pi_v<float> / 360.0f;
    float own = std::tan(60.0f * kHalf) * std::max(DisplayAspect(), GameAspect()) * 0.75f;
    return std::tan(GF(SYM_FrameCamera + kFrameFov) * kHalf) / own;
}

// moves what leaves the gun to where the view shows that spot, as the gun is drawn at another field of view
void PutOnScreen(uint32_t at, uint32_t rows) {
    Place eyes = ReadPlace(SYM_FrameCamera, SYM_FrameCamera + kFrameRows);
    float closer = 1 / Widened();
    Vec spot = Unturned(eyes, ReadVec(at) - eyes.at);
    spot.z *= closer;
    WriteVec(at, eyes.at + Turned(eyes, spot));
    if (!rows) return;
    Vec up = Unturned(eyes, ReadVec(rows + 12));
    Vec ahead = Unturned(eyes, ReadVec(rows + 24));
    up.z *= closer;
    ahead.z *= closer;
    ahead = Unit(ahead);
    Vec right = Unit(Cross(up, ahead));
    WriteVec(rows, Turned(eyes, right));
    WriteVec(rows + 12, Turned(eyes, Cross(ahead, right)));
    WriteVec(rows + 24, Turned(eyes, ahead));
}

}  // namespace

namespace sr {

uint32_t Anims(PPCContext& ctx, uint32_t human) {
    return uint32_t(CallGuest(ctx, SYM_Anims_Find, {R32(R32(human + kModel) + kAnims)}));
}

Place BonePlace(uint32_t anims, uint32_t bone) {
    uint32_t at = anims + kBones + bone * kBoneSize;
    return ReadPlace(at + kBonePlace, at);
}

// as a save loads he is taken apart and made again, the loader's thread does some of it
bool HasAnims(uint32_t human) {
    if (R32(SYM_LoadResult) != 1) return false;
    uint32_t model = R32(human + kModel);
    return model && int32_t(R32(model + kAnims)) >= 0;
}

bool FirstPerson() {
    uint32_t type = R32(SYM_Camera);
    bool turned = type == kFollowCamera || type == kShoulderCamera;
    uint32_t player = R32(SYM_Player);
    if (!g_on || !turned || !player || !HasAnims(player)) return false;
    return !R16(SYM_CustomizeView) && !R8(SYM_CutsceneOn);  // g_on is stale while the follow camera isn't updated
}

void UpdateFirstPerson() {
    static bool was_held = false;
    bool held = keys::ActionHeld(keys::kFirstPerson);
    if (held && !was_held) {
        Get().first_person = !Get().first_person;
        app::Save();
    }
    was_held = held;
}

bool PlaceFirstPerson(PPCContext& ctx, uint32_t camera, uint32_t player) {
    g_on = Wanted();
    if (!g_on || !OnFeet(player)) return false;
    Vec sway = SwayEyes(player);
    Vec eyes = ReadVec(player + kPosition) + ReadVec(SYM_Camera + kTargetRight) * sway.x;
    eyes.y += EyeHeight(player) + sway.y;
    eyes = ClimbingEyes(ctx, player, eyes);
    WriteVec(camera, FloatingEyes(player, eyes, BoneAt(Anims(ctx, player), kNeck)));
    return true;
}

void StopTrailing() { WF(SYM_Camera + kPulledIn, GF(SYM_Camera + kReach)); }

void SwapPitchLimits() {
    static float up = -kSteepest;
    static float down = kSteepest;
    static bool own = true;  // those two are first person's, or the game's until the next call
    if (own) down = std::lerp(kSteepest, kSteepestAfloat, ByHead() ? 0.0f : Swimming());
    own = !own;
    float game_up = GF(SYM_Camera + kPitchUp);
    float game_down = GF(SYM_Camera + kPitchDown);
    WF(SYM_Camera + kPitchUp, std::exchange(up, game_up));
    WF(SYM_Camera + kPitchDown, std::exchange(down, game_down));
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(FollowCamera_Update));
PPC_EXTERN_FUNC(GUEST_ORIG(Human_Aim));
PPC_EXTERN_FUNC(GUEST_ORIG(Human_Render));
PPC_EXTERN_FUNC(GUEST_ORIG(Human_RenderBody));
PPC_EXTERN_FUNC(GUEST_ORIG(Human_RenderWorn));
PPC_EXTERN_FUNC(GUEST_ORIG(Mesh_Render));
PPC_EXTERN_FUNC(GUEST_ORIG(Drawn_InView));
PPC_EXTERN_FUNC(GUEST_ORIG(World_Push));
PPC_EXTERN_FUNC(GUEST_ORIG(Shell_Spawn));
PPC_EXTERN_FUNC(GUEST_ORIG(Anims_PropPlace));
PPC_EXTERN_FUNC(GUEST_ORIG(Weapon_Place));
PPC_EXTERN_FUNC(GUEST_ORIG(Weapon_Muzzle));
PPC_EXTERN_FUNC(GUEST_ORIG(Weapon_ThrowShell));
PPC_EXTERN_FUNC(GUEST_ORIG(Consumable_ThrowEmpty));

namespace {

// from when until when an animation turns the gun in his hand
void FindSpin(PPCContext& ctx, uint32_t handle, sr::Action& doing) {
    static const uint32_t out = mem::AllocSystem(16);
    static uint32_t last = 0;
    static float spins = 0.0f, spun = 0.0f;
    uint32_t anim = handle == last ? 0 : uint32_t(CallGuest(ctx, SYM_Anim_Find, {handle}));
    if (anim) {
        last = handle;
        spins = spun = 0;
        float first[4];
        for (int step = 0; step < kSpinSteps; step++) {
            CallGuest(ctx, SYM_Anim_BoneTurn, {anim, out, kGrip, uint32_t(step * kSpinStep * kTrackTicks)});
            float same = 0;
            for (int i = 0; i < 4; i++) {
                float part = GF(out + i * 4);
                if (!step) first[i] = part;
                same += part * first[i];
            }
            if (std::abs(same) > kSpinLeast) continue;
            if (!spun) spins = step * kSpinStep;
            spun = step * kSpinStep;
        }
    }
    if (handle != last) return;
    doing.spins = spins;
    doing.spun = spun;
}

// an animation's seconds move in the game's steps. They are drawn between the last two, like his body
float DrawnTime(float time) {
    static uint32_t last_step = 0;
    static float before = 0.0f, after = 0.0f;
    auto [step, share] = StepsDrawn();
    if (step != last_step || time != after) {
        bool goes_on = time >= after && time - after < kLongestStep;
        before = goes_on ? after : time;
        after = time;
        last_step = step;
    }
    return std::lerp(before, after, share);
}

// As he stops walking the game changes a melee for the standing one halfway (82445540), which keeps its time
sr::Action Doing(PPCContext& ctx, uint32_t human, uint32_t anims) {
    uint32_t plays = R32(human + kPlays);
    uint32_t track = plays & 0xFF;
    uint32_t at = anims + kTracks + track * kTrackSize;
    if (track >= kMostTracks || R32(at) != plays >> 8 || !(R32(at + kTrackFlags) & kTrackOn)) return {};
    sr::Action doing{DrawnTime(float(int32_t(R32(at + kTrackTime))) / kTrackTicks)};
    FindSpin(ctx, R32(at + kTrackAnim), doing);
    return doing;
}

// off its body, where the game's pose has what it holds
Place RightProp(PPCContext& ctx, uint8_t* base, uint32_t human) {
    static const uint32_t place = mem::AllocSystem(96);
    WritePlace(place, place + 12, Place{});
    ctx.r[3] = R32(R32(human + kModel) + kAnims);
    ctx.r[4] = R32(human + kRightProp);
    ctx.r[5] = place;
    ctx.r[6] = place + 12;
    ctx.r[7] = place + 48;
    ctx.r[8] = place + 60;
    GUEST_ORIG(Anims_PropPlace)(ctx, base);
    return ReadPlace(place + 48, place + 60);
}

// the player stands at body, held to the eyes
void MoveGun(PPCContext& ctx, uint8_t* base, uint32_t human, const Place& body) {
    static const uint32_t place = mem::AllocSystem(48);
    ctx.r[3] = human;
    ctx.r[4] = place;
    ctx.r[5] = place + 12;
    GUEST_ORIG(Weapon_Place)(ctx, base);
    Place to_eyes = Inverse(LevelEyes());
    Place gun = to_eyes * ReadPlace(place, place + 12);
    uint32_t anims = Anims(ctx, human);
    Vec grip = body.at + Turned(body, BoneAt(anims, kGrip));
    uint32_t chest = anims + kBones + kChest * kBoneSize;
    g_grip = HoldGun(human, gun, to_eyes.at + Turned(to_eyes, grip),
                     to_eyes * body * ReadPlace(chest + kBonePlace, chest),
                     OffReady(ctx, R32(human + kModel), anims), Doing(ctx, human, anims));
    g_gun = g_grip * SpunGun();
    g_gun_moved = GunHeld() > 0 || GunSprint() > 0 || Swimming() > 0;
    g_gun_moved = g_gun_moved || Length(g_gun.at - gun.at) > 0.001f;
    g_game_gun = gun;
    if (MealHands().held > 0) g_prop = RightProp(ctx, base, human);
}

// 0 with no gun in hand
uint32_t TypeInHand(uint32_t human) {
    uint32_t held = R32(human + XDK_Human_HeldItem);
    uint32_t gun = held ? R32(held + kItemGun) : 0;
    return gun ? R32(gun + kGunType) : 0;
}

// the same for one he shoots from a car, the body is posed later on
void MoveCarGun(PPCContext& ctx, uint8_t* base, uint32_t human, const Place& body) {
    static const uint32_t place = mem::AllocSystem(48);
    g_car_gun = {};
    if (CarGunUp() <= 0 || !TypeInHand(human)) return;  // it can be gone before it is down
    ctx.r[3] = human;
    ctx.r[4] = place;
    ctx.r[5] = place + 12;
    GUEST_ORIG(Weapon_Place)(ctx, base);
    Place gun = ReadPlace(place, place + 12);
    Place to_eyes = Inverse(LevelEyes());
    uint32_t anims = Anims(ctx, human);
    bool in_left = WindowSide(human) < 0;  // it is in the hand next to the window
    Vec grip = body.at + Turned(body, BoneAt(anims, in_left ? kLeftGrip : kGrip));
    Place held = HoldCarGun(human, to_eyes * gun, (to_eyes * Place{grip}).at, in_left);
    Place off_body = Inverse(body);
    Place eyes = off_body * LevelEyes();
    g_car_gun = {off_body * gun, eyes * held, in_left, std::min(CarGunUp() * 2, 1.0f), eyes};
    g_gun_moved = true;
}

// a rocket starts at the muzzle, held inside the car it would hit that
bool LaunchesFromCar(uint32_t human) {
    if (!sr::ByHead()) return false;
    uint32_t type = TypeInHand(human);
    return type && R32(type + kTypeUse) == kLaunches;
}

void MoveArms(PPCContext& ctx, uint32_t human) {
    uint32_t model = R32(human + kModel);
    if (!g_gun_moved || !R32(model + kPalette)) return;
    uint32_t anims = Anims(ctx, human);
    PoseArms(ctx, model, anims, EyesOnBody(anims), g_game_gun, g_grip, g_prop);
}

// the player's, held to the eyes
bool HasGun(uint32_t human) { return human == R32(SYM_Player) && g_gun_moved && sr::FirstPerson(); }

Place GunAt(uint32_t human) {
    if (!sr::ByHead()) return LevelEyes() * g_gun;
    return ReadPlace(human + kPosition, human + kRows) * g_car_gun.to;
}

}  // namespace

PPC_FUNC(GUEST(FollowCamera_Update)) {
    g_on = Wanted();
    GUEST_ORIG(FollowCamera_Update)(ctx, base);
    uint32_t player = R32(SYM_Player);
    if (sr::ByHead()) sr::HoldCamera();
    else if (g_on && sr::PlaceFirstPerson(ctx, SYM_Camera + kTarget, player)) FaceView(player);
}

// the spine bends to what the player aims at, on foot the view turns the whole body already
PPC_FUNC(GUEST(Human_Aim)) {
    if (sr::FirstPerson() && !sr::ByHead() && uint32_t(ctx.r[3]) == R32(SYM_Player)) {
        ctx.f[1] = 0;
        ctx.f[2] = 0;
    }
    GUEST_ORIG(Human_Aim)(ctx, base);
}

PPC_FUNC(GUEST(Human_Render)) {
    uint32_t human = uint32_t(ctx.r[3]);
    bool own = human == R32(SYM_Player);
    if (!sr::FirstPerson() || (!own && !FadedByCamera(human))) {
        GUEST_ORIG(Human_Render)(ctx, base);
        return;
    }
    uint32_t alpha = R32(human + kAlpha);
    WF(human + kAlpha, 1.0f);
    if (!own) {
        GUEST_ORIG(Human_Render)(ctx, base);
        W32(human + kAlpha, alpha);
        return;
    }
    g_pass = Pass::kUnseen;
    GUEST_ORIG(Human_Render)(ctx, base);

    uint32_t palette_at = R32(human + kModel) + kPalette;
    uint32_t palette = R32(palette_at);
    Place place = ReadPlace(human + kPosition, human + kRows);
    W32(palette_at, 0);
    g_gun_moved = false;
    g_pass = Pass::kHeadless;
    if (!sr::ByHead()) {
        uint32_t anims = Anims(ctx, human);
        Place body = LevelEyes() * Inverse(EyesOnBody(anims));
        if (Swimming() > 0) body = Mix(body, SwimmingBody(human, LevelEyes(), BoneAt(anims, kNeck)), Swimming());
        WritePlace(human + kPosition, human + kRows, body);
        MoveGun(ctx, base, human, body);
        g_pass = Pass::kArms;
    } else {
        MoveCarGun(ctx, base, human, place);
    }
    uint32_t pose_flags = R32(human + XDK_Human_PoseFlags);
    uint32_t flags = R32(human + kFades);
    if (sr::ByHead() && g_gun_moved) {
        // his body without the arms on the gun, then those and the gun in front of the car
        HeldGun gun = g_car_gun;
        W32(human + kFades, flags | kGunHidden);
        ctx.r[3] = human;
        GUEST_ORIG(Human_Render)(ctx, base);
        g_car_gun = gun;
        W32(palette_at, 0);
        g_pass = Pass::kCarGun;
        // it stays in hand until it is down
        W32(human + XDK_Human_PoseFlags, pose_flags | kGunRaised);
        W32(human + kFades, flags & ~kGunHidden);
    } else if (!sr::ByHead() && (sr::HandEmpty() || sr::Consumes() || (Swims(human) && !sr::PutsAway()))) {
        W32(human + kFades, flags | kGunHidden);
    }
    uint32_t consumed = R32(human + kConsumed);
    uint8_t taken = R8(human + kHandTaken);
    if (!sr::ByHead() && sr::PutsAway()) {
        W32(human + kConsumed, 0);
        W8(human + kHandTaken, 0);
    }
    ctx.r[3] = human;
    GUEST_ORIG(Human_Render)(ctx, base);

    g_pass = Pass::kWhole;
    W32(human + XDK_Human_PoseFlags, pose_flags);
    W32(human + kFades, flags);
    W32(human + kConsumed, consumed);
    W8(human + kHandTaken, taken);
    WritePlace(human + kPosition, human + kRows, place);
    W32(palette_at, palette);
    W32(human + kAlpha, alpha);
}

// r4 the human, r5 what to queue it with
PPC_FUNC(GUEST(Human_RenderBody)) {
    uint32_t human = uint32_t(ctx.r[4]);
    uint32_t flags_at = uint32_t(ctx.r[5]);
    if (OwnView()) W32(flags_at, R32(flags_at) | kNoShadow);
    GUEST_ORIG(Human_RenderBody)(ctx, base);
    if (g_pass == Pass::kWhole) return;
    uint64_t entry = ctx.r[3];
    MarkEntry(uint32_t(entry));
    if (OwnView()) HideHead(ctx, human);
    if (g_pass == Pass::kArms) MoveArms(ctx, human);
    ctx.r[3] = entry;
}

// hats, glasses and jewellery, most of it on the head
PPC_FUNC(GUEST(Human_RenderWorn)) {
    if (!OwnView()) GUEST_ORIG(Human_RenderWorn)(ctx, base);
}

// f1 its shadow distance, r3 the mesh, r4 its place, r5 its rows, r6 what to queue it with
PPC_FUNC(GUEST(Mesh_Render)) {
    uint32_t mesh = uint32_t(ctx.r[3]);
    uint32_t place = uint32_t(ctx.r[4]);
    uint32_t flags_at = uint32_t(ctx.r[6]);
    if (OwnView()) W32(flags_at, R32(flags_at) | kNoShadow);
    GUEST_ORIG(Mesh_Render)(ctx, base);
    MarkEntry(uint32_t(ctx.r[3]));
    sr::QueuedMesh(mesh, place, uint32_t(ctx.r[3]));
    if (OwnView()) sr::QueuedHeldMesh(mesh, uint32_t(ctx.r[3]));
}

// a narrow view still shows the arms and gun at the sides
PPC_FUNC(GUEST(Drawn_InView)) {
    GUEST_ORIG(Drawn_InView)(ctx, base);
    if (OwnView()) ctx.r[3] = 1;
}

// r3 the place of what is about to draw. On foot the arms and gun keep the game's field of view, and nothing cuts into
// them there or in a car
PPC_FUNC(GUEST(World_Push)) {
    if (!sr::IsHeld(sr::ObjectAt(uint32_t(ctx.r[3])))) {
        GUEST_ORIG(World_Push)(ctx, base);
        return;
    }
    uint64_t place = ctx.r[3], rows = ctx.r[4], scale = ctx.r[5], unused = ctx.r[6];
    uint32_t to_clip = uint32_t(CallGuest(ctx, SYM_RenderState, {})) + kStateToClip;
    float own[4][3];
    float widened = sr::HeldOnFoot() ? Widened() : 1.0f;
    const float scales[3] = {widened, widened, sr::HeldDepth()};
    for (uint32_t i = 0; i < 4; i++) {
        for (uint32_t axis = 0; axis < 3; axis++) {
            uint32_t at = to_clip + i * 16 + axis * 4;
            own[i][axis] = GF(at);
            WF(at, own[i][axis] * scales[axis]);
        }
    }
    ctx.r[3] = place, ctx.r[4] = rows, ctx.r[5] = scale, ctx.r[6] = unused;
    GUEST_ORIG(World_Push)(ctx, base);
    for (uint32_t i = 0; i < 4; i++) {
        for (uint32_t axis = 0; axis < 3; axis++) WF(to_clip + i * 16 + axis * 4, own[i][axis]);
    }
}

// r3 a human, r4 where the gun in its hand is, r5 its rows
PPC_FUNC(GUEST(Weapon_Place)) {
    uint32_t human = uint32_t(ctx.r[3]);
    uint32_t at = uint32_t(ctx.r[4]);
    uint32_t rows = uint32_t(ctx.r[5]);
    GUEST_ORIG(Weapon_Place)(ctx, base);
    if (g_at_gun || (OwnView() && HasGun(human))) WritePlace(at, rows, GunAt(human));
}

// r4 a prop of the rig, r7 where it is, r8 its rows. A magazine goes with the left hand, food and drinks with the right
PPC_FUNC(GUEST(Anims_PropPlace)) {
    uint32_t prop = uint32_t(ctx.r[4]);
    uint32_t at = uint32_t(ctx.r[7]);
    uint32_t rows = uint32_t(ctx.r[8]);
    GUEST_ORIG(Anims_PropPlace)(ctx, base);
    uint32_t player = R32(SYM_Player);
    if (!OwnView() || !g_gun_moved) return;
    Place own = ReadPlace(at, rows);
    if (sr::ByHead()) {
        if (prop != R32(player + (g_car_gun.left ? kRightProp : kLeftProp))) return;
        Place body = ReadPlace(player + kPosition, player + kRows);
        WritePlace(at, rows, body * g_car_gun.to * Inverse(body * g_car_gun.from) * own);
        return;
    }
    bool eats = sr::Consumes() && prop == R32(player + kRightProp);
    if (prop != R32(player + kLeftProp) && !eats) return;
    if (GunLeftHand().magazine) return WritePlace(at, rows, LevelEyes() * g_gun * GunLeftHand().magazine_at);
    Place moved = LevelEyes() * g_gun * Inverse(LevelEyes() * g_game_gun) * own;
    WritePlace(at, rows, Mix(moved, own, GunHeld() * (1 - std::max(GunWorked(), GunHandled()))));
}

// flashes, tracers and shells leave the gun the player sees
PPC_FUNC(GUEST(Weapon_Muzzle)) {
    uint32_t at = uint32_t(ctx.r[4]);
    uint32_t rows = uint32_t(ctx.r[5]);
    uint32_t human = uint32_t(ctx.r[3]);
    g_at_gun = g_pass == Pass::kWhole && HasGun(human) && !LaunchesFromCar(human);
    GUEST_ORIG(Weapon_Muzzle)(ctx, base);
    if (g_at_gun && ctx.r[3] && !sr::ByHead()) PutOnScreen(at, rows);
    g_at_gun = false;
}

PPC_FUNC(GUEST(Weapon_ThrowShell)) {
    g_at_gun = HasGun(uint32_t(ctx.r[3]));
    GUEST_ORIG(Weapon_ThrowShell)(ctx, base);
    g_at_gun = false;
}

PPC_FUNC(GUEST(Consumable_ThrowEmpty)) {
    g_at_gun = HasGun(uint32_t(ctx.r[3])) && sr::Consumes();
    GUEST_ORIG(Consumable_ThrowEmpty)(ctx, base);
    g_at_gun = false;
}

// r5 where the shell starts, r6 its rows
PPC_FUNC(GUEST(Shell_Spawn)) {
    if (g_at_gun && !sr::ByHead()) PutOnScreen(uint32_t(ctx.r[5]), uint32_t(ctx.r[6]));
    GUEST_ORIG(Shell_Spawn)(ctx, base);
}
