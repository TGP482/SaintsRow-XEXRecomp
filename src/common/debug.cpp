// The F10 DEBUG page. A story mission starts as the script's mission_start does, on the game's
// next frame. Invincibility runs each hit on the player through the game's own invulnerable path.
#include <algorithm>
#include <atomic>
#include <cctype>

#include "common/menu.h"
#include "common/settings.h"
#include "gpu/latency.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// mission record, 0x64 apart from Missions: +0 name hash, +4 name, +0x24 UTF-16 display name, +0x2C kind
constexpr uint32_t kMissionBytes = 0x64;
constexpr uint32_t kMissionName = 0x04;
constexpr uint32_t kMissionDisplayName = 0x24;
constexpr uint32_t kMissionKind = 0x2C;
constexpr uint32_t kStoryMission = 0;  // 1 activity, 3 stronghold
constexpr uint32_t kMaxMissions = 100;
constexpr size_t kMaxNameUnits = 64;

// human: +0xD4 bit 0 invulnerable, +0xD8 0x100000 the player may still hurt it (turn_invulnerable 824DDC38)
constexpr uint32_t kHumanFlags = 0xD4;
constexpr uint32_t kInvulnerable = 0x1;
constexpr uint32_t kHumanFlags2 = 0xD8;
constexpr uint32_t kHurtByPlayer = 0x100000;

std::atomic<uint32_t> g_queued{0};  // a mission's name hash, 0 for none

std::string Utf8(uint32_t text) {
    std::string out;
    for (size_t i = 0; text && i < kMaxNameUnits; i++) {
        uint16_t c = R16(text + uint32_t(i) * 2);
        if (!c) break;
        if (c < 0x80) {
            out += char(c);
        } else if (c < 0x800) {
            out += char(0xC0 | (c >> 6));
            out += char(0x80 | (c & 0x3F));
        } else {
            out += char(0xE0 | (c >> 12));
            out += char(0x80 | ((c >> 6) & 0x3F));
            out += char(0x80 | (c & 0x3F));
        }
    }
    return out;
}

std::string Upper(std::string s) {
    for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

// in a game, not paused
bool InPlay() { return R32(SYM_Player) && int32_t(R32(SYM_PauseDepth)) < 1; }

}  // namespace

namespace sr {

std::vector<MissionEntry> Missions() {
    std::vector<MissionEntry> out;
    if (!R32(SYM_Player)) return out;
    uint32_t count = std::min(R32(SYM_MissionCount), kMaxMissions);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t record = SYM_Missions + i * kMissionBytes;
        if (R32(record + kMissionKind) != kStoryMission) continue;
        std::string label = Upper(ReadCString(record + kMissionName, 32));
        std::string name = Utf8(R32(record + kMissionDisplayName));
        if (!name.empty()) label += "  " + name;
        out.push_back({R32(record), label});
    }
    return out;
}

bool CanStartMission() { return InPlay() && !R32(SYM_ActiveMission); }

void StartMission(uint32_t hash) { g_queued = hash; }

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(Game_Frame));
PPC_EXTERN_FUNC(GUEST_ORIG(Human_TakeDamage));

// the main loop's frame, where anti latency starts it; a queued mission waits out a pause and is dropped once
// another one runs
PPC_FUNC(GUEST(Game_Frame)) {
    gpu::latency::SimulationStart();
    if (g_queued && InPlay()) {
        uint32_t hash = g_queued.exchange(0);
        // a locked mission never starts (822157C8 progress bit 0x80)
        if (!R32(SYM_ActiveMission)) {
            CallGuest(ctx, SYM_Mission_Unlock, {hash});
            CallGuest(ctx, SYM_Mission_Start, {hash});
        }
    }
    GUEST_ORIG(Game_Frame)(ctx, base);
}

// (r3 human, r4 attacker, f1 damage) f1 the health taken
PPC_FUNC(GUEST(Human_TakeDamage)) {
    uint32_t human = uint32_t(ctx.r[3]);
    if (!sr::Get().invincible || human != R32(SYM_Player)) {
        GUEST_ORIG(Human_TakeDamage)(ctx, base);
        return;
    }
    uint32_t flags = R32(human + kHumanFlags);
    uint32_t flags2 = R32(human + kHumanFlags2);
    W32(human + kHumanFlags, flags | kInvulnerable);
    W32(human + kHumanFlags2, flags2 & ~kHurtByPlayer);
    GUEST_ORIG(Human_TakeDamage)(ctx, base);
    W32(human + kHumanFlags, flags);
    W32(human + kHumanFlags2, flags2);
}
