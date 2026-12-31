// FIRST PERSON: the player's arms keep hold of the gun where the view has it
#pragma once
#include <cstdint>

#include "common/head_view.h"
#include "common/place.h"

struct PPCContext;

namespace sr {

struct SteeringWheel;

// what a shot's animation does to the gun: how it is turned and how many metres it is off where the gun is held to fire
Place OffReady(PPCContext& ctx, uint32_t model, uint32_t anims);

// writes the arms' bones of the model's palette. The eyes are off the body's middle, and off them gun is where the
// game's pose has it and held where it goes. The prop is what his right hand has in that pose, off the body too
void PoseArms(PPCContext& ctx, uint32_t model, uint32_t anims, const Place& eyes, const Place& gun, const Place& held,
              const Place& prop);

// a gun off its owner's place, where the game's pose has it and where it is held
struct HeldGun {
    Place from, to;
    bool left = false;    // the hand it is in
    float share = 0.0f;  // of the way the arms have gone along with it
    Place eyes;           // the view it is held under
};

// writes all of the model's palette for a body at own. Its hands stay on what the game's animation has them on, the
// right one takes the wheel or they go with the gun, which comes back as far as the arm reaches. The wheel is off own,
// as is the neck this returns
Vec PoseUpright(PPCContext& ctx, uint32_t model, uint32_t anims, const Place& own, const Upright& upright,
                const SteeringWheel& wheel, HeldGun& gun);

// leaves only the arms on a gun in a car in the palette, or all but those. What goes shrinks into the shoulders
void SplitArms(uint32_t anims, uint32_t palette, bool gun_in_left, bool arms);

}  // namespace sr
