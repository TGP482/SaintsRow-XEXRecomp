// NEXT WEAPON, PREVIOUS WEAPON and WEAPON SLOT: the radial's own close equips the slot a press picks or steps to, as letting the radial go
// there would, its open sound and pause left out
#include "common/weapon_keys.h"

#include <cstdlib>

#include "common/keys.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// RadialSlots' sectors in order round the radial, slot 0 bare fists (-1)
constexpr int kSlots = 8;
constexpr uint32_t kSlotLockedStride = 0x14;

uint32_t SlotItem(int slot) { return R32(SYM_RadialSlots + slot * 4); }

bool SlotLocked(int slot) { return R8(SYM_RadialSlotLocked + slot * kSlotLockedStride) != 0; }

// the radial would equip it if let go there
bool Usable(int slot) { return SlotItem(slot) && !SlotLocked(slot); }

// the slot holding the player's held item, fists when nothing is held
int HeldSlot(uint32_t player) {
    uint32_t held = R32(player + XDK_Human_HeldItem);
    for (int i = 1; i < kSlots; i++)
        if (held && SlotItem(i) == held) return i;
    return 0;
}

// the next filled slot the radial would let go on, from where in the given direction; where itself when none
int NextFilled(int from, int direction) {
    for (int i = 1; i < kSlots; i++) {
        int slot = (from + direction * i + kSlots) % kSlots;
        if (Usable(slot)) return slot;
    }
    return from;
}

// RadialVehicle as the radial's open sets it, which Radial_Fill locks the slots by
void FillSlots(PPCContext& ctx, uint32_t player) {
    bool vehicle = (CallGuest(ctx, SYM_Human_Driving, {player}) & 0xFF) != 0;
    if (!vehicle) vehicle = (CallGuest(ctx, SYM_Human_Passenger, {player}) & 0xFF) != 0;
    W8(SYM_RadialVehicle, vehicle);
    CallGuest(ctx, SYM_Radial_Fill, {});
}

}  // namespace

namespace sr {

void UpdateWeaponKeys(PPCContext& ctx, bool radial_shown) {
    int steps = keys::TakeWeaponSteps();
    int pick = keys::TakeWeaponPick();
    uint32_t player = R32(SYM_Player);
    if ((!steps && pick < 0) || radial_shown || !player) return;
    FillSlots(ctx, player);
    int held = HeldSlot(player);
    int slot = pick >= 0 && Usable(pick) ? pick : held;
    for (int i = 0; i < std::abs(steps); i++) slot = NextFilled(slot, steps > 0 ? 1 : -1);
    if (slot == held) return;
    W32(SYM_RadialSlot, uint32_t(slot));
    W32(SYM_RadialFood, 0);
    // the close unpauses the game when the radial paused it on open, which never happened here
    uint8_t pauses = R8(SYM_RadialPauses);
    W8(SYM_RadialPauses, 0);
    CallGuest(ctx, SYM_Radial_Close, {});
    W8(SYM_RadialPauses, pauses);
}

}  // namespace sr
