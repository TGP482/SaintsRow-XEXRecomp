// FIRST PERSON: where the eyes and the gun in hand are held, and how they sway
#pragma once
#include <cstdint>

#include "common/place.h"
#include "common/sights.h"

namespace sr {

// each camera update: how far to the right and up steps and landings push the eyes
Vec SwayEyes(uint32_t player);

// what he does: seconds into it, -1 for nothing, and from when until when its animation spins the gun in his hand
struct Action {
    float into = -1.0f;
    float spins = 0.0f, spun = 0.0f;
    bool other = false;  // the second of the two idles a gun has
};

// each frame drawn: from where the game's pose has the gun, its grip and the chest, off the eyes, to where the gun
// goes. off_ready is OffReady's
Place HoldGun(uint32_t player, const Place& gun, Vec grip, const Place& chest, const Place& off_ready,
              const Action& doing);

// each frame in a seat, then 0 to 1 as his gun comes up to shoot from there
void RaiseCarGun(uint32_t player, float seconds);
float CarGunUp();

// how much of that takes both hands, short guns and reloads don't
float CarGunBothHands();

// the same as HoldGun for that, mirrored for a gun in the left hand
Place HoldCarGun(uint32_t player, const Place& gun, Vec grip, bool left);

// how much of the gun is held up at the view, 0 leaves it to the game's pose
float GunHeld();

// each frame after HoldGun: the turn an idle gives the gun around his finger or in the air, then 0 to 1 as the hand
// goes there
Place SpunGun();
float GunSpinning();

// where on the gun that is
Vec TriggerHole();

// 0 to 1 as an idle brings his left hand up to work on a short gun
float GunHandled();

// what it works with, on the gun
struct LeftHand {
    Place wrist;
    float on_slide = 0.0f;  // 0 to 1 as it closes over the slide
    bool passes = false;    // it holds a thing like the right one does, wrist is where that thing is
    float closed = 0.0f;    // 0 to 1 around that
    bool magazine = false;  // he has it out for a look
    Place magazine_at;
};
const LeftHand& GunLeftHand();

// 0 to 1 as one takes it off a long gun
float GunLetGo();

// 0 to 1 in an idle, then how fast it turns the gun
float GunLooked();
float GunTurning();

// 0 to 1 as he cracks his neck with a launcher on the shoulder
float NeckCracks();

// how far into a melee it is
float GunSwung();

// how much a shot has him load a rocket, the left hand does that as the game has it
float GunWorked();

// the same as GunHeld, but a reload keeps the right hand on the grip
float GunGripped();

// 0 to 1 in the pose of a reload
float GunReloads();

// how many hands are on what he swings or throws, 0 with a gun or nothing
uint32_t MeleeHands();
bool FreeHandHangs();  // the other one isn't doing anything
bool HandEmpty();      // what he had in it is thrown
bool PutsAway();       // it goes down before he eats, drinks or smokes
bool Consumes();       // and that is what his hands do now
float HandOpen();      // 0 to 1 while an idle has that in the air

// a hand on what he eats or drinks, its wrist off that
struct Grasp {
    Place wrist;
    Fingers closed;
};
struct Meal {
    const Grasp* right = nullptr;  // none for what the animation has him hold well
    const Grasp* left = nullptr;
    float held = 0.0f;  // 0 to 1
};
const Meal& MealHands();

// 0 to 1 with the pump back, of the gun in hand
float PumpedBack();
const Pump& GunPump();

// 0 carried, 1 in the firing pose
float GunFiring();

// 0 to 1 as a sprint brings the arms up
float GunSprint();

// 0 to 1 as fine aim brings the sights to the eye
float GunAimed();

// brings a hand onto the gun, along the gun's right, up and forward
Vec HandShift(bool right);

// and closes it around that
const Fingers& LeftFingers();
const Fingers& RightFingers();

// horizontal degrees at 4:3 fine aim zooms to with what is in hand
float AimedFov(uint32_t player);

bool BareHands();

// where a sprint has the wrist of a hand with no gun off the eyes, thumb up and forward along the forearm
Place RunningHand(bool right);

// a shot leaves the gun in hand
void KickGun();

}  // namespace sr
