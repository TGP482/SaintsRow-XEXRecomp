// What the game moves in steps is drawn between its last two, a step behind.
// In play Havok moves people, cars and loose objects in whole 1/60 s steps, and their anims run on its time, so past
// 60 fps most frames moved none of them. They are blended just before the camera update, which follows them.
// In game cutscenes step in whole 30 fps ticks to keep to their audio, the frames between pass almost no time
// (frame_limit.cpp). The camera, morphs (faces) and particles are drawn between ticks there too.
// The render thread reads some of it late, so the game's own values go back as the next frame starts.
#include "common/between_ticks.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/fine_aim.h"
#include "common/first_person.h"
#include "common/place.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kTick = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / 30.0));
constexpr int kMostBehind = 4;  // ticks; further behind restarts the count, as after a load
constexpr float kCut = 4.0f;    // metres a thing jumps in a tick at a cut
constexpr float kFastest = 100.0f;  // metres a second, for ticks of several steps
constexpr uint32_t kGuestHeap = 0x40000000;

// objects by their handle's low 16 bits (8244A650): +0x44 the handle
constexpr uint32_t kObjectSlots = 0x1000;
constexpr uint32_t kObjectSlotSize = 0x10;
constexpr uint32_t kObjectPlace = 0x14;  // position then 3x3 rows
constexpr uint32_t kObjectHandle = 0x44;
constexpr uint32_t kObjectType = 0x48;
constexpr uint32_t kVehicle = 5;  // a kObjectType
constexpr uint32_t kEffect = 6;   // one that follows what it is on after the camera update

// a vehicle's doors, wheels and so on, each at its own place in the world (82565FD0)
constexpr uint32_t kPartCount = 0xF8;
constexpr uint32_t kParts = 0xFC;
constexpr uint32_t kPartSize = 0x2B0;
constexpr uint32_t kPartRows = 0x280;
constexpr uint32_t kPartPosition = 0x2A4;
constexpr uint32_t kMostParts = 72;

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
    uint32_t owner = 0;  // the object it belongs to, 0 for a particle system's
    uint32_t kind = 0;   // the owner's handle or the system's type
    uint32_t rows = 0;   // where its rows are
    uint32_t tick = 0;   // the last one it was seen at
    Place before;
    Place after;
    Place held;  // the game's own while shown is in guest memory
    Place shown;
    bool moves = false;
    bool drawn = false;
};

struct Morph {
    uint32_t source;
    uint32_t morph;
    float weight;
    bool operator==(const Morph&) const = default;
};

struct Pose {
    uint32_t skin = 0;  // floats of bones read from kAnimsSkin, the rest from kAnimsBones
    std::vector<float> bones;
    std::vector<Morph> morphs;
    bool operator==(const Pose&) const = default;
};

struct TrackedPose {
    uint32_t handle = 0;
    uint32_t tick = 0;
    Pose before;
    Pose after;
    Pose held;
    bool moves = false;
    bool drawn = false;
};

Clock::time_point g_last_tick{};
Clock::time_point g_next_tick{};
bool g_between = false;
bool g_ticked = false;  // a cutscene tick has been drawn
bool g_shown = false;   // blended places, poses and time are in guest memory until the next frame starts
bool g_in_cutscene = false;  // what is tracked was seen at a cutscene's ticks
uint32_t g_tick = 1;
float g_stepped = 0.0f;  // seconds Havok's last steps took
float g_share = 1.0f;    // of the way from the step before to the last one
bool g_cut = false;     // the camera cut to a new shot at the last tick
uint32_t g_shots = 0;
Place g_camera_before{};
Place g_camera_after{};
uint32_t g_ms_before = 0;
uint32_t g_ms_after = 0;
std::unordered_map<uint32_t, Tracked> g_places;    // by where the place is
std::unordered_map<uint32_t, TrackedPose> g_poses;  // by anim player
std::vector<std::pair<uint32_t, uint32_t>> g_held;     // particle births changed for the frame, with what they held
std::unordered_map<uint32_t, uint32_t> g_trimmed;      // particle systems and how many particles left their count

