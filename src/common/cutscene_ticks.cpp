// In game cutscenes step the game in whole 30 fps ticks, so Havok takes its two 1/60 s steps a
// tick and the scene's objects keep to its audio. Frames between ticks still run and draw with almost no time
// passing (frame_limit.cpp). Every frame draws the camera, each object's place, every anim player's bones and
// morphs (faces), each particle system's place and the game time particles are drawn at between their last two
// ticks, a tick behind. The render thread reads them after the frame is handed over, so the tick's are put back as
// the next frame starts.
#include "common/cutscene_ticks.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "xdk/hle.h"

using namespace kernel;

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kTick = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / 30.0));
constexpr int kMostBehind = 4;  // ticks; further behind restarts the count, as after a load
constexpr float kCut = 4.0f;    // metres a thing jumps in a tick at a cut
constexpr uint32_t kGuestHeap = 0x40000000;

// objects by their handle's low 16 bits (8244A650): +0x44 the handle
constexpr uint32_t kObjectSlots = 0x1000;
constexpr uint32_t kObjectSlotSize = 0x10;
constexpr uint32_t kObjectPlace = 0x14;  // position then 3x3 rows
constexpr uint32_t kObjectHandle = 0x44;

// an anim player (826F38D0), the live ones a ring through +0x1F50: 3x4 bones, model space at +0xC00 (826F1F78)
// counted by its skeleton (+0x1BF4) at +4, the ones Frame_Build skins with at +0 counted at +8, the rest from +0
// after its rig's (+0x1BF0) +0x28th (826F37C0); up to 20 morphs at +0x1B00 counted at +0x1C55, heaviest first
// (826F3B88), the faces' lip sync and expressions
constexpr uint32_t kAnimsSkin = 0;
constexpr uint32_t kAnimsBones = 0xC00;
constexpr uint32_t kAnimsMorphs = 0x1B00;
constexpr uint32_t kAnimsRig = 0x1BF0;
constexpr uint32_t kAnimsSkeleton = 0x1BF4;
constexpr uint32_t kAnimsHandle = 0x1C00;
constexpr uint32_t kAnimsMorphCount = 0x1C55;
constexpr uint32_t kAnimsNext = 0x1F50;
constexpr uint32_t kRigRest = 0x28;
constexpr uint32_t kSkeletonBones = 4;
constexpr uint32_t kSkeletonSkin = 8;
constexpr uint32_t kBoneFloats = 12;
constexpr uint32_t kMostBones = 64;
constexpr uint32_t kMostMorphs = 20;

// a particle system (8217D0C8), the live ones a ring through +0x120: +0 its type, +8 position then 3x3 rows, +0xA8
// flags, +0xAC its particles counted, +0xB8 the oldest of them, a ring on through +0x3C and back through +0x2C
constexpr uint32_t kSystemPlace = 0x8;
constexpr uint32_t kSystemFlags = 0xA8;
constexpr uint16_t kSystemDying = 0x40;  // Frame_Build frees it
constexpr uint32_t kSystemCount = 0xAC;
constexpr uint32_t kSystemParticles = 0xB8;
constexpr uint32_t kSystemNext = 0x120;
// a particle: +0x24 the game time it was born at in 1/4800 s, drawn where it is that long after (8217D5C8)
constexpr uint32_t kParticleBorn = 0x24;
constexpr uint32_t kParticlePrev = 0x2C;
constexpr uint32_t kParticleNext = 0x3C;

struct Place {
    float position[3];
    float rows[9];
};

struct Tracked {
    uint32_t kind = 0;  // what lives there: an object's handle, a particle system's type
    Place before;
    Place after;
    bool blend = false;
};

struct Morph {
    uint32_t source;
    uint32_t morph;
    float weight;
};

struct Pose {
    uint32_t skin = 0;  // floats of bones read from kAnimsSkin, the rest from kAnimsBones
    std::vector<float> bones;
    std::vector<Morph> morphs;
};

