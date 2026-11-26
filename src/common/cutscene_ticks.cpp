// In game cutscenes step the game in whole 30 fps ticks, as on the console, so Havok takes its two 1/60 s steps a
// tick and the scene's objects keep to its audio. Frames between ticks still run and draw with almost no time
// passing (frame_limit.cpp). Every frame draws the camera, each object's place and each character's bones between
// their last two ticks, a tick behind. The render thread reads places and bones after the frame is handed over, so
// the tick's are put back as the next frame starts.
#include "common/cutscene_ticks.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <unordered_map>
#include <vector>

#include "xdk/hle.h"

using namespace kernel;

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kTick = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / 30.0));
constexpr int kMostBehind = 4;  // ticks; further behind restarts the count, as after a load
constexpr float kCut = 4.0f;    // metres a thing jumps in a tick at a cut

// objects by their handle's low 16 bits (8244A650): +0x44 the handle, +0x48 the type, 1 a human
constexpr uint32_t kObjectSlots = 0x1000;
constexpr uint32_t kObjectSlotSize = 0x10;
constexpr uint32_t kObjectHandle = 0x44;
constexpr uint32_t kObjectType = 0x48;
constexpr uint32_t kHuman = 1;
constexpr uint32_t kObjectPosition = 0x14;  // 3 floats
constexpr uint32_t kObjectRows = 0x20;      // 3x3
constexpr uint32_t kObjectRenderInfo = 0x238;
constexpr uint32_t kRenderInfoAnims = 0xE08;  // an anim player handle
// anim players by handle (826F0BC0)
constexpr uint32_t kAnimPlayerCount = 77;
constexpr uint32_t kAnimPlayerSize = 0x1F5C;
// an anim player: 3x4 bones, model space at +0xC00 (826F1F78) counted by its skeleton (+0x1BF4) at +4, the ones
// Frame_Build skins with at +0 counted at +8, the rest from +0 after its rig's (+0x1BF0) +0x28th (826F37C0)
constexpr uint32_t kAnimsSkin = 0;
constexpr uint32_t kAnimsRig = 0x1BF0;
constexpr uint32_t kRigRest = 0x28;
constexpr uint32_t kAnimsBones = 0xC00;
constexpr uint32_t kAnimsSkeleton = 0x1BF4;
constexpr uint32_t kSkeletonBones = 4;
constexpr uint32_t kSkeletonSkin = 8;
constexpr uint32_t kBoneFloats = 12;
constexpr uint32_t kMostBones = 64;
constexpr uint32_t kGuestHeap = 0x40000000;

struct Place {
    float position[3];
    float rows[9];
};

struct Thing {
    Place place;
    uint32_t bones = 0;  // the anim player's bones, 0 for none
    uint32_t skin = 0;   // floats of pose read from kAnimsSkin, the rest from kAnimsBones
    std::vector<float> pose;
};

struct Tracked {
    Thing before;
    Thing after;
    bool blend = false;
};

Clock::time_point g_last_tick{};
Clock::time_point g_next_tick{};
bool g_between = false;
bool g_ticked = false;  // a cutscene tick has been drawn
bool g_shown = false;   // blended places and bones are in the objects until the next frame starts
Place g_camera_before{};
Place g_camera_after{};
std::unordered_map<uint32_t, Tracked> g_things;  // by object

void ReadFloats(uint32_t at, float* out, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) out[i] = GF(at + i * 4);
}

void WriteFloats(uint32_t at, const float* in, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) W32(at + i * 4, std::bit_cast<uint32_t>(in[i]));
}

void Lerp(float* out, const float* a, const float* b, uint32_t count, float share) {
    for (uint32_t i = 0; i < count; i++) out[i] = a[i] + (b[i] - a[i]) * share;
}

bool Cut(const float* a, const float* b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]) > kCut; }

// rows blended then each brought back to unit length
Place BlendPlace(const Place& a, const Place& b, float share) {
    if (Cut(a.position, b.position)) return b;
    Place c;
    Lerp(c.position, a.position, b.position, 3, share);
    Lerp(c.rows, a.rows, b.rows, 9, share);
    for (int r = 0; r < 3; r++) {
        float* row = c.rows + r * 3;
        float length = std::hypot(row[0], row[1], row[2]);
        for (int i = 0; i < 3; i++) row[i] /= length;
    }
    return c;
}

float Share() {
    float share = std::chrono::duration<float>(Clock::now() - g_last_tick) / std::chrono::duration<float>(kTick);
    return std::clamp(share, 0.0f, 1.0f);
}

Place ReadCamera() {
    Place c;
    ReadFloats(SYM_CameraPosition, c.position, 3);
    ReadFloats(SYM_CameraRows, c.rows, 9);
    return c;
}

void WriteCamera(const Place& c) {
    WriteFloats(SYM_CameraPosition, c.position, 3);
    WriteFloats(SYM_CameraRows, c.rows, 9);
}

uint32_t Pointer(uint32_t at) { return at >= kGuestHeap ? R32(at) : 0; }

