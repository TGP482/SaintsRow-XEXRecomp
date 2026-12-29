// FIRST PERSON: the player's eyes as the camera, with its own body in view. On foot the arms and gun are held to them
#pragma once
#include <cstdint>

#include "common/place.h"

struct PPCContext;

namespace sr {

// a human's anim player, and one of its bones off the body's middle
uint32_t Anims(PPCContext& ctx, uint32_t human);
Place BonePlace(uint32_t anims, uint32_t bone);

// the last camera update looked through the player's eyes
bool FirstPerson();

// each frame the player's controls run: takes the bind
void UpdateFirstPerson();

// the shoulder camera's spot in first person, false leaves it to the caller
bool PlaceFirstPerson(PPCContext& ctx, uint32_t camera, uint32_t player);

// before the follow camera's yaw: keeps it from turning on its own to trail the player
void StopTrailing();

// trades the follow camera's pitch limits for first person's, and back on the next call
void SwapPitchLimits();

}  // namespace sr
