// STEERING WHEEL: in first person the wheel of the car the player is in turns with its front tyres, and his right hand
// goes round with it while he drives
#pragma once
#include <cstdint>

#include "common/place.h"

namespace sr {

struct SteeringWheel {
    Place at;  // turned, its middle level with the rim, forward down the column
    float rim = 0.0f;  // metres from the middle to that of the rim
    float held = 0.0f;  // how far his hand has taken hold of it
};

// each frame, the render thread idle and nothing queued yet. No player is 0
void TurnSteeringWheel(uint32_t player, bool drives);

// of the car he is in, in the world
const SteeringWheel& WheelInHand();

// a mesh the frame has queued to draw, where it is and its entry
void QueuedMesh(uint32_t mesh, uint32_t place, uint32_t entry);

}  // namespace sr
