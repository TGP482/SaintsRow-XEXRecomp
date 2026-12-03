// The F10 DEBUG page. A story mission starts as the script's mission_start does, on the game's
// next frame. Invincibility runs each hit on the player through the game's own invulnerable path.
// Infinite ammo holds the script's ammo_infinite on, and keeps the player's rocket launcher loaded and firing while
// held. The loadout gives weapons as inv_item_add does. Max police notoriety sets it as set_notoriety_police does.
// Max respect keeps the player's respect at 99 bars, so every mission can start. Infinite sprint holds the game's own
// Infinite Sprint cheat on.
// A cutscene plays as the pause menu's theater plays one, any the game lists. Time of day moves the game's clock
// on as set_time_of_day does.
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

// weapon info 0x4C and weapon type XDK_WeaponType_Bytes apart, both +0 name
constexpr uint32_t kWeaponInfoBytes = 0x4C;
constexpr uint32_t kWeaponInfoMaxRounds = 0x3C;
constexpr size_t kMaxWeaponName = 32;

// inventory item: +8 weapon info, +0x10 weapon object, whose +0x14 holds its rounds
constexpr uint32_t kItemInfo = 0x08;
constexpr uint32_t kItemWeapon = 0x10;
constexpr uint32_t kWeaponRounds = 0x14;

// the human's held item, and on its weapon object: +8 type, +0xC flags, +0x10 rounds loaded, +0x18 next shot time
constexpr uint32_t kHumanHeldItem = 0xDDC;
constexpr uint32_t kWeaponType = 0x08;
constexpr uint32_t kWeaponFlags = 0x0C;
constexpr uint8_t kTriggerHeld = 0x80;  // a single shot weapon fires again only once this clears
constexpr uint32_t kWeaponLoaded = 0x10;
constexpr uint32_t kWeaponNextShot = 0x18;

// weapon type: +0x14 class (825BC290's names), +0x68 magazine size
constexpr uint32_t kTypeClass = 0x14;
constexpr uint32_t kLauncherClass = 4;
constexpr uint32_t kTypeMagazine = 0x68;
constexpr uint32_t kLauncherRefireMs = 250;  // the rpg's own is 2000, the length of its fire animation

// notoriety per team, 0x18 apart from XDK_Human_Notoriety: +0 level
constexpr uint32_t kNotorietyBytes = 0x18;
constexpr uint32_t kPoliceTeam = 4;
constexpr uint32_t kMostNotoriety = 5;

// the HUD shows respect over XDK_Human_RespectPerBar as a bar count, two digits wide up to here (822DD948)
constexpr uint32_t kMostRespectBars = 99;

// CheatFlags bit tested by sprint start (82484F68) and the sprint meter's use (8247D3B0)
constexpr uint32_t kInfiniteSprintCheat = 0x02000000;

// GameClock: +4 hour, +5 minute
constexpr uint32_t kClockHour = 4;
constexpr uint32_t kClockMinute = 5;
constexpr int kMinutesPerHour = 60;
constexpr int kSecondsPerMinute = 60;
constexpr int kMinutesPerDay = 24 * kMinutesPerHour;

constexpr uint32_t kMostCash = 2000000000;

// one per inventory slot: melee, pistol, SMG, shotgun, rifle, launcher, thrown
constexpr const char* kLoadout[] = {"nightstick", "desert_eagle_gold", "tec9b", "spas12b", "m16", "rpg_laser", "grenade"};

// cutscene record, 0x764 apart from Cutscenes: +0 name
constexpr uint32_t kCutsceneBytes = 0x764;
constexpr uint32_t kMaxCutscenes = 256;
constexpr size_t kMaxCutsceneName = 32;

// human +0x14 position then rows, 12 words; Cutscene_End puts it back to the same at +0xFD4
constexpr uint32_t kHumanPlace = 0x14;
constexpr uint32_t kHumanReturn = 0xFD4;
constexpr uint32_t kPlaceWords = 12;

