// FIRST PERSON: the player's arms keep hold of the gun where the view has it
#pragma once
#include <cstdint>

#include "common/place.h"

struct PPCContext;

namespace sr {

// writes the arms' bones of the model's palette. gun is where the game's pose has it and held where it goes, off the
// body's middle. steady is how much of the grip is the standing one, firing how far that is to the firing one
void PoseArms(PPCContext& ctx, uint32_t model, uint32_t anims, const Place& gun, const Place& held, float steady,
              float firing);

}  // namespace sr
