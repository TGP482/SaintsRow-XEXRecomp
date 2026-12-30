// FIRST PERSON off the feet: in vehicles and ragdolls the view sits on the head and turns only as far as a head can
#pragma once
#include <cstdint>

#include "common/place.h"

struct PPCContext;

namespace sr {

inline constexpr Vec kEyesOffNeck = {0, 0.2f, 0.107f};

// walking, swimming, jumping, climbing or falling
bool OnFeet(uint32_t player);

// the last camera update was in first person, off the feet
bool ByHead();

// after the follow camera's yaw and pitch: takes what the look input turned them by. The mouse's part in radians
void TurnHead(double mouse_yaw);
void NodHead(bool level);

// the follow camera's own spot and way, for what the game aims from
void HoldCamera();

// getting in and out of cars and shooting from them his own body is drawn upright under the view, the game's bends over
// into it
struct Upright {
    Place neck;
    float share = 0.0f;   // of the way there from the game's pose
    float seated = 0.0f;  // his hips and legs stay in the seat and his back leans over to the neck
};
const Upright& UprightBody();

// 0 to 1, how far the view has settled into a vehicle
float InVehicle();

// where the frame looks from, without the turn a neck crack gives his head. His body and gun don't go with that
Place LevelEyes();

// each frame, as the renderer gets its camera
void PlaceHeadView(PPCContext& ctx);

}  // namespace sr