// the theater's fade (82307818): 1 s to black, played once past 0.85
constexpr uint32_t kFadeMs = 1000;
constexpr uint32_t kFading = 1;
constexpr float kFadedEnough = 0.85f;

std::atomic<uint32_t> g_queued{0};  // a mission's name hash, 0 for none
std::atomic<uint32_t> g_cutscene_queued{0};  // a cutscene record, 0 for none
uint32_t g_cutscene = 0;  // the record being faded to, on the game's thread
uint32_t g_return[kPlaceWords];  // where the player stood when it was picked
std::atomic<bool> g_script_ammo{false};  // what the scripts last set ammo_infinite to
uint32_t g_loadout_for = 0;  // the player the loadout went to, 0 to give it again
bool g_sprint_cheat_set = false;  // the cheat bit was set here, not by the game's cheat menu
std::atomic<int> g_hour_queued{-1};  // the hour the clock moves to next, -1 for none
bool g_launcher_firing = false;  // inside Weapon_Fire for an infinite ammo launcher, on the game's thread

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

uint32_t FindNamed(uint32_t table, uint32_t count, uint32_t stride, const char* name) {
    for (uint32_t i = 0; table && i < count; i++) {
        uint32_t entry = table + i * stride;
        uint32_t text = R32(entry);
        if (text && ReadCString(text, kMaxWeaponName) == name) return entry;
    }
    return 0;
}

// the player's path of inv_item_add (824CF900): the slot's other weapon goes, the rounds go on the weapon
void GiveWeapon(PPCContext& ctx, uint32_t player, const char* name) {
    uint32_t info = FindNamed(SYM_WeaponInfos, R32(SYM_WeaponInfoCount), kWeaponInfoBytes, name);
    uint32_t type = FindNamed(R32(SYM_WeaponTypes), R32(SYM_WeaponTypeCount), XDK_WeaponType_Bytes, name);
    if (!info || !type) return;
    uint32_t slot = uint32_t(CallGuest(ctx, SYM_Weapon_Slot, {type}));
    uint32_t item = uint32_t(CallGuest(ctx, SYM_Inventory_InSlot, {player, slot}));
    if (item && R32(item + kItemInfo) != info) {
        CallGuest(ctx, SYM_Inventory_Remove, {player, item, 0});
        item = 0;
    }
    if (!item) item = uint32_t(CallGuest(ctx, SYM_Inventory_Add, {player, info, 1}));
    uint32_t weapon = item ? R32(item + kItemWeapon) : 0;
    if (weapon) W32(weapon + kWeaponRounds, R32(info + kWeaponInfoMaxRounds));
}

// once per player in play, again each time LOADOUT is turned on
void UpdateLoadout(PPCContext& ctx) {
    uint32_t player = R32(SYM_Player);
    if (!sr::Get().loadout || !player) {
        g_loadout_for = 0;
        return;
    }
    if (player == g_loadout_for || !InPlay()) return;
    g_loadout_for = player;
    W32(player + XDK_Human_Cash, kMostCash);
    for (const char* name : kLoadout) GiveWeapon(ctx, player, name);
}

// held at the top level, set again once it decays
void UpdateNotoriety(PPCContext& ctx) {
    if (!sr::Get().max_notoriety || !InPlay()) return;
    uint32_t notoriety = R32(SYM_Player) + XDK_Human_Notoriety;
    if (R32(notoriety + kPoliceTeam * kNotorietyBytes) >= kMostNotoriety) return;
    ctx.f[1] = kMostNotoriety;
    CallGuest(ctx, SYM_Notoriety_Set, {notoriety, kPoliceTeam});
}

// held at the most, set again once a mission's start spends some (82212728)
void UpdateRespect() {
    uint32_t player = R32(SYM_Player);
    if (!sr::Get().max_respect || !player) return;
    uint32_t most = R32(player + XDK_Human_RespectPerBar) * kMostRespectBars;
    if (R32(player + XDK_Human_Respect) < most) W32(player + XDK_Human_Respect, most);
}

