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

// each frame, as the renderer gets its camera
void PlaceHeadView(PPCContext& ctx);

}  // namespace sr
