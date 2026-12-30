// STEERING WHEEL: in first person the wheel of the car the player is in turns with its front tyres, and his right hand
// goes round with it while he drives
#pragma once
#include <cstdint>

#include "common/place.h"

namespace sr {

struct SteeringWheel {
    Place at;  // turned, its middle level with the rim, forward down the column
    float turned = 0.0f;  // radians to the right
    float held = 0.0f;  // how far his hand has taken hold of it
};

// each frame, the render thread idle and nothing queued yet. No player is 0
void TurnSteeringWheel(uint32_t player, bool drives);

// of the car he is in, in the world
const SteeringWheel& WheelInHand();

// its rim cut through, radians to the right of its top
struct RimCut {
    Vec at;  // the middle of the cut, off the wheel's
    float thick;
};
RimCut CutRim(float right);

// a mesh the frame has queued to draw, where it is and its entry
void QueuedMesh(uint32_t mesh, uint32_t place, uint32_t entry);

}  // namespace sr
