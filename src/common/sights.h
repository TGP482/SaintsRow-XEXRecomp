// FIRST PERSON: where each gun's sights are on its model, and where it is held
#pragma once
#include <string_view>

#include "common/place.h"

namespace sr {

// radians the fingers turn at the knuckles and in all past the middle, the index finger's own, then the thumb's halves
// by how far they go along the hand, into the palm and to the thumb's side
struct Fingers {
    float knuckles, curled;
    float index, index_curled;
    Vec thumb, thumb_tip;
};
constexpr Fingers kOnGrip = {0.77f, 2.09f, 0.02f, 1.01f, {0.95f, 0.18f, 0.22f}, {0.98f, 0.14f, -0.1f}};
constexpr Fingers kUnderBarrel = {0.83f, 0.85f, 0.53f, 0.86f, {0.68f, 0.28f, 0.68f}, {0.63f, 0.02f, 0.78f}};

// his left hand works it. The seconds are where the sound has it back and shut, after a shot and into a reload, 0 where
// he doesn't
struct Pump {
    float far = 0.0f;  // metres it slides
    float shot[2]{}, reload[2]{};
    float from = 0.0f, to = 0.0f;  // along the model, the piece of it that slides. 0 where that is one with the gun
};

// off the model's middle, in metres. No distance is a gun that isn't raised to the eye
struct Sights {
    Vec rear{}, front{};
    float distance = 0.0f;  // of the rear one from the eye
    float lean = 0.0f;      // degrees the model's top leans to the right
    // from the game's hands to ones that touch the gun
    Vec left = {-0.013f, 0.025f, 0};
    Vec right = {-0.016f, 0, -0.006f};
    Fingers around = kUnderBarrel;  // the left hand
    // the trigger's, right ahead of that. 0 on a gun he doesn't spin. Or the middle of a stick
    Vec hole{};
    Pump pump{};
    Fingers grip = kOnGrip;  // the right hand
};

// by the name in weapons.xtbl
Sights SightsOf(std::string_view gun);

// takes the gun to the eye with the front sight behind the rear one, right and up being its own once there
Place AtEye(const Sights& sights, Vec right, Vec up);

}  // namespace sr
