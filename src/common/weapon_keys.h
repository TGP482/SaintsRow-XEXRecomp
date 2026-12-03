// the weapon binds: NEXT WEAPON and PREVIOUS WEAPON step round the weapon radial without opening it, WEAPON SLOT
// picks one of its slots, ITEM uses one of its d-pad slots
#pragma once

struct PPCContext;

namespace sr {

// game thread, each frame the player's controls run: equips what the presses since the last call pick, none while
// the radial or a combo minigame is up
void UpdateWeaponKeys(PPCContext& ctx, bool radial_shown);

}  // namespace sr