// cleared again only when it was set here
void UpdateSprint() {
    if (!SYM_CheatFlags) return;
    uint32_t flags = R32(SYM_CheatFlags);
    if (sr::Get().infinite_sprint && !(flags & kInfiniteSprintCheat)) {
        W32(SYM_CheatFlags, flags | kInfiniteSprintCheat);
        g_sprint_cheat_set = true;
    } else if (!sr::Get().infinite_sprint && g_sprint_cheat_set) {
        W32(SYM_CheatFlags, flags & ~kInfiniteSprintCheat);
        g_sprint_cheat_set = false;
    }
}

int ClockMinutes() { return R8(SYM_GameClock + kClockHour) * kMinutesPerHour + R8(SYM_GameClock + kClockMinute); }

// the clock only runs forward, so an earlier hour is reached the next day
void UpdateClock(PPCContext& ctx) {
    if (g_hour_queued < 0 || !R32(SYM_Player)) return;
    int minutes = g_hour_queued.exchange(-1) * kMinutesPerHour - ClockMinutes();
    if (minutes < 0) minutes += kMinutesPerDay;
    if (!minutes) return;
    ctx.f[1] = minutes * kSecondsPerMinute;
    CallGuest(ctx, SYM_Clock_Advance, {1, 0, 1});
}

// the player's held rocket launcher while INFINITE AMMO is on, else 0
uint32_t InfiniteLauncher(uint32_t human) {
    if (!sr::Get().infinite_ammo || !human || human != R32(SYM_Player)) return 0;
    uint32_t item = R32(human + kHumanHeldItem);
    uint32_t weapon = item ? R32(item + kItemWeapon) : 0;
    uint32_t type = weapon ? R32(weapon + kWeaponType) : 0;
    return type && R32(type + kTypeClass) == kLauncherClass ? weapon : 0;
}

void KeepLoaded(uint32_t weapon) { W32(weapon + kWeaponLoaded, R16(R32(weapon + kWeaponType) + kTypeMagazine)); }

// the theater's pick (823068C8): a playing cutscene ends, where the player stands is kept
void BeginCutscene(PPCContext& ctx, uint32_t player, uint32_t record) {
    if (R8(SYM_CutsceneOn)) CallGuest(ctx, SYM_Cutscene_End, {});
    for (uint32_t i = 0; i < kPlaceWords; i++) g_return[i] = R32(player + kHumanPlace + i * 4);
    W8(SYM_TheaterCutscene, 1);
    g_cutscene = record;
}

// the theater's frame: fades out while the cutscene loads, then plays it with the player put back after
void UpdateCutscene(PPCContext& ctx) {
    uint32_t player = R32(SYM_Player);
    if (g_cutscene_queued && InPlay()) BeginCutscene(ctx, player, g_cutscene_queued.exchange(0));
    if (g_cutscene && !player) {
        W8(SYM_TheaterCutscene, 0);
        g_cutscene = 0;
    }
    if (!g_cutscene || !InPlay()) return;
    if (R32(SYM_FadeState) != kFading) {
        CallGuest(ctx, SYM_Draw_SetColour, {0, 0, 0, 0});
        ctx.f[1] = 1.0;
        CallGuest(ctx, SYM_Screen_Fade, {kFadeMs, 0});
        CallGuest(ctx, SYM_Cutscene_Load, {g_cutscene});
        return;
    }
    if (GF(SYM_FadeAmount) <= kFadedEnough) return;
    uint32_t before[kPlaceWords];
    for (uint32_t i = 0; i < kPlaceWords; i++) {
        uint32_t at = player + kHumanReturn + i * 4;
        before[i] = R32(at);
        W32(at, g_return[i]);
    }
    CallGuest(ctx, SYM_Cutscene_Play, {R32(g_cutscene), 1, 0, 1, 0});
    g_cutscene = 0;
    if (R8(SYM_CutsceneOn)) return;
    // refused, so no cutscene end will undo these
    for (uint32_t i = 0; i < kPlaceWords; i++) W32(player + kHumanReturn + i * 4, before[i]);
    W8(SYM_TheaterCutscene, 0);
}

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

