// FIRST PERSON: in the water
#pragma once
#include <cstdint>

#include "common/place.h"

namespace sr {

bool Swims(uint32_t player);

// 0 to 1 as he goes from his feet to swimming
float Swimming();

// each camera update: from his eyes as he stands to where they float. The neck is off the body's middle
Vec FloatingEyes(uint32_t player, Vec eyes, Vec neck);

// keeps the view out of the water he or his car is in, there is nothing to see under it
Vec OverWater(uint32_t player, Vec eyes);

// where his body is with the neck under those eyes, level in the water however far the view tilts
Place SwimmingBody(uint32_t player, const Place& view, Vec neck);

}  // namespace sr
