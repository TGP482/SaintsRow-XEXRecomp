// FIRST PERSON: the player's arms keep hold of the gun where the view has it
#pragma once
#include <cstdint>

#include "common/place.h"

struct PPCContext;

namespace sr {

// writes the arms' bones of the model's palette. The eyes are off the body's middle, and off them gun is where the
// game's pose has it and held where it goes
void PoseArms(PPCContext& ctx, uint32_t model, uint32_t anims, const Place& eyes, const Place& gun, const Place& held);

// writes all of the palette of a body at own. Its hips, back and shoulders go upright under the neck, by share of the
// way from the game's pose, and its hands stay on what the game's animation has them on. Returns the neck off own
Vec PoseUpright(uint32_t palette, uint32_t anims, const Place& own, const Place& neck, float share);

}  // namespace sr
