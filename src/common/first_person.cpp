// FIRST PERSON: the game's cameras still run and turn as they do, only their spot moves to the player's eyes. The
// body is drawn twice. Once in its place, for its shadow and reflections, and once held to the eyes without its head,
// so its arms and gun follow the view. How fast it moves, jumps and tires is the game's own
#include "common/first_person.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

#include "app/app.h"
#include "common/fine_aim.h"
#include "common/keys.h"
#include "common/mouse.h"
#include "common/settings.h"
#include "core/log.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// human
constexpr uint32_t kPosition = 0x14;  // its feet, then 3x3 rows: right, up, forward
constexpr uint32_t kRows = 0x20;
constexpr uint32_t kHandle = 0x44;
constexpr uint32_t kState = 0x1FC;
constexpr uint32_t kGait = 0x200;
constexpr uint32_t kModel = 0x238;
constexpr uint32_t kAlpha = 0x9B4;  // float, the camera fades it as it gets close
constexpr uint32_t kStickRight = 0x1144;
constexpr uint32_t kStickAhead = 0x1148;
// kState
constexpr uint32_t kStanding = 0;  // moving too
constexpr uint32_t kFalling = 4;   // 1 to 3 swim, climb and jump, past it are vehicles, falls and death
constexpr uint32_t kSprint = 3;    // a kGait
constexpr uint32_t kGuns = 0x30;   // XDK_Human_FootActions bits, a gun without a scope and one with

// a human's model
constexpr uint32_t kAnims = 0xE08;    // handle of its anim player
constexpr uint32_t kPalette = 0xE20;  // the bones this frame's draws share, 0 until the first
// anim player: 3x4 bones from the body's middle, their places last
constexpr uint32_t kBones = 0xC00;
constexpr uint32_t kBoneSize = 0x30;
constexpr uint32_t kBonePlace = 0x24;
// the same on every human rig
constexpr uint32_t kNeck = 12;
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

constexpr uint32_t kFrameRows = 0xC;  // FrameCamera, after its place

// what the game queues to draw
constexpr uint32_t kNoShadow = 1;  // a bit of the first word it is queued with
constexpr uint32_t kInView = 0xC;  // u8s of its entry
constexpr uint32_t kReflected = 0x18;

constexpr float kEyes[] = {1.6f, 1.05f};  // over the feet, standing then crouched
constexpr float kCrouchSeconds = 0.25f;
constexpr float kEyesUp = 0.2f;  // off the neck
constexpr float kEyesAhead = 0.107f;
constexpr float kSteepest = 1.4835f;  // 85 degrees

struct Vec {
    float x, y, z;
};
Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(Vec a, float k) { return {a.x * k, a.y * k, a.z * k}; }

Vec Read(uint32_t at) { return {GF(at), GF(at + 4), GF(at + 8)}; }

void WF(uint32_t at, float value) { W32(at, std::bit_cast<uint32_t>(value)); }

void Write(uint32_t at, Vec v) {
    WF(at, v.x);
    WF(at + 4, v.y);
    WF(at + 8, v.z);
}

struct Place {
    Vec at;
    Vec row[3];  // right, up, forward
};

Place ReadPlace(uint32_t at, uint32_t rows) { return {Read(at), {Read(rows), Read(rows + 12), Read(rows + 24)}}; }

void WritePlace(uint32_t at, uint32_t rows, const Place& p) {
    Write(at, p.at);
    for (uint32_t i = 0; i < 3; i++) Write(rows + i * 12, p.row[i]);
}

bool g_on = false;

// the frame's draws of the player, which may run on a job thread
enum class Pass { kWhole, kUnseen, kArms };
thread_local Pass g_pass = Pass::kWhole;

// on foot and in control, seen by a camera the player turns
bool Wanted() {
    uint32_t player = R32(SYM_Player);
    if (!SYM_FollowCamera_Update) return false;  // the demo
    if (!sr::Get().first_person || !player || sr::CustomizeShown() || R8(SYM_CutsceneOn)) return false;
    if (R32(player + XDK_Human_Vehicle) || R32(player + XDK_Human_Ragdoll)) return false;
    return R32(player + kState) <= kFalling && R32(SYM_Camera + kFollows) == R32(player + kHandle);
}

float EyeHeight(uint32_t player) {
    static float crouch = 0.0f;
    bool crouched = R32(player + XDK_Human_PoseFlags) & uint32_t(XDK_Human_Crouched);
    float step = GF(SYM_FrameTime) / kCrouchSeconds;
    crouch = std::clamp(crouch + (crouched ? step : -step), 0.0f, 1.0f);
    return std::lerp(kEyes[0], kEyes[1], crouch);
}

