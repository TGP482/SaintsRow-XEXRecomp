// FINE AIM: the over the shoulder camera the game shipped with but left off every button
#pragma once

struct PPCContext;

namespace sr {

// game thread, each frame the player's controls run: starts or ends it on a press, and ends it once the player
// can't aim
void UpdateFineAim(PPCContext& ctx);

// the shoulder camera is up; any thread
bool FineAiming();

}  // namespace sr