struct TrackedPose {
    uint32_t handle = 0;
    Pose before;
    Pose after;
    bool blend = false;
};

Clock::time_point g_last_tick{};
Clock::time_point g_next_tick{};
bool g_between = false;
bool g_ticked = false;  // a cutscene tick has been drawn
bool g_shown = false;   // blended places, poses and time are in guest memory until the next frame starts
bool g_cut = false;     // the camera cut to a new shot at the last tick
uint32_t g_shots = 0;
Place g_camera_before{};
Place g_camera_after{};
uint32_t g_ms_before = 0;
uint32_t g_ms_after = 0;
std::unordered_map<uint32_t, Tracked> g_places;    // by where the place is
std::unordered_map<uint32_t, TrackedPose> g_poses;  // by anim player
std::vector<std::pair<uint32_t, uint32_t>> g_held;     // particle births changed for the frame, with what they held
std::vector<std::pair<uint32_t, uint32_t>> g_trimmed;  // particle systems and how many particles left their count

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

Place ReadPlace(uint32_t at) {
    Place p;
    ReadFloats(at, p.position, 3);
    ReadFloats(at + 12, p.rows, 9);
    return p;
}

void WritePlace(uint32_t at, const Place& p) {
    WriteFloats(at, p.position, 3);
    WriteFloats(at + 12, p.rows, 9);
}

uint32_t Pointer(uint32_t at) { return at >= kGuestHeap ? R32(at) : 0; }

// every member of a ring linked through next, starting at head
template <typename Visit>
void EachInRing(uint32_t head, uint32_t next, Visit visit) {
    for (uint32_t at = head; at >= kGuestHeap;) {
        visit(at);
        at = R32(at + next);
        if (at == head) break;
    }
}

bool Dying(uint32_t system) { return (R16(system + kSystemFlags) & kSystemDying) != 0; }

// the place's tick: the last tick's after becomes its before while the same kind of thing is there
void Sample(std::unordered_map<uint32_t, Tracked>& next, uint32_t at, uint32_t kind) {
    Tracked& t = next[at];
    t.kind = kind;
    t.after = ReadPlace(at);
    auto it = g_places.find(at);
    t.blend = it != g_places.end() && it->second.kind == kind;
    t.before = t.blend ? it->second.after : t.after;
}

void SamplePlaces() {
    std::unordered_map<uint32_t, Tracked> next;
    for (uint32_t slot = 0; slot < kObjectSlots; slot++) {
        uint32_t object = R32(SYM_Objects + slot * kObjectSlotSize);
        if (object < kGuestHeap) continue;
        uint32_t handle = R32(object + kObjectHandle);
        if ((handle & 0xFFFF) == slot) Sample(next, object + kObjectPlace, handle);
    }
    EachInRing(R32(SYM_ParticleSystems), kSystemNext, [&](uint32_t system) {
        if (!Dying(system)) Sample(next, system + kSystemPlace, R32(system));
    });
    g_places = std::move(next);
}

Pose ReadPose(uint32_t anims) {
    Pose p;
    uint32_t skeleton = Pointer(anims + kAnimsSkeleton);
    if (skeleton >= kGuestHeap) {
        uint32_t count = std::min(R32(skeleton + kSkeletonBones), kMostBones);
        uint32_t skin = std::min(R32(skeleton + kSkeletonSkin), count);
        uint32_t rig = Pointer(anims + kAnimsRig);
        if (rig >= kGuestHeap) skin = std::clamp(R32(rig + kRigRest) + count - skin, skin, kMostBones);
        p.skin = skin * kBoneFloats;
        p.bones.resize(p.skin + count * kBoneFloats);
        ReadFloats(anims + kAnimsSkin, p.bones.data(), p.skin);
        ReadFloats(anims + kAnimsBones, p.bones.data() + p.skin, count * kBoneFloats);
    }
    uint32_t morphs = std::min<uint32_t>(R8(anims + kAnimsMorphCount), kMostMorphs);
    for (uint32_t i = 0; i < morphs; i++) {
        uint32_t at = anims + kAnimsMorphs + i * sizeof(Morph);
        p.morphs.push_back({R32(at), R32(at + 4), GF(at + 8)});
    }
    return p;
}