// The body faces the view, so shots and punches go where it looks. A sprint runs the way the body faces, so there it
// takes the stick's way
void FaceView(uint32_t player) {
    uint32_t state = R32(player + kState);
    if (state != kStanding && state != kFalling) return;
    Vec right = Read(SYM_Camera + kTargetRight);
    Vec ahead = Read(SYM_Camera + kTargetForward);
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
    Write(player + kRows, {side.x, 0, side.z});
    Write(player + kRows + 12, {0, 1, 0});
    Write(player + kRows + 24, {faces.x, 0, faces.z});
}

uint32_t Neck(PPCContext& ctx, uint32_t human) {
    uint32_t handle = R32(R32(human + kModel) + kAnims);
    return uint32_t(CallGuest(ctx, SYM_Anims_Find, {handle})) + kBones + kNeck * kBoneSize + kBonePlace;
}

// where the body has its eyes at the camera, turned with it
Place HeldToEyes(PPCContext& ctx, uint32_t human) {
    Place p = ReadPlace(SYM_FrameCamera, SYM_FrameCamera + kFrameRows);
    Vec eyes = Read(Neck(ctx, human)) + Vec{0, kEyesUp, kEyesAhead};
    p.at = p.at - p.row[0] * eyes.x - p.row[1] * eyes.y - p.row[2] * eyes.z;
    return p;
}

// all of the head goes to one point in the neck, which leaves nothing of it to draw
void HideHead(PPCContext& ctx, uint32_t human) {
    uint32_t palette = R32(R32(human + kModel) + kPalette);
    if (!palette) return;
    Vec neck = Read(Neck(ctx, human));
    for (uint32_t bone : kHeadBones) {
        uint32_t at = palette + bone * kBoneSize;
        for (uint32_t i = 0; i < kBonePlace; i += 4) W32(at + i, 0);
        Write(at + kBonePlace, neck);
    }
}

// an entry just queued by the pass, 0 when the game left it out
void MarkEntry(uint32_t entry) {
    if (!entry) return;
    if (g_pass == Pass::kUnseen) W8(entry + kInView, 0);
    if (g_pass == Pass::kArms) W8(entry + kReflected, 0);
}

// diag: where each thing in hand sits from the eyes, twice a second
void LogHeld(uint32_t mesh, uint32_t at, uint32_t rows) {
    uint32_t player = R32(SYM_Player);
    uint32_t held = R32(player + XDK_Human_HeldItem);
    uint32_t gun = held ? R32(held + 0x10) : 0;
    uint32_t type = gun ? R32(gun + 8) : 0;
    Place eyes = ReadPlace(SYM_FrameCamera, SYM_FrameCamera + kFrameRows);
    auto turn = [&](Vec v) {
        auto dot = [&](Vec r) { return v.x * r.x + v.y * r.y + v.z * r.z; };
        return Vec{dot(eyes.row[0]), dot(eyes.row[1]), dot(eyes.row[2])};
    };
    Vec p = turn(Read(at) - eyes.at);
    Vec r = turn(Read(rows));
    Vec u = turn(Read(rows + 12));
    Vec f = turn(Read(rows + 24));
    LOGR("fp %s mesh %08X at %.3f %.3f %.3f right %.3f %.3f %.3f up %.3f %.3f %.3f fwd %.3f %.3f %.3f | state %u gait %u "
         "action %d pose %08X acts %X aim %d",
         type ? ReadCString(R32(type), 32).c_str() : "none", mesh, p.x, p.y, p.z, r.x, r.y, r.z, u.x, u.y, u.z, f.x, f.y,
         f.z, R32(player + kState), R32(player + kGait), int32_t(R32(player + 0x2F4)),
         R32(player + XDK_Human_PoseFlags), R32(player + XDK_Human_FootActions), sr::FineAiming());
}

bool LogNow() {
    static thread_local uint32_t last = 0;
    uint32_t now = R32(SYM_GameMs);
    if (now - last < 500) return now == last;
    last = now;
    return true;
}

}  // namespace

