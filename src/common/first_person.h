// FIRST PERSON: the player's eyes as the camera on foot, with the arms and gun of its own body in view
#pragma once
#include <cstdint>

struct PPCContext;

namespace sr {

// the last camera update looked through the player's eyes
bool FirstPerson();

// game thread, each frame the player's controls run: takes the bind and keeps the gun up
void UpdateFirstPerson(PPCContext& ctx);

// the shoulder camera's spot in first person, false leaves it to the caller
bool PlaceFirstPerson(uint32_t camera, uint32_t player);

// before the follow camera's yaw: keeps it from turning on its own to trail the player
void StopTrailing();

// trades the follow camera's pitch limits for first person's, and back on the next call
void SwapPitchLimits();

}  // namespace sr
