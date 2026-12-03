// NEXT WEAPON, PREVIOUS WEAPON and WEAPON SLOT: the radial's own close equips the slot a press picks or steps to, as
// letting the radial go there would, its open sound and pause left out. ITEM uses the food or drink in that d-pad slot
// through the same close.
#include "common/weapon_keys.h"

#include <cstdlib>

#include "common/keys.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// RadialSlots' sectors in order round the radial, slot 0 bare fists (-1)
constexpr int kSlots = 8;
constexpr uint32_t kSlotLockedStride = 0x14;

// XDK_Human_Items: a ring of up to 4 items, +0 the next, +0x14 its d-pad slot (8229DFB0)
constexpr int kItemSlots = 4;
constexpr uint32_t kItemNext = 0;
constexpr uint32_t kItemSlot = 0x14;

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

// the food or drink the player carries in that d-pad slot, 0 for none
uint32_t CarriedItem(uint32_t player, int slot) {
    uint32_t first = R32(player + XDK_Human_Items);
    uint32_t item = first;
    for (int i = 0; item && i < kItemSlots; i++) {
        if (R32(item + kItemSlot) == uint32_t(slot)) return item;
        item = R32(item + kItemNext);
        if (item == first) break;
    }
    return 0;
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
    int item_slot = keys::TakeItemPick();
    uint32_t player = R32(SYM_Player);
    if ((!steps && pick < 0 && item_slot < 0) || radial_shown || !player) return;
    FillSlots(ctx, player);
    int held = HeldSlot(player);
    int slot = pick >= 0 && Usable(pick) ? pick : held;
    for (int i = 0; i < std::abs(steps); i++) slot = NextFilled(slot, steps > 0 ? 1 : -1);
    uint32_t item = item_slot >= 0 ? CarriedItem(player, item_slot) : 0;
    if (slot == held && !item) return;
    W32(SYM_RadialSlot, uint32_t(slot));
    W32(SYM_RadialFood, item);
    // the close unpauses the game when the radial paused it on open, which never happened here
    uint8_t pauses = R8(SYM_RadialPauses);
    W8(SYM_RadialPauses, 0);
    CallGuest(ctx, SYM_Radial_Close, {});
    W8(SYM_RadialPauses, pauses);
}

}  // namespace sr
