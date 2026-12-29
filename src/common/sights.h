// FIRST PERSON: where each gun's sights are on its model
#pragma once
#include <string_view>

#include "common/place.h"

namespace sr {

// off the model's middle, in metres. No distance is a gun that isn't raised to the eye
struct Sights {
    Vec rear, front;
    float distance = 0.0f;  // of the rear one from the eye
    float lean = 0.0f;      // degrees the model's top leans to the right
};

// by the name in weapons.xtbl
Sights SightsOf(std::string_view gun);

// takes the gun to the eye with the front sight behind the rear one, right and up being its own once there
Place AtEye(const Sights& sights, Vec right, Vec up);

}  // namespace sr