void ReadFloats(uint32_t at, float* out, uint32_t count) {
    auto* in = static_cast<const uint32_t*>(HostPtr(at));
    for (uint32_t i = 0; i < count; i++) out[i] = std::bit_cast<float>(__builtin_bswap32(in[i]));
}

void WriteFloats(uint32_t at, const float* in, uint32_t count) {
    auto* out = static_cast<uint32_t*>(HostPtr(at));
    for (uint32_t i = 0; i < count; i++) out[i] = __builtin_bswap32(std::bit_cast<uint32_t>(in[i]));
}

void Lerp(float* out, const float* a, const float* b, uint32_t count, float share) {
    for (uint32_t i = 0; i < count; i++) out[i] = a[i] + (b[i] - a[i]) * share;
}

bool Cut(const float* a, const float* b, float most = kCut) {
    return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]) > most;
}

// rows blended then each brought back to unit length
Place BlendPlace(const Place& a, const Place& b, float share) {
    Place c;
    Lerp(c.position, a.position, b.position, 3, share);
    Lerp(c.rows, a.rows, b.rows, 9, share);
    for (int r = 0; r < 3; r++) {
        float* row = c.rows + r * 3;
        float length = std::hypot(row[0], row[1], row[2]);
        if (length < 0.01f) return b;  // half a turn in one tick, a wheel can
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

Place ReadPlace(uint32_t at, uint32_t rows) {
    Place p;
    ReadFloats(at, p.position, 3);
    ReadFloats(rows, p.rows, 9);
    return p;
}

void WritePlace(uint32_t at, uint32_t rows, const Place& p) {
    WriteFloats(at, p.position, 3);
    WriteFloats(rows, p.rows, 9);
}

bool Same(const Place& a, const Place& b) { return std::memcmp(&a, &b, sizeof(Place)) == 0; }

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

void SamplePlace(uint32_t at, uint32_t rows, uint32_t owner, uint32_t kind, float cut) {
    Tracked& t = g_places[at];
    bool seen = t.owner == owner && t.kind == kind && t.tick + 1 == g_tick;
    t.before = t.after;
    t.after = ReadPlace(at, rows);
    t.moves = seen && !Same(t.before, t.after) && !Cut(t.before.position, t.after.position, cut);
    t.owner = owner;
    t.kind = kind;
    t.rows = rows;
    t.tick = g_tick;
    t.drawn = false;
}

void SampleParts(uint32_t vehicle, uint32_t handle, float cut) {
    if (R8(vehicle + XDK_Vehicle_HasParts) != 1) return;
    uint32_t count = std::min(R32(vehicle + kPartCount), kMostParts);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t part = vehicle + kParts + i * kPartSize;
        SamplePlace(part + kPartPosition, part + kPartRows, vehicle, handle, cut);
    }
}

void SamplePlaces(float cut) {
    for (uint32_t slot = 0; slot < kObjectSlots; slot++) {
        uint32_t object = R32(SYM_Objects + slot * kObjectSlotSize);
        if (object < kGuestHeap) continue;
        uint32_t handle = R32(object + kObjectHandle);
        uint32_t type = R32(object + kObjectType);
        if ((handle & 0xFFFF) != slot || (type == kEffect && !g_in_cutscene)) continue;
        SamplePlace(object + kObjectPlace, object + kObjectPlace + 12, object, handle, cut);
        if (type == kVehicle) SampleParts(object, handle, cut);
    }
    if (g_in_cutscene) {
        EachInRing(R32(SYM_ParticleSystems), kSystemNext, [&](uint32_t system) {
            uint32_t at = system + kSystemPlace;
            if (!Dying(system)) SamplePlace(at, at + 12, 0, R32(system), cut);
        });
    }
    std::erase_if(g_places, [](const auto& e) { return e.second.tick != g_tick; });
}

void ReadPose(uint32_t anims, Pose& p) {
    uint32_t count = 0;
    p.skin = 0;
    uint32_t skeleton = Pointer(anims + kAnimsSkeleton);
    if (skeleton >= kGuestHeap) {
        count = std::min(R32(skeleton + kSkeletonBones), kMostBones);
        uint32_t skin = std::min(R32(skeleton + kSkeletonSkin), count);
        uint32_t rig = Pointer(anims + kAnimsRig);
        if (rig >= kGuestHeap) skin = std::clamp(R32(rig + kRigRest) + count - skin, skin, kMostBones);
        p.skin = skin * kBoneFloats;
    }
    p.bones.resize(p.skin + count * kBoneFloats);
    ReadFloats(anims + kAnimsSkin, p.bones.data(), p.skin);
    ReadFloats(anims + kAnimsBones, p.bones.data() + p.skin, count * kBoneFloats);
    p.morphs.clear();
    uint32_t morphs = std::min<uint32_t>(R8(anims + kAnimsMorphCount), kMostMorphs);
    for (uint32_t i = 0; i < morphs; i++) {
        uint32_t at = anims + kAnimsMorphs + i * sizeof(Morph);
        p.morphs.push_back({R32(at), R32(at + 4), GF(at + 8)});
    }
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

// b is what the game holds now: a morph it dropped may be freed already, a new one fades in
std::vector<Morph> BlendMorphs(const std::vector<Morph>& a, const std::vector<Morph>& b, float share) {
    std::vector<Morph> out;
    for (const Morph& m : b) {
        const Morph* was = Find(a, m);
        out.push_back({m.source, m.morph, std::lerp(was ? was->weight : 0.0f, m.weight, share)});
    }
    std::stable_sort(out.begin(), out.end(), [](const Morph& x, const Morph& y) { return x.weight > y.weight; });
    return out;
}

sr::Place BoneOf(const Pose& p, uint32_t at) {
    const float* f = &p.bones[at];
    return {{f[9], f[10], f[11]}, {{f[0], f[1], f[2]}, {f[3], f[4], f[5]}, {f[6], f[7], f[8]}}};
}

void SetBone(Pose& p, uint32_t at, const sr::Place& bone) {
    const sr::Vec parts[] = {bone.row[0], bone.row[1], bone.row[2], bone.at};
    std::memcpy(&p.bones[at], parts, sizeof(parts));
}

// not one a loose coat or hood stretches along one way (821320D8), and not an unused one
bool Rigid(const sr::Place& bone) {
    const auto& [right, up, ahead] = bone.row;
    float size = Dot(right, right);
    float most = size * 0.01f;
    bool even = std::abs(Dot(up, up) - size) < most && std::abs(Dot(ahead, ahead) - size) < most;
    return even && std::abs(Dot(right, up)) < most && std::abs(Dot(up, ahead)) < most &&
           std::abs(Dot(ahead, right)) < most;
}

// Halfway through a turn blended rows come out short, and the first person arms take each bone's place on the unposed
// mesh from them. So rigid bones keep their size, and the skin that turns with one stays where it is on it (826F2230)
void BlendBones(Pose& out, const Pose& a, const Pose& b, float share) {
    Lerp(out.bones.data(), a.bones.data(), b.bones.data(), uint32_t(out.bones.size()), share);
    for (uint32_t skin = 0, at = b.skin; at < b.bones.size(); skin += kBoneFloats, at += kBoneFloats) {
        sr::Place from = BoneOf(a, at);
        sr::Place to = BoneOf(b, at);
        if (!Rigid(from) || !Rigid(to)) continue;
        sr::Place bone = Mix(from, to, share);
        float from_size = Length(from.row[0]);
        float to_size = Length(to.row[0]);
        float size = Length(bone.row[0]);
        if (size < 0.01f) continue;  // half a turn in one step
        for (sr::Vec& row : bone.row) row = row * (std::lerp(from_size, to_size, share) / size);
        SetBone(out, at, bone);

        auto turns_with_it = [&](const Pose& p) { return std::equal(&p.bones[at], &p.bones[at] + 9, &p.bones[skin]); };
        if (skin >= b.skin || !turns_with_it(a) || !turns_with_it(b)) continue;
        sr::Vec off = Unturned(to, BoneOf(b, skin).at - to.at) * (1 / (to_size * to_size));
        bone.at = bone.at + Turned(bone, off);
        SetBone(out, skin, bone);
    }
}

void SamplePoses() {
    EachInRing(R32(SYM_AnimPlayersLive), kAnimsNext, [](uint32_t anims) {
        TrackedPose& t = g_poses[anims];
        uint32_t handle = R32(anims + kAnimsHandle);
        bool seen = t.handle == handle && t.tick + 1 == g_tick;
        std::swap(t.before, t.after);
        ReadPose(anims, t.after);
        t.moves = seen && t.before != t.after;
        t.handle = handle;
        t.tick = g_tick;
        t.drawn = false;
    });
    std::erase_if(g_poses, [](const auto& e) { return e.second.tick != g_tick; });
}

void SampleThings(float cut) {
    g_tick++;
    SamplePlaces(cut);
    SamplePoses();
}

void ForgetThings() {
    g_places.clear();
    g_poses.clear();
    g_stepped = 0;
}

bool OwnerLives(const Tracked& t) {
    uint32_t slot = t.kind & 0xFFFF;
    return R32(SYM_Objects + slot * kObjectSlotSize) == t.owner && R32(t.owner + kObjectHandle) == t.kind;
}

// only what still lives: freed memory may hold anything now
template <typename Visit>
void EachPlace(Visit visit) {
    for (auto& [at, t] : g_places) {
        if (t.owner && OwnerLives(t)) visit(at, t);
    }
    if (!g_in_cutscene) return;
    EachInRing(R32(SYM_ParticleSystems), kSystemNext, [&](uint32_t system) {
        auto it = g_places.find(system + kSystemPlace);
        if (it != g_places.end() && !Dying(system) && it->second.kind == R32(system)) visit(it->first, it->second);
    });
}

template <typename Visit>
void EachPose(Visit visit) {
    EachInRing(R32(SYM_AnimPlayersLive), kAnimsNext, [&](uint32_t anims) {
        auto it = g_poses.find(anims);
        if (it != g_poses.end() && it->second.handle == R32(anims + kAnimsHandle)) visit(anims, it->second);
    });
}

// these views turn the player on foot themselves, every frame
bool TurnedByView(uint32_t player) {
    return player && (sr::FineAiming() || sr::FirstPerson()) && !R32(player + XDK_Human_Vehicle);
}

// still leaves alone what changed since its tick
void ShowPlaces(float share, bool still) {
    uint32_t player = R32(SYM_Player);
    uint32_t turned = TurnedByView(player) ? player + kObjectPlace : 0;
    EachPlace([&](uint32_t at, Tracked& t) {
        if (!t.moves) return;
        t.held = ReadPlace(at, t.rows);
        if (still && !Same(t.held, t.after)) return;
        t.shown = BlendPlace(t.before, t.after, share);
        if (at == turned) std::copy_n(t.held.rows, 9, t.shown.rows);
        WritePlace(at, t.rows, t.shown);
        t.drawn = true;
    });
}

void ShowPoses(float share, bool still) {
    static Pose shown;
    EachPose([&](uint32_t anims, TrackedPose& t) {
        if (!t.moves) return;
        ReadPose(anims, t.held);
        if (still && t.held != t.after) return;
        shown = t.held;
        bool alike = t.before.skin == t.after.skin && t.before.bones.size() == t.after.bones.size();
        if (alike && t.held.skin == t.after.skin && t.held.bones.size() == t.after.bones.size()) {
            BlendBones(shown, t.before, t.after, share);
        }
        shown.morphs = BlendMorphs(t.before.morphs, t.held.morphs, share);
        WritePose(anims, shown);
        t.drawn = true;
    });
}

void ShowThings(float share, bool still) {
    ShowPlaces(share, still);
    ShowPoses(share, still);
    g_shown = true;
}

// anything the game moved since it was drawn keeps that
void Restore(uint32_t at, const float* shown, const float* held, uint32_t count) {
    float now[9];
    ReadFloats(at, now, count);
    if (std::memcmp(now, shown, count * sizeof(float)) == 0) WriteFloats(at, held, count);
}

void PutThingsBack() {
    EachPlace([](uint32_t at, Tracked& t) {
        if (!std::exchange(t.drawn, false)) return;
        Restore(at, t.shown.position, t.held.position, 3);
        Restore(t.rows, t.shown.rows, t.held.rows, 9);
    });
    EachPose([](uint32_t anims, TrackedPose& t) {
        if (std::exchange(t.drawn, false)) WritePose(anims, t.held);
    });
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
            g_trimmed[system] = count - shown;
        }
        p = oldest;
        for (uint32_t i = 0; i < shown; i++, p = R32(p + kParticleNext)) {
            if (int32_t(R32(p + kParticleBorn)) > drawn) Hold(p + kParticleBorn, uint32_t(drawn));
        }
    });
}

