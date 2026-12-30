// FIRST PERSON: where the eyes and the gun in hand are held, and how they sway
#pragma once
#include <cstdint>

#include "common/place.h"
#include "common/sights.h"

namespace sr {

// each camera update: how far to the right and up steps and landings push the eyes
Vec SwayEyes(uint32_t player);

// each frame drawn: from where the game's pose has the gun, its grip and the chest, off the eyes, to where the gun
// goes. off_ready is OffReady's, into how many seconds his action has played, -1 for none
Place HoldGun(uint32_t player, const Place& gun, Vec grip, const Place& chest, const Place& off_ready, float into);

// each frame in a seat, then 0 to 1 as his gun comes up to shoot from there
void RaiseCarGun(uint32_t player, float seconds);
float CarGunUp();

// how much of that takes both hands, short guns and reloads don't
float CarGunBothHands();

// the same as HoldGun for that, mirrored for a gun in the left hand
Place HoldCarGun(uint32_t player, const Place& gun, Vec grip, bool left);

// how much of the gun is held up at the view, 0 leaves it to the game's pose
float GunHeld();

// how far into a melee it is
float GunSwung();

// how much a shot has him work a pump or load a rocket, the left hand does that as the game has it
float GunWorked();

// the same as GunHeld, but a reload keeps the right hand on the grip
float GunGripped();

// 0 carried, 1 in the firing pose
float GunFiring();

// 0 to 1 as a sprint brings the arms up
float GunSprint();

// 0 to 1 as fine aim brings the sights to the eye
float GunAimed();

// brings a hand onto the gun, along the gun's right, up and forward
Vec HandShift(bool right);

// and closes the left one around it
const Fingers& LeftFingers();

// horizontal degrees at 4:3 fine aim zooms to with what is in hand
float AimedFov(uint32_t player);

bool BareHands();

// where a sprint has the wrist of a hand with no gun off the eyes, thumb up and forward along the forearm
Place RunningHand(bool right);

// a shot leaves the gun in hand
void KickGun();

}  // namespace sr
