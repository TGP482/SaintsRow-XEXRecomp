// LEANING OUT: in first person the driver or a passenger who turns far enough to his window looks back from outside it
#pragma once
#include <cstdint>

namespace sr {

// sitting in a car, not on the way in, out or across
bool Settled(uint32_t player);

// one that drives
bool AtTheWheel(uint32_t player);

// Settled, or closing the door behind him or getting out
bool InsideCar(uint32_t player);

// still on his way to a car, opening its door or pulling someone out, then past that
bool OutsideCar(uint32_t player);
bool GettingIn(uint32_t player);
bool ShutsDoor(uint32_t player);

// the game's animation has him, from the door until he sits or stands
bool InTransit(uint32_t player);

// the side his window is on, -1 left and 1 right
float WindowSide(uint32_t player);

// each frame in a seat, with the radians his head is turned to the right. WindowSide while the view leans out, 0 while
// he sits back
float LeanSide(uint32_t player, float turned);

}  // namespace sr