void WritePose(uint32_t anims, const Pose& p) {
    WriteFloats(anims + kAnimsSkin, p.bones.data(), p.skin);
    WriteFloats(anims + kAnimsBones, p.bones.data() + p.skin, uint32_t(p.bones.size()) - p.skin);
    for (uint32_t i = 0; i < p.morphs.size(); i++) {
        uint32_t at = anims + kAnimsMorphs + i * sizeof(Morph);
        W32(at, p.morphs[i].source);
        W32(at + 4, p.morphs[i].morph);
        W32(at + 8, std::bit_cast<uint32_t>(p.morphs[i].weight));
    }
    W8(anims + kAnimsMorphCount, uint8_t(p.morphs.size()));
}

const Morph* Find(const std::vector<Morph>& morphs, const Morph& m) {
    for (const Morph& n : morphs) {
        if (n.source == m.source && n.morph == m.morph) return &n;
    }
    return nullptr;
}

// a morph new at this tick fades in; one the tick dropped is not kept, its data may be freed already
std::vector<Morph> BlendMorphs(const std::vector<Morph>& a, const std::vector<Morph>& b, float share) {
    std::vector<Morph> out;
    for (const Morph& m : b) {
        const Morph* was = Find(a, m);
        out.push_back({m.source, m.morph, std::lerp(was ? was->weight : 0.0f, m.weight, share)});
    }
    std::stable_sort(out.begin(), out.end(), [](const Morph& x, const Morph& y) { return x.weight > y.weight; });
    return out;
}

void SamplePoses() {
    std::unordered_map<uint32_t, TrackedPose> next;
    EachInRing(R32(SYM_AnimPlayersLive), kAnimsNext, [&](uint32_t anims) {
        TrackedPose& t = next[anims];
        t.handle = R32(anims + kAnimsHandle);
        t.after = ReadPose(anims);
        auto it = g_poses.find(anims);
        t.blend = it != g_poses.end() && it->second.handle == t.handle;
        t.before = t.blend ? it->second.after : t.after;
    });
    g_poses = std::move(next);
}

void ShowPoses(float share) {
    for (auto& [anims, t] : g_poses) {
        if (!t.blend) continue;
        Pose shown = t.after;
        if (t.before.skin == t.after.skin && t.before.bones.size() == t.after.bones.size()) {
            Lerp(shown.bones.data(), t.before.bones.data(), t.after.bones.data(), uint32_t(shown.bones.size()), share);
        }
        shown.morphs = BlendMorphs(t.before.morphs, t.after.morphs, share);
        WritePose(anims, shown);
    }
}

void Hold(uint32_t at, uint32_t value) {
    g_held.push_back({at, R32(at)});
    W32(at, value);
}

// as 8217D5C8 turns the game time into particle time
int32_t ParticleTime(uint32_t ms) { return int32_t(double(float(double(ms) * double(0.001f))) * 4800.0); }

// particles born after the drawn time: the newest leave the drawn count, any other is drawn as just born
void HideUnborn(int32_t drawn) {
    EachInRing(R32(SYM_ParticleSystems), kSystemNext, [&](uint32_t system) {
        uint32_t oldest = R32(system + kSystemParticles);
        uint32_t count = R32(system + kSystemCount);
        if (Dying(system) || oldest < kGuestHeap) return;
        uint32_t shown = count;
        uint32_t p = R32(oldest + kParticlePrev);
        while (shown && int32_t(R32(p + kParticleBorn)) > drawn) {
            shown--;
            p = R32(p + kParticlePrev);
        }
        if (shown != count) {
            W32(system + kSystemCount, shown);
            g_trimmed.push_back({system, count - shown});
        }
        p = oldest;
        for (uint32_t i = 0; i < shown; i++, p = R32(p + kParticleNext)) {
            if (int32_t(R32(p + kParticleBorn)) > drawn) Hold(p + kParticleBorn, uint32_t(drawn));
        }
    });
}