namespace sr {

bool FirstPerson() {
    uint32_t type = R32(SYM_Camera);
    bool turned = type == kFollowCamera || type == kShoulderCamera;
    return g_on && turned && R32(SYM_Player) && !R8(SYM_CutsceneOn);
}

void UpdateFirstPerson(PPCContext& ctx) {
    static bool was_held = false;
    bool held = keys::ActionHeld(keys::kFirstPerson);
    if (held && !was_held) {
        Get().first_person = !Get().first_person;
        app::Save();
    }
    was_held = held;
    uint32_t player = R32(SYM_Player);
    // a ringing phone is only answered with the gun down
    if (!FirstPerson() || R8(SYM_PhoneRinging) || R32(player + kGait) == kSprint) return;
    if (R32(player + XDK_Human_FootActions) & kGuns) CallGuest(ctx, SYM_Human_RaiseGun, {player, 1, 0});
}

bool PlaceFirstPerson(uint32_t camera, uint32_t player) {
    g_on = Wanted();
    if (!g_on) return false;
    Vec feet = Read(player + kPosition);
    Write(camera, {feet.x, feet.y + EyeHeight(player), feet.z});
    return true;
}

void StopTrailing() { WF(SYM_Camera + kPulledIn, GF(SYM_Camera + kReach)); }

void SwapPitchLimits() {
    static float up = -kSteepest;
    static float down = kSteepest;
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

PPC_FUNC(GUEST(FollowCamera_Update)) {
    g_on = Wanted();
    GUEST_ORIG(FollowCamera_Update)(ctx, base);
    uint32_t player = R32(SYM_Player);
    if (g_on && sr::PlaceFirstPerson(SYM_Camera + kTarget, player)) FaceView(player);
}

// the spine bends to what the player aims at, the view turns the whole body already
PPC_FUNC(GUEST(Human_Aim)) {
    if (sr::FirstPerson() && uint32_t(ctx.r[3]) == R32(SYM_Player)) {
        ctx.f[1] = 0;
        ctx.f[2] = 0;
    }
    GUEST_ORIG(Human_Aim)(ctx, base);
}

PPC_FUNC(GUEST(Human_Render)) {
    uint32_t human = uint32_t(ctx.r[3]);
    if (human != R32(SYM_Player) || !sr::FirstPerson()) {
        GUEST_ORIG(Human_Render)(ctx, base);
        return;
    }
    uint32_t alpha = R32(human + kAlpha);
    WF(human + kAlpha, 1.0f);
    g_pass = Pass::kUnseen;
    GUEST_ORIG(Human_Render)(ctx, base);

    uint32_t palette_at = R32(human + kModel) + kPalette;
    uint32_t palette = R32(palette_at);
    Place own = ReadPlace(human + kPosition, human + kRows);
    W32(palette_at, 0);
    WritePlace(human + kPosition, human + kRows, HeldToEyes(ctx, human));
    g_pass = Pass::kArms;
    ctx.r[3] = human;
    GUEST_ORIG(Human_Render)(ctx, base);

    g_pass = Pass::kWhole;
    WritePlace(human + kPosition, human + kRows, own);
    W32(palette_at, palette);
    W32(human + kAlpha, alpha);
}

// r4 the human, r5 what to queue it with
PPC_FUNC(GUEST(Human_RenderBody)) {
    uint32_t human = uint32_t(ctx.r[4]);
    uint32_t flags_at = uint32_t(ctx.r[5]);
    if (g_pass == Pass::kArms) W32(flags_at, R32(flags_at) | kNoShadow);
    GUEST_ORIG(Human_RenderBody)(ctx, base);
    if (g_pass == Pass::kWhole) return;
    uint64_t entry = ctx.r[3];
    MarkEntry(uint32_t(entry));
    if (g_pass == Pass::kArms) HideHead(ctx, human);
    ctx.r[3] = entry;
}

// hats, glasses and jewellery, most of it on the head
PPC_FUNC(GUEST(Human_RenderWorn)) {
    if (g_pass != Pass::kArms) GUEST_ORIG(Human_RenderWorn)(ctx, base);
}

// f1 its shadow distance, r3 the mesh, r4 its place, r5 its rows, r6 what to queue it with
PPC_FUNC(GUEST(Mesh_Render)) {
    uint32_t flags_at = uint32_t(ctx.r[6]);
    if (g_pass == Pass::kArms) {
        W32(flags_at, R32(flags_at) | kNoShadow);
        if (LogNow()) LogHeld(uint32_t(ctx.r[3]), uint32_t(ctx.r[4]), uint32_t(ctx.r[5]));
    }
    GUEST_ORIG(Mesh_Render)(ctx, base);
    MarkEntry(uint32_t(ctx.r[3]));
}
