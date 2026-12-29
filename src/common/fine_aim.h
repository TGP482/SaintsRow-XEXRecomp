// FINE AIM: the over the shoulder camera the game shipped with but left off every button
#pragma once

struct PPCContext;

namespace sr {

inline constexpr float kNormalFov = 60.0f;  // horizontal degrees at 4:3, the game's on foot

// game thread, each frame the player's controls run: starts or ends it on a press, and ends it once the player
// can't aim
void UpdateFineAim(PPCContext& ctx);

// once the frame's zoom is set: keeps the crosshair at its height on screen while fine aim zooms
void LiftAim();

// the shoulder camera is up; any thread
bool FineAiming();

// Saints Row 2's spread and crosshairs, with FINE AIM on and always in first person
bool FineAimGuns();

}  // namespace sr