std::vector<CutsceneEntry> Cutscenes() {
    std::vector<CutsceneEntry> out;
    uint32_t records = R32(SYM_Cutscenes);
    if (!R32(SYM_Player) || !records) return out;
    uint32_t count = std::min(R32(SYM_CutsceneCount), kMaxCutscenes);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t record = records + i * kCutsceneBytes;
        uint32_t name = R32(record);
        if (name) out.push_back({record, Upper(ReadCString(name, kMaxCutsceneName))});
    }
    return out;
}

bool CanPlayCutscene() { return InPlay(); }

void PlayCutscene(uint32_t record) { g_cutscene_queued = record; }

int GameTime() {
    if (!R32(SYM_Player)) return -1;
    int hour = g_hour_queued;
    return hour < 0 ? ClockMinutes() : hour * kMinutesPerHour;
}

void SetGameHour(int hour) { g_hour_queued = hour; }

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(Game_Frame));
PPC_EXTERN_FUNC(GUEST_ORIG(Human_TakeDamage));
PPC_EXTERN_FUNC(GUEST_ORIG(Script_AmmoInfinite));
PPC_EXTERN_FUNC(GUEST_ORIG(Weapon_Fire));
PPC_EXTERN_FUNC(GUEST_ORIG(Human_PlayAction));

// the main loop's frame, where anti latency starts it; a queued mission waits out a pause and is dropped once
// another one runs
PPC_FUNC(GUEST(Game_Frame)) {
    gpu::latency::SimulationStart();
    W8(SYM_AmmoInfinite, sr::Get().infinite_ammo || g_script_ammo);
    UpdateLoadout(ctx);
    UpdateNotoriety(ctx);
    UpdateRespect();
    UpdateSprint();
    UpdateClock(ctx);
    UpdateCutscene(ctx);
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

// the script's own setting, kept for when INFINITE AMMO is off
PPC_FUNC(GUEST(Script_AmmoInfinite)) {
    GUEST_ORIG(Script_AmmoInfinite)(ctx, base);
    g_script_ammo = R8(SYM_AmmoInfinite) != 0;
}

// (r3 human, r4 target, r5 aim point, r6) an infinite ammo launcher fires again while held once its next shot is due,
// never empties and plays no fire animation, which shows loading the next rocket
PPC_FUNC(GUEST(Weapon_Fire)) {
    uint32_t weapon = InfiniteLauncher(uint32_t(ctx.r[3]));
    if (!weapon) {
        GUEST_ORIG(Weapon_Fire)(ctx, base);
        return;
    }
    uint32_t next_shot = weapon + kWeaponNextShot;
    bool due = int32_t(R32(next_shot)) < 0 || CallGuest(ctx, SYM_Timer_Due, {next_shot});
    if (due) W8(weapon + kWeaponFlags, R8(weapon + kWeaponFlags) & ~kTriggerHeld);
    KeepLoaded(weapon);
    uint32_t loaded = R32(weapon + kWeaponLoaded);
    g_launcher_firing = true;
    GUEST_ORIG(Weapon_Fire)(ctx, base);
    g_launcher_firing = false;
    if (R32(weapon + kWeaponLoaded) < loaded) CallGuest(ctx, SYM_Timer_Start, {next_shot, kLauncherRefireMs});
    KeepLoaded(weapon);
}

PPC_FUNC(GUEST(Human_PlayAction)) {
    if (g_launcher_firing) {
        ctx.r[3] = 0;
        return;
    }
    GUEST_ORIG(Human_PlayAction)(ctx, base);
}
