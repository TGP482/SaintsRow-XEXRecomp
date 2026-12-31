// FIRST PERSON: the player's body casts its shadow without being drawn, and never onto the arms and gun in view
#pragma once
#include <cstdint>

namespace sr {

// what Frame_Build has queued of the player this frame, the body in its place and then what is held to the eyes
void AddUnseen(uint32_t entry);
void AddHeld(uint32_t entry);

// render threads: what an entry draws is part of the arms and gun in view
bool IsHeld(uint32_t object);

// how much of its depth that keeps this frame, in front of anything it would go through
float HeldDepth();
bool HeldOnFoot();  // and not in a car

}  // namespace sr
