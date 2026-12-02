// the weapon binds: NEXT WEAPON and PREVIOUS WEAPON step round the weapon radial without opening it
#pragma once

struct PPCContext;

namespace sr {

// game thread, each frame the player's controls run: equips what the presses since the last call step to, none while
// the radial or a combo minigame is up
void UpdateWeaponKeys(PPCContext& ctx, bool radial_shown);

}  // namespace sr
