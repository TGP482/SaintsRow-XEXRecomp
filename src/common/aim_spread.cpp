// Spread with FINE AIM on, the player's guns on foot spread as in Saints Row 2. Moving, crouching and aiming all count
// at once, where the game picks one, and on the move a rifle's spread grows faster and settles slower
#include "common/aim_spread.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iterator>
#include <numbers>
#include <string>

#include "common/fine_aim.h"
#include "common/settings.h"
#include "kernel/kernel.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// degrees, from its weapons.xtbl; the guns in both games not listed have the same numbers
struct Gun {
    const char* name;
    float min, max;
};
constexpr Gun kGuns[] = {
    {"ak47", 0.5f, 3.5f},  {"m16", 0.35f, 2.5f}, {"beretta", 1.3f, 4.0f}, {"glock", 0.1f, 3.0f},
    {"glockL", 0.1f, 3.0f}, {"tec9", 0.5f, 4.5f}, {"tec9b", 0.5f, 4.5f},
};
// the sniper rifle out of its scope: standing, walking, running, sprinting
constexpr float kSniperMoving[] = {1.0f, 10.0f, 15.0f, 1.0f};
constexpr float kSniperCrouched = 5.0f;

constexpr float kRadiansPerDegree = std::numbers::pi_v<float> / 180.0f;
constexpr size_t kMaxName = 32;

// Human
constexpr uint32_t kGait = 0x200;  // 0 standing, 1 walking, 2 running, 3 sprinting
constexpr uint32_t kGunRaised = 0x80000000;  // XDK_Human_PoseFlags bits
constexpr uint32_t kNeverMisses = 0x200000;
constexpr uint32_t kScopeFlags = 0xE09;
constexpr uint8_t kScoped = 0x40;

// weapon type: the player's spread. Each row of multipliers is crouched, walking, running, sprinting
constexpr uint32_t kSpreadBlock = 0xA8;
constexpr uint32_t kWider = 0x08;
constexpr uint32_t kWiderAiming = 0x1C;
constexpr uint32_t kSteadier = 0x24;
constexpr uint32_t kSteadierAiming = 0x38;
constexpr uint32_t kShots = 0x20;  // u8, how many reach the most spread
constexpr uint32_t kSettleMs = 0x22;  // u16

void WF(uint32_t addr, float value) { W32(addr, std::bit_cast<uint32_t>(value)); }

struct Range {
    float least, most;  // radians
};

Range RangeOf(uint32_t type, const std::string& name) {
    for (const Gun& gun : kGuns) {
        if (name == gun.name) return {gun.min * kRadiansPerDegree, gun.max * kRadiansPerDegree};
    }
    return {GF(type + kSpreadBlock), GF(type + kSpreadBlock + 4)};
}

}  // namespace

float sr::SpreadShare(uint32_t weapon_type, float spread) {
    auto [least, most] = RangeOf(weapon_type, ReadCString(R32(weapon_type), kMaxName));
    return most > least ? std::max(0.0f, (spread - least) / (most - least)) : 0.0f;
}

PPC_EXTERN_FUNC(GUEST_ORIG(Weapon_Spread));

PPC_FUNC(GUEST(Weapon_Spread)) {
    uint32_t min_at = uint32_t(ctx.r[3]);
    uint32_t max_at = uint32_t(ctx.r[4]);
    uint32_t settle_at = uint32_t(ctx.r[5]);
    uint32_t shots_at = uint32_t(ctx.r[6]);
    uint32_t human = uint32_t(ctx.r[7]);
    uint32_t type = uint32_t(ctx.r[8]);
    GUEST_ORIG(Weapon_Spread)(ctx, base);
    if (!sr::Get().fine_aim || !human || human != R32(SYM_Player) || R32(human + XDK_Human_Vehicle)) return;
    uint32_t pose = R32(human + XDK_Human_PoseFlags);
    if ((pose & kNeverMisses) || (R8(human + kScopeFlags) & kScoped)) return;

    uint32_t block = type + kSpreadBlock;
    std::string name = ReadCString(R32(type), kMaxName);
    bool sniper = name == "sniper_rifle";
    uint32_t gait = R32(human + kGait);
    if (gait >= std::size(kSniperMoving)) gait = 0;
    float wider = 1.0f;
    float steadier = 1.0f;  // over 1 grows slower and settles faster
    if (gait) {
        wider = sniper ? kSniperMoving[gait] : GF(block + kWider + gait * 4);
        steadier = sniper ? 1.0f : std::min(1.0f, GF(block + kSteadier + gait * 4));
    }
    if (pose & uint32_t(XDK_Human_Crouched)) {
        wider *= sniper ? kSniperCrouched : GF(block + kWider);
        steadier *= sniper ? 1.0f : GF(block + kSteadier);
    }
    if (sr::FineAiming()) {
        wider *= GF(block + kWiderAiming);
        steadier *= GF(block + kSteadierAiming);
    }

    auto [least, most] = RangeOf(type, name);
    // a lowered gun settles all the way
    if (!(pose & kGunRaised)) least = 0.0f;
    most = std::min(most * wider, std::numbers::pi_v<float> / 2.0f);
    WF(max_at, most);
    WF(min_at, std::min(least * wider, most));
    uint8_t shots = R8(block + kShots);
    uint16_t settle = R16(block + kSettleMs);
    if (steadier != 1.0f) {
        shots = uint8_t(std::clamp(std::round(shots * steadier), 1.0f, 255.0f));
        settle = uint16_t(std::min(std::round(settle / steadier), 65535.0f));
    }
    W8(shots_at, shots);
    W16(settle_at, settle);
}