// a human's anim player with its bone counts, 0 when it has none to draw
uint32_t AnimPlayer(uint32_t object, uint32_t& bones, uint32_t& skin) {
    bones = skin = 0;
    if (R32(object + kObjectType) != kHuman) return 0;
    uint32_t info = Pointer(object + kObjectRenderInfo);
    int32_t handle = info >= kGuestHeap ? int32_t(R32(info + kRenderInfoAnims)) : -1;
    if (handle < 0) return 0;
    uint32_t anims = SYM_AnimPlayers + uint32_t(handle) % kAnimPlayerCount * kAnimPlayerSize;
    uint32_t skeleton = Pointer(anims + kAnimsSkeleton);
    if (skeleton < kGuestHeap) return 0;
    bones = std::min(R32(skeleton + kSkeletonBones), kMostBones);
    skin = std::min(R32(skeleton + kSkeletonSkin), bones);
    uint32_t rig = Pointer(anims + kAnimsRig);
    if (rig >= kGuestHeap) skin = std::clamp(R32(rig + kRigRest) + bones - skin, skin, kMostBones);
    return anims;
}

Thing ReadThing(uint32_t object) {
    Thing t;
    ReadFloats(object + kObjectPosition, t.place.position, 3);
    ReadFloats(object + kObjectRows, t.place.rows, 9);
    uint32_t count = 0, skin = 0;
    uint32_t anims = AnimPlayer(object, count, skin);
    if (anims && count) {
        t.bones = anims;
        t.skin = skin * kBoneFloats;
        t.pose.resize(t.skin + count * kBoneFloats);
        ReadFloats(anims + kAnimsSkin, t.pose.data(), t.skin);
        ReadFloats(anims + kAnimsBones, t.pose.data() + t.skin, uint32_t(t.pose.size()) - t.skin);
    }
    return t;
}

void WriteThing(uint32_t object, const Thing& t) {
    WriteFloats(object + kObjectPosition, t.place.position, 3);
    WriteFloats(object + kObjectRows, t.place.rows, 9);
    if (!t.bones) return;
    WriteFloats(t.bones + kAnimsSkin, t.pose.data(), t.skin);
    WriteFloats(t.bones + kAnimsBones, t.pose.data() + t.skin, uint32_t(t.pose.size()) - t.skin);
}

// every live object's tick: the last tick's after becomes its before
void SampleThings() {
    std::unordered_map<uint32_t, Tracked> next;
    for (uint32_t slot = 0; slot < kObjectSlots; slot++) {
        uint32_t object = R32(SYM_Objects + slot * kObjectSlotSize);
        if (object < kGuestHeap || (R32(object + kObjectHandle) & 0xFFFF) != slot) continue;
        Tracked& t = next[object];
        t.after = ReadThing(object);
        auto it = g_things.find(object);
        t.blend = it != g_things.end();
        t.before = t.blend ? it->second.after : t.after;
    }
    g_things = std::move(next);
}

void ShowThings(float share) {
    for (auto& [object, t] : g_things) {
        if (!t.blend) continue;
        Thing shown;
        shown.place = BlendPlace(t.before.place, t.after.place, share);
        bool same_pose = t.before.bones == t.after.bones && t.before.skin == t.after.skin &&
                         t.before.pose.size() == t.after.pose.size();
        if (t.after.bones && same_pose && !Cut(t.before.place.position, t.after.place.position)) {
            shown.bones = t.after.bones;
            shown.skin = t.after.skin;
            shown.pose.resize(t.after.pose.size());
            Lerp(shown.pose.data(), t.before.pose.data(), t.after.pose.data(), uint32_t(shown.pose.size()), share);
        }
        WriteThing(object, shown);
    }
}

void PutThingsBack() {
    if (!g_shown) return;
    g_shown = false;
    for (auto& [object, t] : g_things) {
        if (t.blend) WriteThing(object, t.after);
    }
}

}  // namespace

namespace sr {

bool BetweenCutsceneTicks() {
    PutThingsBack();
    auto now = Clock::now();
    if (!R8(SYM_CutsceneOn)) {
        g_next_tick = now;
        g_between = false;
        g_ticked = false;
        g_things.clear();
        return false;
    }
    g_between = now < g_next_tick;
    if (!g_between) {
        g_last_tick = now;
        g_next_tick = now - g_next_tick > kTick * kMostBehind ? now + kTick : g_next_tick + kTick;
    }
    return g_between;
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(Frame_Build));

PPC_FUNC(GUEST(Frame_Build)) {
    if (!R8(SYM_CutsceneOn)) {
        GUEST_ORIG(Frame_Build)(ctx, base);
        return;
    }
    if (!g_between) {
        Place now = ReadCamera();
        g_camera_before = g_ticked ? g_camera_after : now;
        g_camera_after = now;
        g_ticked = true;
        SampleThings();
    }
    float share = Share();
    WriteCamera(BlendPlace(g_camera_before, g_camera_after, share));
    ShowThings(share);
    g_shown = true;
    GUEST_ORIG(Frame_Build)(ctx, base);
    WriteCamera(g_camera_after);
}
