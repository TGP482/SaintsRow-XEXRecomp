// LEANING OUT: in first person the driver or a passenger who turns far enough to his window looks back from outside it
#pragma once
#include <cstdint>

namespace sr {

// sitting in a car, not on the way in, out or across
bool Settled(uint32_t player);

// the side his window is on, -1 left and 1 right
float WindowSide(uint32_t player);

// each frame in a seat, with the radians his head is turned to the right. WindowSide while the view leans out, 0 while
// he sits back
float LeanSide(uint32_t player, float turned);

}  // namespace sr