// a place's thing as its tick found it: an object in its slot with its handle, a particle system of its type
bool PlaceLive(uint32_t at, uint32_t kind, const std::unordered_set<uint32_t>& systems) {
    if (systems.count(at - kSystemPlace)) return R32(at - kSystemPlace) == kind;
    uint32_t object = at - kObjectPlace;
    uint32_t slot = kind & 0xFFFF;
    bool slotted = slot < kObjectSlots && R32(SYM_Objects + slot * kObjectSlotSize) == object;
    return slotted && R32(object + kObjectHandle) == kind;
}

// things freed since their tick (a cutscene's actors as it ends) may hold anything now, so they are never written
void DropGone() {
    std::unordered_set<uint32_t> systems;
    EachInRing(R32(SYM_ParticleSystems), kSystemNext, [&](uint32_t system) {
        if (!Dying(system)) systems.insert(system);
    });
    std::unordered_set<uint32_t> anims;
    EachInRing(R32(SYM_AnimPlayersLive), kAnimsNext, [&](uint32_t player) { anims.insert(player); });
    std::erase_if(g_places, [&](const auto& e) { return !PlaceLive(e.first, e.second.kind, systems); });
    std::erase_if(g_poses, [&](const auto& e) {
        return !anims.count(e.first) || R32(e.first + kAnimsHandle) != e.second.handle;
    });
    std::erase_if(g_trimmed, [&](const auto& e) { return !systems.count(e.first); });
}

void ShowFrame(float share) {
    DropGone();
    WriteCamera(g_cut ? g_camera_after : BlendPlace(g_camera_before, g_camera_after, share));
    for (auto& [at, t] : g_places) {
        if (t.blend && !g_cut) WritePlace(at, BlendPlace(t.before, t.after, share));
    }
    if (!g_cut) ShowPoses(share);
    uint32_t ms = g_ms_before + uint32_t(std::lround(double(g_ms_after - g_ms_before) * share));
    W32(SYM_GameMs, ms);
    HideUnborn(ParticleTime(ms));
    g_shown = true;
}

void PutBack() {
    if (!g_shown) return;
    g_shown = false;
    DropGone();
    for (auto& [at, t] : g_places) {
        if (t.blend) WritePlace(at, t.after);
    }
    for (auto& [anims, t] : g_poses) {
        if (t.blend && !g_cut) WritePose(anims, t.after);
    }
    for (auto [at, value] : g_held) W32(at, value);
    g_held.clear();
    // added back, not stored: Frame_Build (8217BA58) takes the particles it frees off the count
    for (auto [system, trimmed] : g_trimmed) W32(system + kSystemCount, R32(system + kSystemCount) + trimmed);
    g_trimmed.clear();
    W32(SYM_GameMs, g_ms_after);
}

}  // namespace

namespace sr {

bool BetweenCutsceneTicks() {
    PutBack();
    auto now = Clock::now();
    if (!R8(SYM_CutsceneOn)) {
        g_next_tick = now;
        g_between = false;
        g_ticked = false;
        g_places.clear();
        g_poses.clear();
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
        Place camera = ReadCamera();
        uint32_t ms = R32(SYM_GameMs);
        g_camera_before = g_ticked ? g_camera_after : camera;
        g_camera_after = camera;
        g_ms_before = g_ticked ? g_ms_after : ms;
        g_ms_after = ms;
        uint32_t shots = R32(SYM_Camera + XDK_Camera_Shots);
        g_cut = shots != g_shots;
        g_shots = shots;
        g_ticked = true;
        SamplePlaces();
        SamplePoses();
    }
    ShowFrame(Share());
    GUEST_ORIG(Frame_Build)(ctx, base);
    WriteCamera(g_camera_after);
}