void ShowCutscene(float share) {
    bool camera_cut = g_cut || Cut(g_camera_before.position, g_camera_after.position);
    WriteCamera(camera_cut ? g_camera_after : BlendPlace(g_camera_before, g_camera_after, share));
    if (!g_cut) ShowThings(share, false);
    uint32_t ms = g_ms_before + uint32_t(std::lround(double(g_ms_after - g_ms_before) * share));
    W32(SYM_GameMs, ms);
    HideUnborn(ParticleTime(ms));
    g_shown = true;
}

void PutBack() {
    if (!g_shown) return;
    g_shown = false;
    PutThingsBack();
    if (!g_in_cutscene) return;
    for (auto [at, value] : g_held) W32(at, value);
    g_held.clear();
    // added back, not stored: Frame_Build (8217BA58) takes the particles it frees off the count
    EachInRing(R32(SYM_ParticleSystems), kSystemNext, [](uint32_t system) {
        auto it = g_trimmed.find(system);
        if (it != g_trimmed.end() && !Dying(system)) {
            W32(system + kSystemCount, R32(system + kSystemCount) + it->second);
        }
    });
    g_trimmed.clear();
    W32(SYM_GameMs, g_ms_after);
}

}  // namespace

namespace sr {

Steps StepsDrawn() { return {g_tick, g_stepped > 0 ? g_share : 1.0f}; }

bool BetweenCutsceneTicks() {
    PutBack();
    auto now = Clock::now();
    if (!R8(SYM_CutsceneOn)) {
        g_next_tick = now;
        g_between = false;
        g_ticked = false;
        if (g_in_cutscene) ForgetThings();
        g_in_cutscene = false;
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

// 821FFAF0, everything moved and the camera still to follow it
void DrawBetweenSteps(PPCContext& ctx, uint8_t*) {
    if (R8(SYM_CutsceneOn)) return;
    CallGuest(ctx, SYM_Havok_FrameTime, {});
    float seconds = float(ctx.f[1]);
    if (seconds > 0) {
        g_stepped = seconds;
        SampleThings(std::max(kCut, kFastest * seconds));
    }
    if (g_stepped <= 0) return;
    float to_next = GF(SYM_HavokStep) - GF(SYM_HavokLeft);
    g_share = std::clamp(1.0f - to_next / g_stepped, 0.0f, 1.0f);
    ShowThings(g_share, false);
}

// 82109608 moved the camera by Havok's steps behind a car or a knocked down player, they move every frame now
bool CameraEveryFrame(PPCContext&, uint8_t*) { return !R8(SYM_CutsceneOn); }

PPC_EXTERN_FUNC(GUEST_ORIG(Frame_Build));

PPC_FUNC(GUEST(Frame_Build)) {
    if (!R8(SYM_CutsceneOn)) {
        // no camera update while paused, the world keeps the blend it stopped at
        bool paused = !g_in_cutscene && int32_t(R32(SYM_PauseDepth)) > 0;
        if (!g_shown && paused) ShowThings(g_share, true);
        else if (!g_shown) ForgetThings();
        GUEST_ORIG(Frame_Build)(ctx, base);
        return;
    }
    if (!g_in_cutscene) {
        PutBack();
        ForgetThings();
        g_in_cutscene = true;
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
        SampleThings(kCut);
    }
    ShowCutscene(Share());
    GUEST_ORIG(Frame_Build)(ctx, base);
    WriteCamera(g_camera_after);
}
