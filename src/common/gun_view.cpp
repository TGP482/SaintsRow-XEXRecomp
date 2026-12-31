// FIRST PERSON: long guns are carried as the game's own idle has them and short ones upright, and they go to the
// game's firing pose to shoot. Fine aim brings the sights to the eye, short guns still on their side. Reloads and the
// like play as they are, brought up the same way
#include "common/gun_view.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>
#include <random>
#include <span>

#include "common/fine_aim.h"
#include "common/head_view.h"
#include "common/swim.h"
#include "kernel/kernel.h"

using namespace kernel;

namespace sr {
namespace {

// human
constexpr uint32_t kFeet = 0x14;
constexpr uint32_t kState = 0x1FC;
constexpr uint32_t kStanding = 0;  // kStates
constexpr uint32_t kJumping = 2;
constexpr uint32_t kFalling = 4;
constexpr uint32_t kGait = 0x200;
constexpr uint32_t kSprint = 3;           // a kGait
constexpr uint32_t kAction = 0x2F4;       // the one it plays, -1 for none
constexpr uint32_t kStandFire = 0x440;    // its own stand fire action
constexpr uint32_t kGuns = 0x30;          // XDK_Human_FootActions bits
constexpr uint32_t kRaised = 0x80000000;  // an XDK_Human_PoseFlags bit, up to shoot
constexpr uint32_t kFirstFire = 0x7E;     // actions
constexpr uint32_t kLastFire = 0x9E;
// first and last of the ones that leave the hands alone: jumps, falls and shuffles, crouching, turns, stops, the gun
// going up and down, stops from a pose
constexpr uint32_t kLegActions[][2] = {{0x20, 0x3F},   {0x74, 0x75},   {0x122, 0x127},
                                       {0x14C, 0x150}, {0x21F, 0x226}, {0x22F, 0x230}};
constexpr uint32_t kLastIdle = 8;
constexpr uint32_t kFirstMelee = 0xAE;
constexpr uint32_t kLastMelee = 0xB1;
constexpr uint32_t kFirstReload = 0xA4;
constexpr uint32_t kLastReload = 0xA8;
constexpr uint32_t kFirstAttack = 0x76;  // with what is in his hand
constexpr uint32_t kGroundAttack = 0x7C;  // on somebody who lies there
constexpr uint32_t kLastAttack = 0x7D;
constexpr uint32_t kFirstThrow = 0xF2;
constexpr uint32_t kLastThrow = 0xF7;
constexpr uint32_t kFirstConsume = 0x12B;
constexpr uint32_t kLastConsume = 0x13C;
constexpr uint32_t kConsumed = 0x94C;  // what he eats, drinks or smokes, 0 once he threw it away
// the held item, its gun and that one's type
constexpr uint32_t kItemType = 8;  // 0 for bare hands
constexpr uint32_t kItemGun = 0x10;
constexpr uint32_t kGunType = 8;
constexpr uint32_t kGunLoaded = 0x10;  // rounds
constexpr uint32_t kGunReload = 0x1C;  // when it is done, -1 while not reloading
constexpr uint32_t kTypeClass = 0x14;  // pistol, smg, rifle, shotgun, launcher
constexpr uint32_t kTypeUse = 0x64;    // below 2 shoots, then thrown and melee
constexpr uint32_t kThrows = 2;
constexpr uint32_t kTypeRefire = 0x7A;  // u16 ms between shots

constexpr float kInch = 0.0254f;
constexpr float kDegree = std::numbers::pi_v<float> / 180.0f;
constexpr float kTurn = 2.0f * std::numbers::pi_v<float>;

// how a gun is held: the grip off the eyes in metres, then its right, up and forward
constexpr Place kLongCarry = {{0.13f, -0.22f, 0.38f},
                              {{0.59f, 0.63f, 0.5f}, {-0.54f, 0.77f, -0.34f}, {-0.6f, -0.07f, 0.8f}}};
constexpr Place kLongFire = {{0.12f, -0.2f, 0.38f},
                              {{0.96f, 0.27f, 0.01f}, {-0.27f, 0.96f, -0.01f}, {-0.01f, 0, 1}}};
// across his mouth like his walk has them (gml1_ps_walk), only further from the eyes. SMGs are longer and go more to
// the side
constexpr Place kShortCarry = {{0.18f, -0.18f, 0.42f},
                              {{0.85f, 0.5f, 0.19f}, {-0.15f, 0.57f, -0.81f}, {-0.51f, 0.65f, 0.56f}}};
constexpr Place kSmgCarry = {{0.23f, -0.2f, 0.43f},
                              {{0.84f, 0.5f, 0.19f}, {-0.2f, 0.62f, -0.76f}, {-0.5f, 0.6f, 0.62f}}};
constexpr Place kShortFire = {{0.15f, -0.12f, 0.42f},
                              {{-0.04f, 1, 0.05f}, {-1, -0.04f, -0.02f}, {-0.01f, -0.05f, 1}}};
// held up to swing or throw, by the handle with its other end up
constexpr Place kBatCarry = {{0.16f, -0.08f, 0.65f},
                              {{0.82f, -0.48f, 0.3f}, {0.22f, 0.76f, 0.61f}, {-0.52f, -0.44f, 0.73f}}};
constexpr Place kStickCarry = {{0.19f, -0.17f, 0.52f},
                              {{0.92f, -0.35f, 0.2f}, {0.21f, 0.84f, 0.5f}, {-0.34f, -0.42f, 0.84f}}};
constexpr Place kKnifeCarry = {{0.19f, -0.14f, 0.44f},
                              {{0.97f, -0.12f, 0.21f}, {0.06f, 0.96f, 0.28f}, {-0.23f, -0.26f, 0.94f}}};
constexpr Place kThrownCarry = {{0.18f, -0.1f, 0.42f},
                              {{0.98f, -0.07f, 0.21f}, {0.03f, 0.98f, 0.2f}, {-0.22f, -0.19f, 0.96f}}};
// from a seat a gun is closer, the arm that holds it isn't stretched out through the windscreen
constexpr Vec kCarShort = {0.15f, -0.11f, 0.36f};
constexpr Vec kCarLong = {0.13f, -0.17f, 0.34f};
constexpr Place kCarReload = {{0.07f, -0.16f, 0.36f},
                              {{0.94f, 0.0f, 0.34f}, {-0.14f, 0.91f, 0.4f}, {-0.31f, -0.42f, 0.85f}}};
// a long one stays level, only lower
constexpr Vec kCarLongReload = {0.09f, -0.21f, 0.38f};
constexpr float kCarUpSeconds = 0.25f;
constexpr float kCarDownSeconds = 0.4f;
constexpr Vec kCarLowered = {0, -0.32f, -0.08f};
constexpr float kCarLag = 0.35f;  // degrees behind a turn of the view, for each a 60th of a second
// a sprint swings between two of these, a step to each. A fist goes by its wrist, thumb up and along the forearm
struct Swing {
    Place back, front;
};
constexpr Swing kFist = {{{0.31f, -0.29f, 0.42f},
                          {{0.99f, 0.1f, 0.13f}, {-0.09f, 0.99f, -0.07f}, {-0.14f, 0.06f, 0.99f}}},
                         {{0.25f, -0.07f, 0.52f},
                          {{0.89f, 0.18f, 0.42f}, {0.18f, 0.71f, -0.68f}, {-0.42f, 0.68f, 0.6f}}}};
constexpr Swing kLongRun = {{{0.18f, -0.27f, 0.38f},
                             {{0.8f, 0.32f, 0.5f}, {-0.25f, 0.95f, -0.21f}, {-0.54f, 0.05f, 0.84f}}},
                            {{0.13f, -0.23f, 0.4f},
                             {{0.76f, 0.34f, 0.56f}, {-0.19f, 0.93f, -0.31f}, {-0.63f, 0.13f, 0.77f}}}};
constexpr Swing kBatRun = {{{0.23f, -0.02f, 0.53f},
                            {{0.86f, -0.41f, 0.31f}, {0.28f, 0.88f, 0.38f}, {-0.43f, -0.24f, 0.87f}}},
                           {{0.14f, -0.05f, 0.6f},
                            {{0.81f, -0.44f, 0.38f}, {0.12f, 0.77f, 0.63f}, {-0.57f, -0.47f, 0.68f}}}};
constexpr Swing kStickRun = {{{0.3f, -0.25f, 0.44f},
                              {{0.94f, -0.28f, 0.17f}, {0.22f, 0.92f, 0.32f}, {-0.24f, -0.27f, 0.93f}}},
                             {{0.23f, -0.1f, 0.5f},
                              {{0.93f, -0.17f, 0.34f}, {-0.02f, 0.87f, 0.49f}, {-0.38f, -0.46f, 0.8f}}}};
// what keeps a sprint loose: how far a hand swings out on its way, the lift of a step, how late the wrist turns and
// how much one stride differs from the next. A long gun rolls and nods with the steps as well
constexpr float kArc = 0.035f;    // metres
constexpr float kLift = 0.012f;
constexpr float kLongLift = 0.018f;
constexpr float kDrive = 0.3f;    // radians of the swing, up quicker than down
constexpr float kLate = 0.5f;
constexpr float kUneven = 0.08f;  // of the swing
constexpr float kTwist = 8.0f;    // degrees
constexpr float kLongTurn = 3.0f;
constexpr float kLongNod = 2.5f;
constexpr float kLongRoll = 4.0f;
constexpr float kStrides = 8.0f;  // until they repeat
constexpr float kSprintSeconds = 0.3f;
constexpr float kSprintOutSeconds = 0.5f;
constexpr float kFistPace = 1.5f;  // swings to a pair of steps
// a reload keeps the grip here, near the middle of the view, as if his chest was turned this far left.
// Steps swing his real one
constexpr Vec kShortReload = {0.06f, -0.13f, 0.5f};
constexpr Vec kLongReload = {0.05f, -0.15f, 0.45f};
constexpr float kReloadTurn = 32.0f;
// a shotgun goes this much of the way it does off his chest, about here
constexpr Vec kLoadsAt = {0.18f, -0.22f, 0.11f};
constexpr float kLoadMoves = 0.5f;
constexpr float kReloadSeconds = 0.5f;
constexpr int32_t kReloadEnd = 250;  // ms before it is done that the gun starts back
constexpr float kLookedSeconds = 0.4f;  // back when he does something else
// idles do what the game's have him do, the gun held calmer than there. A short one spins on his index finger, then he
// pulls the slide and looks it over. Or he takes the magazine out, has a look and puts it back first
constexpr Place kMagHeld = {{0.14f, 0, 0.46f},
                            {{0.85f, -0.32f, 0.43f}, {0.44f, 0.87f, -0.22f}, {-0.3f, 0.38f, 0.88f}}};
constexpr Place kMagTug = {{0.12f, -0.02f, 0.46f},
                           {{0.78f, -0.43f, 0.46f}, {0.52f, 0.85f, -0.08f}, {-0.36f, 0.3f, 0.88f}}};
constexpr Place kMagAside = {{0.2f, -0.05f, 0.47f},
                             {{0.91f, -0.15f, 0.37f}, {0.29f, 0.89f, -0.34f}, {-0.28f, 0.42f, 0.86f}}};
constexpr Place kMagBump = {{0.14f, 0.03f, 0.47f},
                            {{0.86f, -0.28f, 0.42f}, {0.43f, 0.84f, -0.32f}, {-0.27f, 0.46f, 0.85f}}};
constexpr Place kSlide = {{0.1f, -0.13f, 0.43f},
                          {{0.56f, 0.77f, 0.29f}, {-0.69f, 0.63f, -0.35f}, {-0.45f, 0, 0.89f}}};
constexpr Place kPushed = {{0.09f, -0.12f, 0.46f},
                           {{0.54f, 0.77f, 0.33f}, {-0.65f, 0.63f, -0.42f}, {-0.54f, 0.01f, 0.84f}}};
constexpr Place kSnapped = {{0.1f, -0.15f, 0.46f},
                            {{0.58f, 0.77f, 0.25f}, {-0.74f, 0.63f, -0.22f}, {-0.33f, -0.06f, 0.94f}}};
constexpr Place kSide = {{0.11f, -0.14f, 0.45f},
                         {{0.1f, 0.87f, -0.49f}, {-0.98f, 0, -0.2f}, {-0.17f, 0.5f, 0.85f}}};
constexpr Place kMuzzle = {{0.12f, -0.17f, 0.4f},
                           {{0.79f, -0.05f, 0.61f}, {0.11f, 0.99f, -0.07f}, {-0.61f, 0.12f, 0.79f}}};
// after the magazine he also turns the gun flat, holds it out by the slide and lets it roll over
constexpr Place kFlat = {{0.11f, -0.13f, 0.47f},
                         {{-0.32f, 0.85f, -0.43f}, {-0.94f, -0.33f, 0.05f}, {-0.1f, 0.42f, 0.9f}}};
constexpr Place kHeldOut = {{0.09f, -0.14f, 0.5f},
                            {{0.8f, 0.6f, 0.02f}, {-0.57f, 0.77f, -0.28f}, {-0.19f, 0.21f, 0.96f}}};
constexpr Place kRolled = {{0.12f, -0.15f, 0.49f},
                           {{0.1f, 0.94f, -0.32f}, {-0.99f, 0.11f, 0.02f}, {0.06f, 0.32f, 0.95f}}};
struct Key {
    float at;  // seconds into it
    const Place* pose;  // none for how it is carried
    Vec tilt{};   // degrees off that to the right, up and rolled right
    Vec shift{};  // metres
};
constexpr Key kAfterSpin[] = {{3.7f, nullptr},     {4.65f, &kSlide},  {4.9f, &kSlide},
                              {5.07f, &kPushed},   {5.15f, &kSnapped}, {5.4f, &kSlide},
                              {5.9f, &kSide},      {6.4f, &kSide, {5, 7, 14}, {0.01f, 0.015f, -0.02f}},
                              {6.85f, &kMuzzle},   {7.25f, &kMuzzle, {-7, 6, -9}, {-0.01f, 0.012f, 0}},
                              {7.85f, nullptr}};
constexpr Key kMagCheck[] = {{0, nullptr},        {0.6f, &kMagHeld},   {0.92f, &kMagHeld}, {1.12f, &kMagTug},
                             {1.45f, &kMagAside}, {1.85f, &kMagAside, {5, -4, 11}, {0.012f, -0.012f, 0}},
                             {2.12f, &kMagHeld},  {2.32f, &kMagBump},  {2.85f, &kSlide},   {3.1f, &kSlide},
                             {3.27f, &kPushed},   {3.35f, &kSnapped},  {3.6f, &kSlide},
                             {3.88f, &kSlide, {3, -2, -4}, {0.01f, 0.005f, 0}},
                             {4.25f, &kFlat},
                             {4.62f, &kFlat, {4, 3, -6}, {0.005f, 0.01f, 0.01f}},
                             {5.02f, &kHeldOut},
                             {5.35f, &kHeldOut, {2, -3, 3}, {0.004f, -0.005f, 0}},
                             {5.62f, &kHeldOut},
                             {6, &kRolled},
                             {6.22f, &kRolled, {4, -4, -4}, {0.004f, -0.005f, 0}},
                             {6.95f, nullptr}};
// the magazine off the grip: in it, pushed that far, just below, then up for a look at two sides. The game shows it
// from 0.9 to 2.4 s
constexpr Place kMagIn = {{0.002f, -0.01f, 0},
                          {{1, 0, 0}, {0, 0.98f, 0.19f}, {0, -0.19f, 0.98f}}};
constexpr Place kMagPushed = {{0, -0.07f, -0.01f},
                              {{1, 0, 0}, {0, 0.98f, 0.19f}, {0, -0.19f, 0.98f}}};
constexpr Place kMagBelow = {{0, -0.15f, -0.03f},
                             {{1, 0, 0}, {0, 0.98f, 0.19f}, {0, -0.19f, 0.98f}}};
constexpr Place kMagSeen = {{-0.22f, -0.04f, 0.03f},
                            {{0.98f, 0, 0.17f}, {-0.02f, 0.99f, 0.14f}, {-0.17f, -0.14f, 0.98f}}};
constexpr Place kMagTurned = {{-0.22f, -0.03f, 0.03f},
                              {{0.92f, -0.14f, -0.37f}, {0.18f, 0.98f, 0.08f}, {0.35f, -0.14f, 0.93f}}};
constexpr Key kMagazine[] = {{0, &kMagIn},        {0.92f, &kMagIn},     {1.2f, &kMagBelow}, {1.5f, &kMagSeen},
                             {1.8f, &kMagTurned}, {2.08f, &kMagBelow}, {2.33f, &kMagIn},  {3, &kMagIn}};
// his hand pushes it from below
constexpr Key kMagHand[] = {{0, &kMagPushed},    {0.92f, &kMagPushed}, {1.2f, &kMagBelow},  {1.5f, &kMagSeen},
                            {1.8f, &kMagTurned}, {2.08f, &kMagBelow},  {2.3f, &kMagPushed}, {3, &kMagPushed}};
// his left wrist on a magazine he holds by its lower end
constexpr Place kOnMagazine = {{-0.03f, -0.07f, -0.07f},
                               {{0.73f, -0.23f, -0.65f}, {-0.68f, -0.24f, -0.69f}, {0, 0.94f, -0.33f}}};
// his left wrist off the rear sight: coming down on the slide, on it and pulled back
constexpr Place kOverSlide = {{-0.136f, 0.115f, 0.042f},
                              {{-0.794f, -0.608f, 0.031f}, {-0.608f, 0.791f, -0.059f}, {0.011f, -0.066f, -0.998f}}};
constexpr Place kOnSlide = {{-0.086f, 0.02f, 0.032f},
                            {{-0.794f, -0.608f, 0.031f}, {-0.608f, 0.791f, -0.059f}, {0.011f, -0.066f, -0.998f}}};
constexpr Place kPulled = {{-0.086f, 0.02f, -0.013f},
                           {{-0.794f, -0.608f, 0.031f}, {-0.608f, 0.791f, -0.059f}, {0.011f, -0.066f, -0.998f}}};
// and with the gun held out, by the back of the slide, then on its side once that is on top
constexpr Place kOnBack = {{-0.09f, 0.015f, -0.055f},
                           {{-0.861f, -0.439f, 0.256f}, {-0.503f, 0.809f, -0.303f}, {-0.074f, -0.39f, -0.918f}}};
constexpr Place kOnSide = {{0.005f, 0.084f, -0.09f},
                           {{-0.988f, 0.152f, 0.006f}, {0.14f, 0.922f, -0.362f}, {-0.061f, -0.357f, -0.932f}}};
// or the gun lies across his open palm, then he has it round the front of the slide
constexpr Place kTurnsOver = {{-0.015f, 0.125f, 0.102f},
                              {{-0.431f, 0.314f, -0.846f}, {0.31f, 0.932f, 0.188f}, {0.847f, -0.181f, -0.499f}}};
constexpr Place kOnPalm = {{-0.01f, 0.075f, 0.1f},
                           {{0.773f, 0.338f, -0.537f}, {-0.422f, 0.906f, -0.039f}, {0.473f, 0.257f, 0.843f}}};
constexpr Place kRound = {{-0.103f, 0.052f, 0.1f},
                          {{0.119f, 0.328f, -0.937f}, {-0.76f, 0.637f, 0.126f}, {0.639f, 0.697f, 0.325f}}};
constexpr Place kOnFront = {{-0.125f, -0.04f, 0.15f},
                            {{-0.22f, -0.965f, 0.142f}, {-0.952f, 0.244f, 0.183f}, {-0.211f, -0.095f, -0.973f}}};
constexpr Key kSpinHand[] = {{4.45f, &kOverSlide, {0, 0, -14}}, {4.63f, &kOverSlide, {0, 0, -10}},
                             {4.83f, &kOnSlide},                {4.9f, &kOnSlide},
                             {5.07f, &kPulled},                 {5.16f, &kPulled},
                             {5.36f, &kOnSlide, {0, 0, 4}, {0, 0.008f, 0.07f}},
                             {5.58f, &kOnSlide, {0, 0, 10}, {0.02f, 0.03f, 0.08f}},
                             {5.78f, &kTurnsOver},
                             {6, &kOnPalm, {12, 16, 0}},
                             {6.4f, &kOnPalm, {16, 16, -6}, {-0.01f, -0.005f, 0.01f}},
                             {6.6f, &kRound},
                             {6.82f, &kOnFront},
                             {7.2f, &kOnFront, {3, 0, -3}, {0.005f, 0, -0.01f}},
                             {7.5f, &kOnFront, {0, 0, -14}, {-0.06f, 0.03f, 0}}};
constexpr Key kCheckHand[] = {{2.65f, &kOverSlide, {0, 0, -14}},
                              {2.83f, &kOverSlide, {0, 0, -10}},
                              {3.03f, &kOnSlide},
                              {3.1f, &kOnSlide},
                              {3.27f, &kPulled},
                              {3.36f, &kPulled},
                              {3.58f, &kOnSlide, {0, 0, 4}, {0, 0.008f, 0.07f}},
                              {3.8f, &kOnSlide, {0, 0, -4}, {0.005f, 0.02f, 0.08f}},
                              {4, &kOverSlide, {-25, 0, 10}, {0, 0, 0.06f}},
                              {4.75f, &kOnBack, {0, 0, 70}, {-0.08f, 0.04f, 0}},
                              {5.02f, &kOnBack},
                              {5.35f, &kOnBack, {0, 0, 2}, {0, 0, 0.004f}},
                              {5.62f, &kOnBack},
                              {6, &kOnSide},
                              {6.22f, &kOnSide, {}, {0.003f, 0.01f, -0.01f}},
                              {6.6f, &kOnSide, {0, 0, -14}, {-0.04f, 0.14f, 0}}};
constexpr float kToSlide = 2.4f;  // when his hand goes there from the magazine
constexpr float kToSlideSeconds = 0.4f;
constexpr float kRoundTheGun = 0.13f;  // metres to its left on the way there
// a long gun's top comes round for a look and rocks, then its other side. Or it rests muzzle up in his right hand and
// a launcher on the shoulder, with the left hand off and out of view
constexpr Place kTopSide = {{0.17f, -0.13f, 0.42f},
                            {{0.38f, 0.92f, 0.11f}, {-0.52f, 0.31f, -0.8f}, {-0.76f, 0.25f, 0.6f}}};
constexpr Place kTopRocked = {{0.17f, -0.14f, 0.42f},
                              {{0.08f, 0.95f, -0.29f}, {-0.64f, -0.17f, -0.75f}, {-0.76f, 0.25f, 0.6f}}};
constexpr Place kOtherSide = {{0.16f, -0.17f, 0.42f},
                              {{0.92f, 0.18f, 0.35f}, {-0.15f, 0.98f, -0.11f}, {-0.36f, 0.05f, 0.93f}}};
constexpr Place kMuzzleUp = {{0.24f, -0.15f, 0.42f},
                             {{0.97f, -0.04f, -0.25f}, {-0.15f, 0.69f, -0.71f}, {0.2f, 0.72f, 0.66f}}};
constexpr Place kOnShoulder = {{0.25f, -0.22f, 0.36f},
                               {{0.98f, 0.16f, -0.06f}, {-0.15f, 0.98f, 0.13f}, {0.08f, -0.12f, 0.99f}}};
constexpr Key kLookOver[] = {{1.1f, nullptr},
                             {1.45f, nullptr, {2, -3, 2}, {0.004f, -0.014f, 0}},
                             {2.4f, &kTopSide},
                             {2.95f, &kTopSide, {4, 2, -9}, {0, 0.012f, -0.01f}},
                             {3.4f, &kTopRocked},
                             {3.8f, &kTopSide, {-3, -2, 6}},
                             {4.2f, &kTopRocked, {2, 4, 8}, {0, 0.01f, 0}},
                             {4.9f, &kOtherSide},
                             {5.35f, &kOtherSide, {-5, 5, -8}, {-0.01f, 0.014f, -0.01f}},
                             {6.15f, nullptr}};
// swung up from a dip, it leans back, sinks, comes round for a look and drops back into his left hand
constexpr Key kRest[] = {{0.15f, nullptr},
                         {0.42f, nullptr, {0, -4, 0}, {0, -0.018f, 0}},
                         {1.05f, &kMuzzleUp, {0, 5, 0}, {-0.01f, 0.02f, 0}},
                         {1.65f, &kMuzzleUp, {1, -3, 2}, {-0.005f, -0.02f, 0}},
                         {2.4f, &kMuzzleUp, {-17, -3, 16}, {-0.015f, 0.005f, 0.01f}},
                         {3.0f, &kMuzzleUp, {-22, -5, 20}, {-0.015f, 0.012f, 0.01f}},
                         {3.65f, &kMuzzleUp, {2, 1, 1}, {-0.01f, -0.01f, 0}},
                         {4.0f, &kMuzzleUp, {0, 4, 1}, {-0.01f, 0.01f, 0}},
                         {4.85f, nullptr}};
// a tube has some weight to it as it lands, and he shrugs it into place
constexpr Key kShoulder[] = {{0.45f, nullptr},
                             {0.7f, nullptr, {0, -2, 0}, {0, -0.015f, 0}},
                             {1.3f, &kOnShoulder, {0, 4, 0}, {-0.02f, 0.03f, 0}},
                             {1.6f, &kOnShoulder, {1, -3, 2}, {-0.02f, -0.012f, 0}},
                             {2.15f, &kOnShoulder, {-3, 1, -3}, {-0.03f, 0, 0.01f}},
                             {2.5f, &kOnShoulder, {-1, 6, 3}, {-0.02f, 0.03f, 0}},
                             {2.8f, &kOnShoulder, {2, -2, 1}, {-0.015f, -0.008f, 0}},
                             {3.35f, &kOnShoulder, {-2, 1, -2}, {-0.02f, 0, 0}},
                             {4.25f, nullptr}};
struct LongIdle {
    std::span<const Key> keys;
    float off = 0.0f, on = 0.0f;  // seconds in that the left hand lets go and takes it again
};
constexpr LongIdle kLongIdles[] = {{kLookOver}, {kRest, 0.35f, 4.35f}};
constexpr LongIdle kLauncherIdle = {kShoulder, 1.0f, 3.6f};
// a bat goes up over his head in both hands and down behind it, then he holds it low and cracks his neck. Or he knocks
// it on his shoe twice and swings it out. In time with the game's own idles, like the rest of these
constexpr Place kStretchLow = {{0.13f, -0.16f, 0.55f},
                               {{-0.01f, 1, 0.1f}, {-0.93f, -0.04f, 0.36f}, {0.36f, -0.09f, 0.93f}}};
constexpr Place kStretchRises = {{0.13f, 0.02f, 0.5f},
                                 {{-0.13f, 0.95f, -0.3f}, {-0.96f, -0.05f, 0.27f}, {0.24f, 0.32f, 0.92f}}};
constexpr Place kStretchOver = {{0.13f, 0.3f, 0.25f},
                                {{-0.28f, 0.49f, -0.83f}, {-0.95f, -0.03f, 0.3f}, {0.12f, 0.87f, 0.48f}}};
constexpr Place kStretchBehind = {{0.13f, 0.32f, 0},
                                  {{-0.28f, 0.09f, -0.95f}, {-0.96f, -0.06f, 0.28f}, {-0.03f, 0.99f, 0.1f}}};
constexpr Key kStretch[] = {{0, nullptr},
                            {0.4f, &kStretchLow},
                            {0.58f, &kStretchRises},
                            {0.85f, &kStretchOver},
                            {1.15f, &kStretchBehind},
                            {1.38f, &kStretchBehind, {0, 5, 0}, {0, -0.05f, -0.05f}},
                            {1.66f, &kStretchOver},
                            {1.86f, &kStretchRises},
                            {2.1f, &kStretchLow},
                            {2.35f, &kStretchLow, {0, 5, -3}, {-0.01f, -0.02f, -0.02f}},
                            {2.8f, &kStretchLow, {-3, 0, 5}, {-0.03f, 0.01f, -0.01f}},
                            {3.2f, &kStretchLow, {4, 0, 4}, {0.03f, 0, 0.02f}},
                            {4, nullptr}};
constexpr Place kBatKnocks = {{0.16f, -0.17f, 0.55f},
                              {{-0.51f, 0.85f, 0.15f}, {-0.55f, -0.45f, 0.7f}, {0.66f, 0.27f, 0.7f}}};
constexpr Place kBatOut = {{0.32f, -0.05f, 0.46f},
                           {{0.54f, -0.84f, 0}, {0.7f, 0.45f, 0.55f}, {-0.46f, -0.3f, 0.83f}}};
constexpr Place kBatHangs = {{0.36f, -0.34f, 0.42f},
                             {{0.57f, -0.79f, -0.22f}, {0.76f, 0.41f, 0.51f}, {-0.31f, -0.46f, 0.83f}}};
constexpr Key kKnocks[] = {{0, nullptr},
                           {0.6f, &kBatKnocks, {20, 6, 0}, {0.08f, 0.04f, 0}},
                           {1.02f, &kBatKnocks},
                           {1.1f, &kBatKnocks, {1, 0, 0}},
                           {1.4f, &kBatKnocks, {18, 3, 0}, {0.06f, 0.02f, 0}},
                           {1.74f, &kBatKnocks, {-4, 0, 0}},
                           {1.9f, &kBatKnocks, {-4, 3, 0}},
                           {2.45f, &kBatOut},
                           {2.75f, &kBatHangs},
                           {3.1f, &kBatHangs, {-4, 0, 0}, {-0.01f, 0.01f, 0}},
                           {3.9f, nullptr}};
constexpr LongIdle kBatIdles[] = {{kStretch, 0, 3.5f}, {kKnocks, 0, 3.3f}};
constexpr float kBarrelHeld[] = {0.5f, 3.15f};
constexpr float kBarrelMeets = 0.2f;  // seconds the bat takes to land in that hand
// his left wrist off the bat with that hand near the thick end, as in the game's stretch
constexpr Place kOnBarrel = {{0.01f, 0.33f, -0.09f},
                             {{-0.95f, 0.12f, -0.29f}, {0.31f, 0.23f, -0.92f}, {-0.04f, -0.97f, -0.26f}}};
// a stick he twirls, then slaps into his left palm
constexpr Place kStickLifted = {{0.17f, -0.14f, 0.46f},
                                {{0.89f, 0.45f, 0}, {-0.4f, 0.8f, 0.45f}, {0.2f, -0.4f, 0.89f}}};
constexpr Place kStickSlap = {{0.18f, -0.14f, 0.48f},
                              {{0.24f, 0.97f, 0}, {-0.81f, 0.2f, 0.55f}, {0.54f, -0.13f, 0.83f}}};
constexpr Key kSlaps[] = {{0, nullptr},
                          {1.05f, nullptr, {0, -4, 0}, {0, -0.03f, 0}},
                          {1.45f, nullptr, {0, 6, -10}, {0.02f, 0.05f, 0}},
                          {1.75f, nullptr, {6, 0, 28}, {0.06f, 0.05f, 0}},
                          {2.1f, nullptr, {0, 0, -14}, {0.05f, 0.04f, 0}},
                          {2.5f, nullptr, {0, -4, 4}, {0.01f, -0.03f, 0}},
                          {3.2f, nullptr},
                          {3.6f, &kStickLifted},
                          {3.82f, &kStickSlap},
                          {3.92f, &kStickSlap},
                          {4.14f, &kStickLifted},
                          {4.36f, &kStickSlap},
                          {4.46f, &kStickSlap},
                          {4.72f, &kStickLifted},
                          {4.95f, &kStickSlap},
                          {5.12f, &kStickSlap, {}, {0.025f, -0.006f, -0.017f}},
                          {5.9f, nullptr}};
constexpr float kTwirlsAt = 1.5f;
constexpr float kTwirlSeconds = 0.75f;
constexpr float kPalmWorks[] = {3.55f, 5.15f};
constexpr float kPalmGives = 0.03f;  // of the stick's tilt, until it goes along
// that hand's wrist off the grip as it lands
constexpr Place kPalm = {{-0.061f, 0.33f, -0.043f},
                         {{0.59f, 0.02f, -0.81f}, {-0.8f, -0.1f, -0.59f}, {-0.09f, 0.99f, -0.04f}}};
// anything else, and a stick every other time, he flips into the air, then throws over to his left hand and back. In
// time with the game's own idle. The left hand's keys are a right one's, mirrored
constexpr Place kFlipHold = {{0.12f, -0.16f, 0.5f},
                             {{0.9f, 0.07f, 0.43f}, {-0.3f, 0.81f, 0.51f}, {-0.31f, -0.59f, 0.75f}}};
constexpr Key kJuggles[] = {{0, nullptr},
                            {0.45f, &kFlipHold, {0, -6, 0}, {0, -0.06f, 0}},
                            {0.62f, &kFlipHold, {0, 6, 0}, {0, 0.03f, 0}},
                            {0.95f, &kFlipHold, {}, {0, -0.02f, 0}},
                            {1.2f, &kFlipHold, {0, 4, 0}, {0, 0.02f, 0}},
                            {1.36f, &kFlipHold, {0, -6, 0}, {0, -0.06f, 0}},
                            {2.1f, nullptr},
                            {2.95f, nullptr, {14, -6, 10}, {0.07f, -0.05f, -0.02f}},
                            {3.2f, &kFlipHold, {-10, 0, -18}, {-0.01f, 0, 0}},
                            {3.32f, &kFlipHold, {-6, 0, -10}, {0.01f, -0.01f, 0}},
                            {3.45f, &kFlipHold, {4, 0, 0}, {0.05f, -0.01f, 0}},
                            {3.56f, &kFlipHold, {}, {0.01f, 0, 0}},
                            {3.7f, &kFlipHold, {4, 0, 4}, {0.03f, 0, 0}},
                            {3.9f, &kFlipHold, {12, 0, 14}, {0.09f, 0.01f, 0}},
                            {4.4f, &kFlipHold, {10, -2, 12}, {0.08f, -0.01f, 0}},
                            {5.3f, nullptr}};
constexpr Key kLeftJuggles[] = {{2.7f, &kFlipHold, {}, {0.04f, -0.04f, 0}},
                                {3.1f, &kFlipHold, {-4, 0, -6}, {-0.02f, 0, 0}},
                                {3.32f, &kFlipHold, {}, {0.02f, 0, 0}},
                                {3.45f, &kFlipHold, {10, 0, 12}, {0.08f, 0, 0}},
                                {3.56f, &kFlipHold, {-6, 0, -10}, {0.01f, 0, 0}},
                                {3.7f, &kFlipHold, {}, {0.02f, 0, 0}},
                                {3.9f, &kFlipHold, {12, 0, 10}, {0.09f, 0.01f, 0}},
                                {4.4f, &kFlipHold, {10, 0, 8}, {0.08f, 0, 0}},
                                {4.9f, &kFlipHold, {}, {0.04f, -0.08f, 0}}};
constexpr float kFlipsAt = 0.62f;
constexpr float kInAir = 0.62f;
constexpr float kFlipsUp = 0.3f;
constexpr float kHandOpens = 0.07f;  // seconds, and shuts again
constexpr float kPassesAt[] = {3.2f, 3.56f};
constexpr float kPassSeconds = 0.13f;
constexpr float kPassUp = 0.02f;
constexpr float kPassWorks[] = {3.05f, 4.4f};
constexpr float kShutsBy = 0.2f;  // of the way over, a hand on it
// on the body of a bottle, the three there are have the same one, then a carton, a cup, a bong, a pipe with a
// thumb over its bowl to light it, and food
constexpr Grasp kOnBottle = {
    {{0.017f, -0.14f, -0.097f}, {{0.811f, 0.163f, 0.561f}, {0.584f, -0.178f, -0.792f}, {-0.029f, 0.97f, -0.239f}}},
    {-0.08f, -0.01f, -0.08f, 0.05f, {0.46f, 0.78f, 0.42f}, {0.76f, 0.62f, 0.18f}}};
constexpr Grasp kOnCarton = {
    {{0.112f, -0.054f, -0.046f}, {{0.279f, 0.108f, 0.954f}, {0.96f, -0.051f, -0.275f}, {0.019f, 0.993f, -0.118f}}},
    {-0.05f, 0.12f, 0.02f, 0.36f, {0.5f, 0.71f, 0.49f}, {0.88f, 0.46f, 0.16f}}};
constexpr Grasp kOnCup = {
    {{0.051f, 0, -0.096f}, {{0.818f, 0.305f, 0.488f}, {0.559f, -0.219f, -0.8f}, {-0.137f, 0.927f, -0.35f}}},
    {-0.04f, 0.02f, -0.2f, -0.15f, {0.41f, 0.79f, 0.46f}, {0.34f, 0.79f, 0.52f}}};
constexpr Grasp kOnBong = {
    {{0.039f, 0.005f, -0.088f}, {{0.683f, 0.153f, 0.714f}, {0.727f, -0.054f, -0.684f}, {-0.066f, 0.987f, -0.148f}}},
    {0.42f, 0.87f, 0.2f, 0.86f, {0.76f, 0.49f, 0.42f}, {0.75f, 0.51f, 0.42f}}};
constexpr Grasp kOnPipe = {
    {{0.055f, -0.003f, -0.097f}, {{0.838f, -0.148f, 0.525f}, {0.545f, 0.231f, -0.806f}, {-0.002f, 0.962f, 0.274f}}},
    {1.36f, 2.24f, 0.99f, 1.43f, {0.89f, 0.4f, 0.24f}, {0.85f, 0.46f, 0.25f}}};
constexpr Grasp kLightsPipe = {
    {{-0.058f, -0.034f, 0.123f}, {{-0.38f, 0.626f, -0.681f}, {-0.362f, 0.577f, 0.732f}, {0.851f, 0.525f, 0.008f}}},
    {1.25f, 2.75f, 0.95f, 2.3f, {0.78f, 0.3f, 0.55f}, {0.85f, 0.45f, 0.28f}}};
constexpr Grasp kOnFood = {
    {{0.045f, -0.008f, -0.048f}, {{0.155f, 0.204f, 0.967f}, {0.988f, -0.035f, -0.151f}, {0.003f, 0.978f, -0.207f}}},
    {-0.05f, 0.04f, 0.03f, 0.16f, {0.62f, 0.75f, 0.24f}, {0.85f, 0.53f, 0.03f}}};
constexpr Grasp kLeftOnFood = {
    {{-0.171f, -0.067f, -0.071f}, {{0.083f, 0.381f, -0.921f}, {-0.881f, -0.404f, -0.246f}, {-0.466f, 0.831f, 0.303f}}},
    {-0.1f, -0.07f, 0.03f, 0.18f, {0.59f, 0.8f, 0.1f}, {0.64f, 0.77f, -0.02f}}};
// He eats, drinks and smokes as the game's own animation has him, off his face by this much so he sees it. There he
// looks down at some of it, which tilts it up, and to the side, which turns it straight. By the last action of each
struct Sip {
    float up, turned;  // degrees
};
struct OffFace {
    uint32_t last;
    Vec turned;  // degrees up, to the side and over
    Vec by;
    Sip sip;  // more of that by the end of one, the animation swings a bottle right up and round
    const Grasp* right = nullptr;
    const Grasp* left = nullptr;
};
constexpr OffFace kOffFace[] = {
    {0x12B, {0, 75, 0}, {-0.03f, -0.13f, 0.44f}, {-30, 50}, &kOnBottle},           // a bottle
    {0x12C, {0, 20, 0}, {0, -0.13f, 0.26f}, {-12, 0}, &kOnBottle},                 // on the move
    {0x12D, {0, 45, 0}, {-0.03f, -0.13f, 0.44f}, {0, 38}, &kOnCarton},             // a carton
    {0x12E, {0, 0, 0}, {0, -0.13f, 0.34f}, {0, 0}, &kOnCarton},                    // on the move
    {0x12F, {20, 30, 0}, {-0.02f, -0.05f, 0.38f}, {0, 0}},                         // a joint
    {0x130, {20, 12, 0}, {-0.02f, -0.05f, 0.38f}, {0, 0}},                         // on the move
    {0x131, {20, 30, 0}, {-0.02f, -0.05f, 0.38f}, {0, 0}},                         // a blunt
    {0x132, {20, 12, 0}, {-0.02f, -0.05f, 0.38f}, {0, 0}},                         // on the move
    {0x134, {72, 0, 0}, {-0.02f, -0.075f, -0.05f}, {0, 0}, &kOnBong},              // a bong
    {0x136, {0, 0, 0}, {-0.01f, 0.027f, 0.14f}, {0, 0}, &kOnPipe, &kLightsPipe},   // a pipe
    {0x138, {45, 0, 28}, {-0.03f, -0.05f, 0.2f}, {0, 0}, &kOnFood, &kLeftOnFood},  // food
    {0x139, {45, 0, 0}, {-0.03f, -0.05f, 0.2f}, {0, 0}, &kOnFood, &kLeftOnFood},   // crouched
    {0x13A, {0, 42, 0}, {-0.03f, -0.13f, 0.44f}, {-12, 15}, &kOnCup},              // a cup
    {0x13C, {0, 0, 0}, {0, -0.13f, 0.34f}, {-8, 0}, &kOnCup},                      // on the move or crouched
};
constexpr float kSips = 0.6f;            // seconds into the animation
constexpr float kSipSeconds = 1.4f;
constexpr float kLetGoOfMeal = 0.15f;    // seconds
constexpr float kMealTurns = 10.0f;      // a second, from one of those to the next
constexpr float kPutAwaySeconds = 0.2f;  // for what he had in his hands
constexpr float kLetGoSeconds = 0.4f;
// what keeps an idle loose: the top and barrel trail the grip, and his hand is never quite still
constexpr float kTopTrails = 0.55f;  // of the grip's stiffness
constexpr float kBarrelTrails = 0.65f;
constexpr float kRestless = 1.6f;       // degrees
constexpr float kRestlessMove = 0.004f;  // metres
constexpr float kTurnsFast = 2.0f;  // radians a second that open his fingers all the way
// when his left hand has come up for them and when it goes
struct Works {
    float come, go;
};
constexpr Works kSpinWorks[] = {{4.65f, 7.2f}};
constexpr Works kCheckWorks[] = {{0.8f, 3.9f}, {4.95f, 6.25f}};
// and when its fingers close on the slide and open
constexpr Works kSpinGrips[] = {{4.83f, 5.16f}};
constexpr Works kCheckGrips[] = {{3.03f, 3.36f}, {5.02f, 5.62f}};
constexpr float kFingersClose = 0.23f;
constexpr float kFingersOpen = 0.1f;
constexpr float kLeftComes = 0.55f;  // seconds
constexpr float kLeftGoes = 0.4f;
// the trigger hole goes here to spin, that finger to the left, up and ahead
constexpr Place kSpinPose = {{0.1f, -0.08f, 0.45f},
                             {{0.72f, -0.45f, -0.53f}, {0.2f, 0.87f, -0.46f}, {0.67f, 0.22f, 0.71f}}};
constexpr float kSpinTurns = 3.0f;
constexpr float kSpinRamp = 0.3f;
constexpr float kSpinWaits = 0.25f;  // seconds
constexpr float kOntoFinger = 0.5f;  // seconds, and back, the gun already turning
constexpr float kSpinEarly = 0.35f;  // before the game's
constexpr float kSpinLate = 0.3f;
// his arm throws the gun round: down, up past the pose, then down again to catch it. Its hand goes round with the gun
constexpr float kThrowSeconds = 0.4f;
constexpr float kDip = 0.08f;  // metres
constexpr float kThrow = 0.04f;
constexpr float kThrowTip = 250.0f;  // degrees his hand tips for a metre of that
constexpr float kSwirl = 0.025f;
constexpr float kSwirlTurn = 8.0f;
// In the game's melee his whole body spins, which seen from the eyes would spin the gun. Here it is one blow: back, out
// a little before the game's lands (0.3 s) and through. Down with a short gun, across with a long one
struct Blow {
    float at;  // seconds into it
    Place pose;
};
constexpr uint32_t kBlows = 3;
constexpr Blow kWhip[kBlows] = {
    {0.09f, {{0.22f, -0.03f, 0.36f}, {{0.99f, 0.13f, -0.01f}, {-0.05f, 0.3f, -0.95f}, {-0.12f, 0.94f, 0.3f}}}},
    {0.2f, {{-0.02f, -0.1f, 0.58f}, {{0.93f, 0.19f, 0.32f}, {-0.11f, 0.96f, -0.25f}, {-0.35f, 0.2f, 0.91f}}}},
    {0.29f, {{-0.1f, -0.22f, 0.52f}, {{0.73f, 0.2f, 0.65f}, {-0.28f, 0.96f, 0.02f}, {-0.62f, -0.2f, 0.76f}}}},
};
constexpr Blow kButt[kBlows] = {
    {0.09f, {{0.2f, -0.2f, 0.3f}, {{0.56f, 0.64f, 0.53f}, {-0.22f, 0.73f, -0.65f}, {-0.8f, 0.25f, 0.55f}}}},
    {0.2f, {{-0.08f, -0.1f, 0.56f}, {{0.06f, 0.71f, 0.7f}, {0.34f, 0.65f, -0.68f}, {-0.94f, 0.28f, -0.2f}}}},
    {0.29f, {{-0.04f, -0.13f, 0.52f}, {{0.19f, 0.69f, 0.7f}, {0.19f, 0.68f, -0.71f}, {-0.96f, 0.27f, 0}}}},
};
// his swings with a melee weapon: drawn back, ahead as the game's lands and through
constexpr Place kStickRight = {{0.3f, -0.04f, 0.42f},
                               {{0.51f, -0.82f, 0.26f}, {0.83f, 0.55f, 0.11f}, {-0.23f, 0.16f, 0.96f}}};
constexpr Place kStickOver = {{0.17f, 0.08f, 0.46f},
                              {{0.91f, -0.12f, 0.4f}, {0.35f, 0.71f, -0.61f}, {-0.21f, 0.69f, 0.69f}}};
constexpr Place kStickAhead = {{0, -0.08f, 0.56f},
                               {{0.54f, -0.71f, 0.44f}, {-0.03f, 0.51f, 0.86f}, {-0.84f, -0.48f, 0.25f}}};
constexpr Place kStickLeft = {{-0.24f, -0.14f, 0.47f},
                              {{0.32f, 0.81f, 0.49f}, {-0.95f, 0.26f, 0.19f}, {0.02f, -0.53f, 0.85f}}};
constexpr Place kStickDown = {{-0.12f, -0.24f, 0.52f},
                              {{0.7f, -0.64f, 0.32f}, {-0.3f, 0.15f, 0.94f}, {-0.65f, -0.75f, -0.09f}}};
constexpr Place kBatRight = {{0.22f, -0.08f, 0.55f},
                             {{0.52f, -0.48f, 0.71f}, {0.68f, 0.73f, 0}, {-0.52f, 0.48f, 0.71f}}};
constexpr Place kBatOver = {{0.12f, 0.02f, 0.53f},
                            {{0.77f, 0.18f, 0.6f}, {0.21f, 0.83f, -0.52f}, {-0.6f, 0.53f, 0.6f}}};
constexpr Place kBatAhead = {{0.02f, -0.07f, 0.62f},
                             {{0.71f, -0.49f, 0.51f}, {-0.2f, 0.55f, 0.81f}, {-0.68f, -0.68f, 0.3f}}};
constexpr Place kBatLeft = {{-0.12f, -0.13f, 0.52f},
                            {{0.57f, 0.5f, 0.65f}, {-0.82f, 0.41f, 0.41f}, {-0.06f, -0.76f, 0.65f}}};
constexpr Place kBatDown = {{-0.1f, -0.15f, 0.5f},
                            {{0.72f, -0.65f, 0.22f}, {-0.25f, 0.05f, 0.97f}, {-0.64f, -0.75f, -0.13f}}};
constexpr Key kStickAcross[] = {{0, nullptr}, {0.05f, &kStickRight}, {0.12f, &kStickAhead},
                                {0.21f, &kStickLeft}, {0.32f, &kStickLeft}};
constexpr Key kStickOverhead[] = {{0, nullptr}, {0.17f, &kStickOver}, {0.27f, &kStickAhead},
                                  {0.36f, &kStickDown}, {0.46f, &kStickDown}};
constexpr Key kStickSlant[] = {{0, nullptr}, {0.2f, &kStickOver, {14, 0, 0}}, {0.31f, &kStickAhead},
                               {0.41f, &kStickLeft, {}, {0.02f, -0.07f, 0}},
                               {0.51f, &kStickLeft, {}, {0.02f, -0.07f, 0}}};
constexpr Key kStickBackhand[] = {{0, nullptr}, {0.29f, &kStickLeft, {}, {0.04f, 0.06f, 0}}, {0.41f, &kStickAhead},
                                  {0.5f, &kStickRight}, {0.6f, &kStickRight}};
constexpr Key kStickGround[] = {{0, nullptr}, {0.3f, &kStickOver}, {0.42f, &kStickAhead, {}, {0.02f, -0.08f, 0}},
                                {0.5f, &kStickDown}, {0.62f, &kStickDown}};
constexpr Key kStab[] = {{0, nullptr}, {0.19f, &kStickOver}, {0.3f, &kStickAhead, {}, {0.02f, -0.08f, 0}},
                         {0.38f, &kStickDown}, {0.5f, &kStickDown}};
constexpr Key kBatAcross[] = {{0, nullptr}, {0.14f, &kBatRight}, {0.26f, &kBatAhead},
                              {0.36f, &kBatLeft}, {0.46f, &kBatLeft}};
constexpr Key kBatOverhead[] = {{0, nullptr}, {0.16f, &kBatOver}, {0.28f, &kBatAhead},
                                {0.38f, &kBatDown}, {0.48f, &kBatDown}};
constexpr Key kBatSlant[] = {{0, nullptr}, {0.18f, &kBatRight, {}, {0, 0.06f, 0}}, {0.3f, &kBatAhead},
                             {0.4f, &kBatLeft, {}, {0, -0.04f, 0}}, {0.5f, &kBatLeft, {}, {0, -0.04f, 0}}};
constexpr Key kBatGround[] = {{0, nullptr}, {0.24f, &kBatOver}, {0.36f, &kBatAhead, {}, {0, -0.06f, 0}},
                              {0.46f, &kBatDown}, {0.58f, &kBatDown}};
// by action from kFirstAttack on, the kicks leave his hands alone
constexpr std::span<const Key> kStickSwings[] = {kStickAcross, kStickOverhead, kStickSlant,  kStickBackhand,
                                                 kStickAcross, {},             kStickGround, {}};
constexpr std::span<const Key> kBatSwings[] = {kBatAcross, kBatOverhead, kBatSlant,  kBatSlant,
                                               kBatAcross, {},           kBatGround, {}};
// a throw and an underhand toss, each lets go half a second in. His empty hand then waits under the view for the next
constexpr Place kHandBack = {{0.27f, 0.05f, 0.38f},
                             {{0.88f, -0.13f, 0.46f}, {0.32f, 0.87f, -0.38f}, {-0.35f, 0.48f, 0.8f}}};
constexpr Place kHandOut = {{0.06f, 0, 0.55f},
                            {{0.58f, -0.53f, 0.62f}, {-0.1f, 0.7f, 0.7f}, {-0.81f, -0.47f, 0.36f}}};
constexpr Place kHandDown = {{-0.1f, -0.32f, 0.45f},
                             {{0.64f, -0.64f, 0.43f}, {-0.3f, 0.3f, 0.9f}, {-0.71f, -0.71f, 0}}};
constexpr Place kHandOff = {{-0.06f, -0.62f, 0.4f},
                            {{0.84f, -0.29f, 0.46f}, {-0.32f, 0.42f, 0.85f}, {-0.44f, -0.86f, 0.26f}}};
constexpr Place kHandLow = {{0.24f, -0.42f, 0.36f},
                            {{0.97f, -0.05f, 0.25f}, {0.1f, 0.97f, -0.2f}, {-0.24f, 0.22f, 0.95f}}};
constexpr Place kHandTossOut = {{0.12f, -0.08f, 0.55f},
                                {{0.87f, -0.2f, 0.46f}, {0, 0.91f, 0.41f}, {-0.5f, -0.35f, 0.79f}}};
constexpr Key kOverarm[] = {{0, nullptr},         {0.34f, &kHandBack}, {0.5f, &kHandOut},
                            {0.62f, &kHandDown}, {0.76f, &kHandOff},  {9, &kHandOff}};
constexpr Key kUnderarm[] = {{0, nullptr}, {0.3f, &kHandLow}, {0.5f, &kHandTossOut},
                             {0.6f, &kHandTossOut, {0, 14, 0}, {0, 0.05f, 0}}, {0.85f, &kHandOff}, {9, &kHandOff}};
constexpr float kLetsGo = 0.5f;
constexpr float kArmGone = 0.85f;
constexpr float kGameLetsGo[] = {0.43f, 0.5f, 0.27f, 0.4f, 0.4f, 0.47f};  // by action from kFirstThrow on
constexpr float kBlowSeconds = 0.1f;  // into it, then back
constexpr float kBackSeconds = 0.4f;
constexpr float kWorkSeconds = 0.12f;
constexpr float kWorkedSeconds = 0.3f;
constexpr float kWorkMoves = 0.4f;  // of the way it moves the gun, all of how it turns it
constexpr float kAimPump = 0.4f;  // of what a pump moves it, down the sights
// a launcher turns less and goes lower for its new rocket, or the back of the tube gets into the near plane
constexpr float kLoadTurn = 0.6f;
constexpr Vec kLoadShift = {0.02f, -0.03f, 0};
// brings the game's other poses up into view
constexpr Vec kLongShift = {-0.09f, 0.14f, 0.37f};
constexpr Vec kShortShift = {-0.12f, -0.08f, 0.2f};

// by class: how far a shot pushes the gun back and up in metres, the degrees it tips up and at most turns and rolls,
// then how quick that is in radians a second. Heavy ones take longer
struct Kick {
    float back, up, tip, turn, roll, snap;
};
constexpr Kick kKicks[] = {
    {0.05f, 0.012f, 11, 2, 4, 26},
    {0.032f, 0.004f, 3, 1.5f, 2.5f, 42},
    {0.045f, 0.006f, 3.8f, 1.5f, 3, 36},
    {0.035f, 0.01f, 7, 1.5f, 2.5f, 20},
    {0.08f, 0.015f, 7, 2, 3, 17},
};
constexpr Kick kSniperKick = {0.155f, 0.022f, 8.5f, 1.5f, 2, 13};
constexpr float kPush = 1.5f;     // how much quicker it goes back than its muzzle climbs
constexpr float kPunch = 1.92f;   // the speed that takes a spring just as far as kKicks says
constexpr float kSettle = 0.55f;  // it dips past where it was once
// how far shots are from each other: how hard they are, how much of that goes up, how quick they are. Much harder ones
// would bring the sights of a long gun into the near plane
constexpr float kUnevenShot = 0.35f;
constexpr float kUnevenClimb = 0.3f;
constexpr float kUnevenSnap = 0.25f;
constexpr float kAside = 1.3f;    // of a kKicks turn and roll
constexpr float kStray = 0.7f;    // of the way the last shot turned that this one keeps, so a burst wanders
constexpr uint32_t kSmg = 1;  // it and pistols are the short ones
constexpr uint32_t kRifle = 2;
constexpr uint32_t kShotgun = 3;
constexpr uint32_t kLauncher = 4;
constexpr uint32_t kThrown = 5;
constexpr uint32_t kKnife = 6;
constexpr uint32_t kStick = 7;
constexpr uint32_t kBat = 9;
constexpr uint32_t kSlowFire = 1000;  // ms, a sniper rifle
// He pumps with the sound, which is one with the shot's or the reload's. These are the seconds after a shot with the
// pump shotgun, back at 1 s and shut at 1.15, others go by it
constexpr float kPumpBack[] = {0.86f, 1};
constexpr float kPumpShut[] = {1.05f, 1.15f};
constexpr float kPumpCutOff = 0.08f;  // from one the next shot stops
constexpr float kPumpTakes = 0.65f;   // before it is back he is done with a reload
// what that does to the gun, off its grip
constexpr Place kPumpGrab = {{-0.012f, 0.012f, -0.004f},
                             {{0.99f, 0.139f, -0.027f}, {-0.14f, 0.988f, -0.067f}, {0.017f, 0.07f, 0.997f}}};
constexpr Place kPumpPulled = {{-0.012f, 0.004f, -0.04f},
                               {{0.978f, 0.206f, 0.039f}, {-0.198f, 0.969f, -0.15f}, {-0.069f, 0.139f, 0.988f}}};
constexpr Place kPumpWaits = {{-0.012f, 0.008f, -0.03f},
                              {{0.981f, 0.189f, 0.028f}, {-0.184f, 0.974f, -0.129f}, {-0.052f, 0.122f, 0.991f}}};
constexpr Place kPumpSlammed = {{-0.004f, -0.008f, 0.024f},
                                {{0.998f, 0.052f, -0.032f}, {-0.05f, 0.997f, 0.054f}, {0.035f, -0.052f, 0.998f}}};
constexpr Place kPumpDone = {{0, 0.003f, -0.007f},
                             {{1, 0, 0.009f}, {0, 1, -0.026f}, {-0.009f, 0.026f, 1}}};
constexpr Key kPumpKeys[] = {{0.68f, nullptr}, {0.86f, &kPumpGrab},   {1, &kPumpPulled},
                             {1.05f, &kPumpWaits}, {1.15f, &kPumpSlammed}, {1.26f, &kPumpDone}, {1.5f, nullptr}};
// a carried gun comes up for it after a reload
constexpr Vec kPumpLift = {-0.02f, 0.1f, 0.03f};
constexpr float kPumpLiftSeconds = 0.35f;
// a shell goes in before that and nudges it
constexpr float kShells[] = {0.4f, 0.8f, 1.14f};
constexpr float kShellSeconds = 0.25f;
constexpr Vec kShellPush = {0, 0.008f, -0.006f};
constexpr float kShellTip = 2.0f;  // degrees
constexpr float kZooms[] = {55, 50, 46, 50, 50};  // degrees at 4:3 down the sights, of the game's 60
constexpr float kOtherZoom = 50.0f;

constexpr float kLongestFrame = 0.1f;
constexpr float kFastest = 12.0f;  // metres a second, any more is a teleport
constexpr float kJog = 4.5f;  // the game's speeds, metres a second
constexpr float kSprintSpeed = 10.6f;
constexpr float kCrouchWalk = 1.9f;
// the bob at a metre a second: standing, crouched, then sprinting to the side and up
constexpr float kBob = 0.007f;
constexpr float kCrouchBob = 0.0075f;
constexpr float kSprintBob[] = {0.02f, 0.014f};
constexpr float kFastestBob = 4.83f;
constexpr float kFastestSprintBob = 7.24f;
// curbs and stairs
constexpr float kStepSpeed = 4.0f;  // metres a second up or down, steeper than any slope
constexpr float kMostStep = 0.4f;
constexpr float kStepSeconds = 0.1f;

constexpr float kHoldSeconds = 0.35f;
constexpr float kFireSeconds = 0.06f;  // to the firing pose
constexpr float kCarrySeconds = 0.45f;  // and back
constexpr float kLinger = 20.0f;       // seconds it stays up past a shot
constexpr float kSnapSeconds = 1.0f;   // and is quick to follow
constexpr uint32_t kAwayMs = 200;
constexpr float kRaiseSeconds = 0.4f;
// the gun's weight: it trails its pose and swings past it a little
constexpr float kStiffness = 26.0f;  // radians a second
constexpr float kFireStiffness = 65.0f;  // snaps up to shoot
constexpr float kDamping = 0.6f;
constexpr float kSpringStep = 0.004f;  // seconds
constexpr Vec kLowered = {0, -0.25f, -0.05f};
constexpr float kLoweredTip = -40.0f;  // degrees
constexpr float kMeleeLowered = 2.0f;  // times both, a bat is long
// by class: metres the gun goes on the move and crouched, then the degrees it wanders
struct Carriage {
    Vec moving, crouched;
    float idle;
};
constexpr Carriage kCarriages[] = {
    {{0.025f, -0.025f, 0}, {0.03f, -0.025f, -0.02f}, 0.9f},
    {{0, -0.025f, 0}, {0.02f, -0.005f, -0.025f}, 0.9f},
    {{0, -0.025f, 0}, {0.02f, -0.025f, -0.025f}, 1.1f},
    {{0, -0.043f, 0}, {0.02f, -0.005f, -0.003f}, 1.0f},
    {{0, -0.025f, 0}, {0.02f, -0.025f, -0.025f}, 0.8f},
};
constexpr float kBreath = 0.004f;  // metres it goes up and down with that
constexpr float kGunBob = 0.35f;  // degrees for an inch of the eyes' bob
constexpr float kTouchdown = 0.035f;  // seconds without falling any further
constexpr float kShortestFall = 0.05f;
// a jump: the gun sinks going up, floats going down and swings to rest once he lands
constexpr float kHeavy = 0.012f;    // metres for a metre a second
constexpr float kMostHeavy = 6.0f;  // metres a second
constexpr float kHeavyTilt = 35.0f;  // degrees a metre
constexpr float kLiftStiffness = 13.0f;
constexpr float kLiftDamping = 0.6f;
constexpr float kLeaveSeconds = 0.2f;  // for the steps to stop, then to start again
constexpr float kLandSeconds = 0.06f;
constexpr float kAirSwing = 0.4f;     // of a sprint's arm swing in the air
constexpr float kLostSeconds = 0.3f;  // the game takes the gun away for a moment around a jump
// down the sights
constexpr float kAimSeconds = 0.2f;  // the zoom's, in fine_aim.cpp
constexpr float kAimLift = 0.2f;  // of a jump's sink and float at the hip
// by class: degrees the gun wanders and how fast, the turn it follows at most (degrees a 60th of a second), inches it
// slides against a degree of it, then its share of the steps
struct AimSway {
    float idle, pace, turn, side, up, bob;
};
constexpr AimSway kAimSways[] = {
    {0.28f, 1.0f, 6, 0.16f, 0.25f, 0.25f}, {0.3f, 0.9f, 4, 0.2f, 0.2f, 0.25f}, {0.35f, 0.8f, 2, 0.14f, 0.25f, 0.45f},
    {0.3f, 0.8f, 5, 0.1f, 0.2f, 0.45f},    {0.35f, 0.8f, 2, 0.14f, 0.25f, 0.45f},
};
constexpr float kAimTurn = 0.1f;  // degrees it turns ahead for a degree
constexpr float kAimLowered = 0.3f;  // of kLoweredTip
constexpr float kAimKick = 0.45f;  // of how far a shot tips the gun
constexpr float kAimPush = 0.7f;  // and pushes it back
constexpr Vec kUpright[] = {{1, 0, 0}, {0, 1, 0}};  // its right and up
constexpr Vec kSideways[] = {{0, 1, 0}, {-1, 0, 0}};

// eased a step towards b, rate shares a second
void Ease(float& a, float b, float rate, float seconds) { a += (b - a) * std::min(1.0f, rate * seconds); }

void Ease(Vec& a, Vec b, float rate, float seconds) { a = Mix(a, b, std::min(1.0f, rate * seconds)); }

// up to 1 and back
float Bump(float share) {
    float s = std::sin(std::clamp(share, 0.0f, 1.0f) * kTurn / 2);
    return s * s;
}

float Eased(float share) {
    share = std::clamp(share, 0.0f, 1.0f);
    return share * share * (3 - 2 * share);
}

// swings past to and settles on it
template <typename T>
void Spring(T& at, T& speed, T to, float stiffness, float damping, float seconds) {
    int steps = int(std::ceil(seconds / kSpringStep));
    float step = seconds / steps;
    for (int i = 0; i < steps; i++) {
        speed = speed + ((to - at) * stiffness - speed * (2 * damping)) * (stiffness * step);
        at = at + speed * step;
    }
}

// 0 to 1 and back. Starts and lands softly and keeps its speed when it is turned around halfway
struct Share {
    float at = 0.0f, speed = 0.0f;

    void Go(float to, float seconds, float whole) {
        float pull = 4.74f / whole;  // 95% there in whole seconds
        float off = at - to;
        float carried = (speed + pull * off) * seconds;
        float left = std::exp(-pull * seconds);
        speed = (speed - pull * carried) * left;
        at = to + (off + carried) * left;
        if (std::abs(at - to) < 0.001f && std::abs(speed) < 0.01f) *this = {to, 0};
    }
};

bool Crouched(uint32_t player) { return R32(player + XDK_Human_PoseFlags) & uint32_t(XDK_Human_Crouched); }

float FrameSeconds() { return std::min(GF(SYM_FrameTime), kLongestFrame); }

// steps, one turn of the phase to a pair
float g_speed = 0.0f;
float g_phase = 0.0f;
float g_fists = 0.0f;  // the same for fists and short guns in a sprint
float g_dip = 0.0f;  // metres a landing has the eyes down
float g_step = 0.0f;  // metres they are behind the feet on a step
Share g_sprint;
Share g_car;
float g_car_both = 0.0f;
bool g_airborne = false;  // off the ground, by the feet
Share g_air;

float SideBob(float phase, float size) { return std::sin(phase) * size; }
float UpBob(float phase, float size) {
    return (std::sin(2 * phase) + 0.2f * std::sin(4 * phase + kTurn / 4)) * 0.75f * size;
}

bool InAir(uint32_t player) {
    uint32_t state = R32(player + kState);
    return state == kJumping || state == kFalling;
}

struct Bob {
    float side, up;
};

Bob BobSize(bool crouched) {
    float share = GunSprint();
    float speed = std::min(g_speed, std::lerp(kFastestBob, kFastestSprintBob, share));
    float slow = crouched ? kCrouchBob : kBob;
    return {speed * std::lerp(slow, kSprintBob[0], share), speed * std::lerp(slow, kSprintBob[1], share)};
}

void Step(uint32_t player, float seconds) {
    static Vec last{};
    Vec feet = ReadVec(player + kFeet);
    float speed = std::hypot(feet.x - last.x, feet.z - last.z) / seconds;
    last = feet;
    if (speed > kFastest || Swims(player)) speed = 0;
    // the steps die away after a stop and hold still in the air
    Ease(g_speed, speed, speed < g_speed ? 5.0f : 10.0f, seconds);
    // a sprint keeps its pose through a jump
    static bool sprinting = false;
    bool running = R32(player + kState) == kStanding || InAir(player);
    if (!g_airborne) sprinting = running && R32(player + kGait) == kSprint;
    g_sprint.Go(sprinting ? 1.0f : 0.0f, seconds, sprinting ? kSprintSeconds : kSprintOutSeconds);

    // pairs of steps a second at full speed
    float pairs = Crouched(player) ? 0.98f * g_speed / kCrouchWalk : 1.31f * std::min(g_speed / kJog, 1.0f);
    pairs = std::lerp(pairs, 1.41f * g_speed / kSprintSpeed, GunSprint());
    g_air.Go(g_airborne ? 1.0f : 0.0f, seconds, g_airborne ? kLeaveSeconds : kLandSeconds);
    g_phase = std::fmod(g_phase + kTurn * pairs * (1 - g_air.at) * seconds, kTurn);
    float swings = pairs * kFistPace * std::lerp(1.0f, kAirSwing, g_air.at);
    g_fists = std::fmod(g_fists + kTurn * swings * seconds, kTurn * kStrides);
}

// down in 0.15 s and back in 0.3, further the longer the fall. It starts as the feet touch down, the game only calls it
// landed a little later
void Land(uint32_t player, float seconds) {
    static float top = 0.0f;
    static float depth = 0.0f;
    static float since = 1.0f;
    static float lowest = 0.0f;
    static float still = 0.0f;
    static bool touched = false;
    float height = GF(player + kFeet + 4);
    bool in_air = InAir(player);
    if (!in_air) touched = false;
    if (in_air && !touched) {
        if (!g_airborne || height > top) top = lowest = height;
        still = height < lowest - 0.001f ? 0.0f : still + seconds;
        lowest = std::min(lowest, height);
        touched = top - height > kShortestFall && still > kTouchdown;
        in_air = !touched;
    } else {
        in_air = false;
    }
    if (!in_air && g_airborne) {
        float inches = (top - height) / kInch;
        depth = inches < 12 ? 0.0f : std::min((inches - 12) / 26 * 4 + 4, 24.0f) * kInch;
        since = 0.0f;
    }
    g_airborne = in_air;
    since += seconds;
    float share = since < 0.15f ? since / 0.15f : std::max(0.0f, 1 - (since - 0.15f) / 0.3f);
    g_dip = depth * share;
}

// metres a jump and the landing move the gun up
float Lift(uint32_t player, float seconds) {
    static float last = 0.0f, rise = 0.0f;
    static float at = 0.0f, speed = 0.0f;
    float height = GF(player + kFeet + 4);
    float now = g_airborne ? std::clamp((height - last) / seconds, -kMostHeavy, kMostHeavy) : 0.0f;
    last = height;
    Ease(rise, now, 15.0f, seconds);
    float to = -kHeavy * rise - 0.25f * g_dip;
    Spring(at, speed, to, kLiftStiffness, kLiftDamping, seconds);
    return at;
}

// the eyes go up a step a little after the feet
void TakeStep(uint32_t player, float seconds) {
    static float last = 0.0f;
    static float speed = 0.0f;
    float height = GF(player + kFeet + 4);
    float rise = height - last;
    last = height;
    if (R32(player + kState) == kStanding && std::abs(rise) > kStepSpeed * seconds && std::abs(rise) < kMostStep) {
        g_step = std::clamp(g_step - rise, -kMostStep, kMostStep);
        speed = std::abs(g_step) / kStepSeconds;
    }
    g_step -= std::clamp(g_step, -speed * seconds, speed * seconds);
}

// where the view turns, degrees a 60th of a second to the right and up
struct ViewTurn {
    float yaw, pitch;
};

ViewTurn TurnView(float seconds) {
    static float last_yaw = 0.0f;
    static float last_pitch = 0.0f;
    Vec ahead = LevelEyes().row[2];
    float yaw = std::atan2(ahead.x, ahead.z);
    float pitch = std::asin(std::clamp(ahead.y, -1.0f, 1.0f));
    float scale = 1.0f / (kDegree * 60.0f * seconds);
    ViewTurn turn = {std::remainder(yaw - last_yaw, kTurn) * scale, (pitch - last_pitch) * scale};
    last_yaw = yaw;
    last_pitch = pitch;
    return turn;
}

// the gun trails the view as it turns
struct Trail {
    float yaw = 0, pitch = 0;  // degrees
    float right = 0, up = 0;   // metres

    // share of the turn it takes, inches it slides back for a degree, shares a second
    void Follow(ViewTurn turn, float most, float share, float side, float rise, float rate, float seconds) {
        float turned = std::clamp(turn.yaw, -most, most);
        float tipped = std::clamp(turn.pitch, -most, most);
        Ease(yaw, share * turned, rate, seconds);
        Ease(pitch, share * tipped, rate, seconds);
        Ease(right, -side * kInch * turned, rate, seconds);
        Ease(up, -rise * kInch * tipped, rate, seconds);
    }
};

Place g_sway;
Share g_held;
Share g_reload;
Share g_look;  // an idle
float g_spin = 0.0f;  // 0 to 1, his finger in the trigger hole for that
float g_spun = 0.0f;  // radians
float g_handled = 0.0f;
float g_let_go = 0.0f;
float g_turning = 0.0f;  // 0 to 1, how fast an idle turns the gun
bool g_launcher = false;
uint32_t g_melee_hands = 0;
bool g_hand_hangs = false;
bool g_hand_empty = false;
bool g_puts_away = false;  // to eat, drink or smoke
bool g_consumes = false;
Meal g_meal;
Share g_meal_held;
float g_hand_open = 0.0f;  // 0 to 1 while an idle has it in the air
Place g_flipped;           // off where his hand would have it
LeftHand g_left_hand;
Share g_melee;
Share g_work;  // a new rocket
float g_pumped = 0.0f;  // 0 to 1 with the pump back
Place g_pump_moves;     // the gun for that
uint32_t g_shot_ms = 0;
uint32_t g_pump_ms = 0;     // when what he pumps for began
bool g_pump_loads = false;  // that is a reload
float g_aim_time = 0.0f;  // the way to the sights, 0 to 1
float g_aimed = 0.0f;     // the same along the zoom's curve
Sights g_sights;
bool g_bare = false;
Share g_firing;
// shares of what kKicks has
Kick g_kick = kKicks[0];
float g_quick = 1.0f;  // times its snap
float g_push = 0.0f, g_push_speed = 0.0f;
Vec g_climb{}, g_climb_speed{};  // up, turned and rolled
uint32_t g_settled_ms = 0;
float g_since_shot = kLinger;

bool Firing(uint32_t player) {
    uint32_t action = R32(player + kAction);
    return (action >= kFirstFire && action <= kLastFire) || action == R32(player + kStandFire);
}

// eases in and out as the game's camera does (82111E00), so the sights get there with the zoom
void Aim(float to, float seconds) {
    float step = seconds / kAimSeconds;
    g_aim_time += std::clamp(to - g_aim_time, -step, step);
    float left = 1 - g_aim_time;
    g_aimed = g_aim_time < 0.5f ? 2 * g_aim_time * g_aim_time : 1 - 2 * left * left;
}

bool Idles(uint32_t action) { return action <= kLastIdle; }

bool Melees(uint32_t action) { return action >= kFirstMelee && action <= kLastMelee; }

// the world stands still, and the gun with it
bool Paused() { return int32_t(R32(SYM_PauseDepth)) > 0; }

bool Throws(uint32_t action) { return action >= kFirstThrow && action <= kLastThrow; }

bool Attacks(uint32_t action) { return (action >= kFirstAttack && action <= kLastAttack) || Throws(action); }

bool Consumes(uint32_t action) { return action >= kFirstConsume && action <= kLastConsume; }

bool HandsBusy(uint32_t player) {
    uint32_t action = R32(player + kAction);
    if (Consumes(action)) return false;  // what he had goes away first
    bool fires = Firing(player) && !g_melee_hands;
    if (int32_t(action) < 0 || fires || InAir(player)) return false;
    if (action >= kFirstReload && action <= kLastReload) return false;  // has its own place
    if (Idles(action) || Melees(action)) return false;  // so do these
    if (g_melee_hands && Attacks(action)) return false;
    return std::none_of(std::begin(kLegActions), std::end(kLegActions),
                        [&](const auto& legs) { return action >= legs[0] && action <= legs[1]; });
}

bool Reloading(uint32_t gun) {
    int32_t done = int32_t(R32(gun + kGunReload));
    return done >= 0 && done - int32_t(R32(SYM_TimerMs)) > kReloadEnd;
}

// how the gun moves about the eyes, on top of where it is held
Place Sway(uint32_t player, uint32_t kind, float seconds) {
    const Carriage& carriage = kCarriages[std::min<size_t>(kind, std::size(kCarriages) - 1)];
    const AimSway& aim = kAimSways[std::min<size_t>(kind, std::size(kAimSways) - 1)];
    static Trail trail, aimed_trail;
    static float moving = 0.0f;
    static float crouch = 0.0f;
    static float time = 0.0f;
    static float aim_time = 0.0f;
    bool crouched = Crouched(player);
    ViewTurn turn = TurnView(seconds);
    trail.Follow(turn, 20, -1, 0.3f, 0.1f, 4, seconds);
    aimed_trail.Follow(turn, aim.turn, kAimTurn, aim.side, aim.up, 6, seconds);
    Ease(moving, std::min(g_speed / (crouched ? kCrouchWalk : kJog), 1.0f), 6.0f, seconds);
    Ease(crouch, crouched ? 1.0f : 0.0f, 6.0f, seconds);
    constexpr float kWander = 20.0f * std::numbers::pi_v<float>;  // all three sines are back at 0
    time = std::fmod(time + seconds, kWander);
    aim_time = std::fmod(aim_time + aim.pace * seconds, kWander);

    float calm = std::lerp(1.0f, 0.8f, crouch);
    float idle = carriage.idle * calm;
    Bob bob = BobSize(crouched);
    float side = bob.side / kInch * kGunBob;
    float up = bob.up / kInch * kGunBob;
    float phase = g_phase + kTurn / 8;
    float lift = Lift(player, seconds);
    float yaw = trail.yaw + idle * std::sin(0.7f * time) + SideBob(phase, side);
    float pitch = trail.pitch + idle * std::sin(time) + UpBob(phase, up) + lift * kHeavyTilt;
    float roll = idle * std::sin(0.5f * time) + std::min(0.0f, SideBob(phase - 0.471f, 1.5f * side));
    Place hip = TurnedBy(yaw * kDegree, pitch * kDegree, roll * kDegree);
    hip.at = carriage.moving * moving + carriage.crouched * crouch;
    hip.at = hip.at + Vec{trail.right, trail.up + lift + kBreath * calm * std::sin(time), 0};

    idle = aim.idle * calm;
    lift *= kAimLift;
    yaw = aimed_trail.yaw + idle * std::sin(0.7f * aim_time) + SideBob(phase, side * aim.bob);
    pitch = aimed_trail.pitch + idle * std::sin(aim_time) + UpBob(phase, up * aim.bob) + lift * kHeavyTilt;
    roll = idle * std::sin(0.5f * aim_time);
    Place sights = TurnedBy(yaw * kDegree, pitch * kDegree, roll * kDegree);
    sights.at = {aimed_trail.right, aimed_trail.up + lift, 0};
    return Mix(hip, sights, GunAimed());
}

Place Swung(const Swing& swing, float phase) {
    return Mix(swing.back, swing.front, 0.5f + SideBob(phase, 0.5f));
}

void Turn(Place& p, const Place& by) {
    for (Vec& row : p.row) row = Turned(by, row);
}

// where an idle has it, on a curve through all of them
Place Keyed(std::span<const Key> keys, float seconds, const Place& carry) {
    size_t to = 1;
    while (to + 1 < keys.size() && seconds >= keys[to].at) to++;
    auto pose = [&](size_t i) {
        const Key& key = keys[i];
        Place posed = key.pose ? *key.pose : carry;
        Vec tilt = key.tilt * kDegree;
        Turn(posed, TurnedBy(tilt.x, tilt.y, tilt.z));
        posed.at = posed.at + key.shift;
        return posed;
    };
    float step = keys[to].at - keys[to - 1].at;
    float t = std::clamp((seconds - keys[to - 1].at) / step, 0.0f, 1.0f);
    Place a = pose(to - 1), b = pose(to), in = a, out = b;
    float into = 0.0f, past = 0.0f;  // of the way from one before to one after, none at the ends
    if (to > 1) {
        in = pose(to - 2);
        into = step / (keys[to].at - keys[to - 2].at);
    }
    if (to + 1 < keys.size()) {
        out = pose(to + 1);
        past = step / (keys[to + 1].at - keys[to - 1].at);
    }
    auto curve = [&](Vec p, Vec q, Vec before, Vec after) {
        Vec from = (q - before) * into, on = (after - p) * past;
        return Mix(p, q, t * t * (3 - 2 * t)) + from * (t * (1 - t) * (1 - t)) - on * (t * t * (1 - t));
    };
    Place at;
    at.at = curve(a.at, b.at, in.at, out.at);
    at.row[2] = Unit(curve(a.row[2], b.row[2], in.row[2], out.row[2]));
    at.row[0] = Unit(Cross(curve(a.row[1], b.row[1], in.row[1], out.row[1]), at.row[2]));
    at.row[1] = Cross(at.row[2], at.row[0]);
    return at;
}

// small moves of his hand, the sines never line up so no two idles are the same
Place Restless(const Place& pose, float seconds) {
    static float time = 0.0f;
    if (g_look.at <= 0) return pose;
    time += seconds;
    float turn = kRestless * kDegree * g_look.at;
    float yaw = std::sin(2.3f * time) + 0.5f * std::sin(3.7f * time);
    float pitch = std::sin(1.9f * time + 1) + 0.5f * std::sin(4.3f * time);
    float roll = std::sin(1.5f * time + 2) + 0.5f * std::sin(3.1f * time);
    Place moved = pose;
    Turn(moved, TurnedBy(yaw * turn, pitch * turn, 1.5f * roll * turn));
    moved.at = moved.at + Vec{roll, yaw, pitch} * (kRestlessMove * g_look.at);
    return moved;
}

// where a melee has it, up to its end and then there
Place Struck(const Blow (&blows)[kBlows], float seconds) {
    const Blow* to = std::find_if(blows + 1, blows + kBlows - 1, [&](const Blow& b) { return seconds < b.at; });
    const Blow& from = to[-1];
    return Mix(from.pose, to->pose, Eased((seconds - from.at) / (to->at - from.at)));
}

// the right one
Place SwungFist(const Swing& fist, float phase) {
    float stride = 1 + kUneven * std::sin(phase * 3 / kStrides);
    float swing = phase + kDrive * std::cos(phase);
    Place hand = Swung(fist, swing - kLate);
    hand.at = Mix(fist.back.at, fist.front.at, 0.5f + 0.46f * stride * std::sin(swing));
    hand.at = hand.at + Vec{-kArc * std::cos(swing), -kLift * std::sin(2 * phase), 0};
    Turn(hand, TurnedBy(0, 0, kTwist * kDegree * std::cos(swing)));
    return hand;
}

Place SwungLong(const Swing& swing, float phase) {
    Place gun = Swung(swing, phase - kLate);
    gun.at = Swung(swing, phase).at + Vec{0, -kLongLift * std::sin(2 * phase), 0};
    Turn(gun, TurnedBy(kLongTurn * kDegree * std::sin(phase - kLate), kLongNod * kDegree * std::sin(2 * phase - kLate),
                       kLongRoll * kDegree * std::cos(phase)));
    return gun;
}

const Place& MeleeCarry(uint32_t kind) {
    if (kind == kBat) return kBatCarry;
    if (kind == kKnife) return kKnifeCarry;
    return kind == kThrown ? kThrownCarry : kStickCarry;
}

std::span<const Key> SwingOf(uint32_t kind, uint32_t action) {
    if (action == kFirstThrow) return kUnderarm;
    if (Throws(action)) return kOverarm;
    if (action < kFirstAttack || action > kLastAttack) return {};
    if (kind == kKnife && action == kGroundAttack) return kStab;
    return (kind == kBat ? kBatSwings : kStickSwings)[action - kFirstAttack];
}

// 0 to 1 while a hand is at it, on its way for that long before and after
float Worked(std::span<const Works> times, float seconds, float comes, float goes) {
    float most = 0.0f;
    for (const auto& [come, go] : times) {
        most = std::max(most, Eased((seconds - come) / comes + 1) * Eased((go - seconds) / goes + 1));
    }
    return most;
}

// up and round once about its middle, top towards him. By how much of its time in the air is gone
Place Flipped(const Place& held, float gone, float share) {
    Vec middle = (held * Place{g_sights.hole}).at;
    Place moves = TurnedBy(0, std::remainder(kTurn * gone, kTurn) * share, 0);
    moves.at = middle - Turned(moves, middle) + Vec{0, 4 * kFlipsUp * gone * (1 - gone) * share, 0};
    return Inverse(held) * moves * held;
}

// where the gun is as it follows its pose
struct Weight {
    Place at;
    Vec speed[3]{};

    // trails is how much the turn stays behind, 0 to 1
    void Follow(const Place& pose, float stiffness, float trails, float seconds) {
        Spring(at.at, speed[0], pose.at, stiffness, kDamping, seconds);
        Spring(at.row[1], speed[1], pose.row[1], stiffness * std::lerp(1.0f, kTopTrails, trails), kDamping, seconds);
        Spring(at.row[2], speed[2], pose.row[2], stiffness * std::lerp(1.0f, kBarrelTrails, trails), kDamping, seconds);
        at.row[2] = Unit(at.row[2]);
        at.row[0] = Unit(Cross(at.row[1], at.row[2]));
        at.row[1] = Cross(at.row[2], at.row[0]);
    }
};

bool SlowFire(uint32_t type) { return R16(type + kTypeRefire) > kSlowFire; }

void SettleKick(uint32_t gun, uint32_t kind, float seconds) {
    static uint32_t last_gun = 0;
    static int32_t last_loaded = 0;
    int32_t loaded = gun ? int32_t(R32(gun + kGunLoaded)) : 0;
    if (kind == kLauncher && gun == last_gun && loaded < last_loaded) KickGun();  // only bullets are a FineAimShot
    last_gun = gun;
    last_loaded = loaded;
    g_settled_ms = R32(SYM_TimerMs);
    bool sniper = kind == kRifle && SlowFire(R32(gun + kGunType));
    if (kind < std::size(kKicks)) g_kick = sniper ? kSniperKick : kKicks[kind];
    float snap = g_kick.snap * g_quick;
    Spring(g_push, g_push_speed, 0.0f, snap * kPush, kSettle, seconds);
    Spring(g_climb, g_climb_speed, Vec{}, snap, kSettle, seconds);
}

// where a new rocket has the launcher, about its grip
Place Worked(const Place& off_ready) {
    Place worked = Mix(Place{}, off_ready, g_work.at * kLoadTurn);
    worked.at = worked.at * kWorkMoves;
    return worked;
}

// quick to the end both ways, that is the clack
void WorkPump(bool reloads, float into) {
    static uint32_t last_shot = 0;
    static bool reloaded = false;
    static float cut_off = 0.0f;
    static Place cut_off_moves;
    uint32_t now = R32(SYM_TimerMs);
    bool starts = reloads && !reloaded;
    if (starts || g_shot_ms != last_shot) {
        cut_off = g_pumped;
        cut_off_moves = g_pump_moves;
        g_pump_ms = starts ? now - uint32_t(std::max(into, 0.0f) * 1000) : g_shot_ms;
        g_pump_loads = starts;
    }
    last_shot = g_shot_ms;
    reloaded = reloads;
    g_pumped = 0;
    g_pump_moves = {};
    const float(&heard)[2] = g_pump_loads ? g_sights.pump.reload : g_sights.pump.shot;
    if (!heard[0]) return;
    float since = (now - g_pump_ms) / 1000.0f;
    float at = since - heard[0] + kPumpBack[1];
    if (since > heard[1]) at = since - heard[1] + kPumpShut[1];
    else if (since > heard[0]) at = std::lerp(kPumpBack[1], kPumpShut[1], (since - heard[0]) / (heard[1] - heard[0]));
    auto done = [&](const float(&span)[2]) {
        float share = std::clamp((at - span[0]) / (span[1] - span[0]), 0.0f, 1.0f);
        return share * share;
    };
    float left = 1 - Eased(since / kPumpCutOff);
    g_pumped = std::lerp(done(kPumpBack) - done(kPumpShut), cut_off, left);
    g_pump_moves = Mix(Keyed(kPumpKeys, at, Place{}), cut_off_moves, left);
    if (!g_pump_loads) return;
    float lifted = Eased((at - kPumpKeys[0].at) / kPumpLiftSeconds + 1);
    lifted *= Eased((std::end(kPumpKeys)[-1].at - at) / kPumpLiftSeconds) * (1 - g_firing.at);
    g_pump_moves.at = g_pump_moves.at + kPumpLift * lifted;
    float pushed = 0.0f;
    for (float shell : kShells) pushed += Bump((since - shell) / kShellSeconds + 0.5f);
    g_pump_moves = g_pump_moves * TurnedBy(0, pushed * kShellTip * kDegree, 0);
    g_pump_moves.at = g_pump_moves.at + kShellPush * pushed;
}

// a gun with a pump is back in both hands for it
bool Loads() {
    float back = g_sights.pump.reload[0];
    return !g_pump_loads || !back || (R32(SYM_TimerMs) - g_pump_ms) / 1000.0f < back - kPumpTakes;
}

// the same for the shots
Place Kicked(float tips, float pushes) {
    Vec turned = Vec{g_climb.y * g_kick.turn, g_climb.x * g_kick.tip, g_climb.z * g_kick.roll} * (tips * kDegree);
    Place kicked = TurnedBy(turned.x, turned.y, turned.z);
    kicked.at = {g_climb.y * g_kick.up * tips, g_climb.x * g_kick.up * tips, -g_push * g_kick.back * pushes};
    return kicked;
}

}  // namespace

Vec SwayEyes(uint32_t player) {
    float seconds = FrameSeconds();
    if (seconds > 0) {
        Land(player, seconds);
        Step(player, seconds);
        TakeStep(player, seconds);
    }
    Bob bob = BobSize(Crouched(player));
    return {SideBob(g_phase, bob.side), UpBob(g_phase, bob.up) - g_dip + g_step, 0};
}

Place RunningHand(bool right) {
    Place hand = SwungFist(kFist, right ? g_fists + kTurn / 2 : g_fists);
    if (!right) {
        for (Vec* v : {&hand.at, &hand.row[1], &hand.row[2]}) v->x = -v->x;
        hand.row[0] = Cross(hand.row[1], hand.row[2]);
    }
    return g_sway * hand;
}

float GunHeld() { return g_held.at * (1 - g_reload.at); }

Place SpunGun() {
    if (g_melee_hands) return g_flipped;
    Vec hole = g_sights.hole;
    float angle = std::remainder(g_spun, kTurn) * g_look.at;
    return Place{hole} * TurnedBy(0, angle, 0) * Place{hole * -1};
}

float GunSpinning() { return g_spin; }

float GunHandled() { return g_handled; }

float GunLetGo() { return g_let_go; }

float GunLooked() { return g_look.at; }

float GunTurning() { return g_turning; }

float NeckCracks() { return g_launcher || g_melee_hands == 2 ? g_look.at : 0.0f; }

const LeftHand& GunLeftHand() { return g_left_hand; }

Vec TriggerHole() { return g_sights.hole; }

float GunSwung() { return g_melee.at; }

float GunWorked() { return g_work.at; }

float GunGripped() { return g_held.at; }

float GunReloads() { return g_reload.at; }

uint32_t MeleeHands() { return g_melee_hands; }

bool FreeHandHangs() { return g_hand_hangs; }

bool HandEmpty() { return g_hand_empty; }

bool PutsAway() { return g_puts_away; }

bool Consumes() { return g_consumes; }

const Meal& MealHands() { return g_meal; }

float HandOpen() { return g_hand_open; }

float PumpedBack() { return g_pumped; }

const Pump& GunPump() { return g_sights.pump; }

float GunFiring() { return g_firing.at; }

float GunSprint() { return g_sprint.at; }

float GunAimed() { return g_aimed * (1 - g_reload.at); }

Vec HandShift(bool right) {
    return right ? g_sights.right : g_sights.left - Vec{0, 0, g_sights.pump.far * g_pumped};
}

const Fingers& LeftFingers() { return g_sights.around; }

const Fingers& RightFingers() { return g_sights.grip; }

float AimedFov(uint32_t player) {
    uint32_t held = R32(player + XDK_Human_HeldItem);
    uint32_t item = held ? R32(held + kItemGun) : 0;
    uint32_t type = item ? R32(item + kGunType) : 0;
    uint32_t kind = type ? R32(type + kTypeClass) : 0;
    return type && kind < std::size(kZooms) ? kZooms[kind] : kOtherZoom;
}

bool BareHands() { return g_bare; }

void KickGun() {
    // third person shots would pile up
    if (R32(SYM_TimerMs) - g_settled_ms > kAwayMs) {
        g_push = g_push_speed = 0;
        g_climb = g_climb_speed = {};
    }
    g_since_shot = 0.0f;
    g_shot_ms = R32(SYM_TimerMs);
    static std::minstd_rand dice;
    static float stray = 0.0f;
    // up to most either way, mostly less
    auto about = [](float most) {
        std::uniform_real_distribution<float> half(-most / 2, most / 2);
        return half(dice) + half(dice);
    };
    float hard = 1 + about(kUnevenShot);
    stray = stray * kStray + about(kAside);
    g_quick = 1 + about(kUnevenSnap);
    float punch = kPunch * g_kick.snap * g_quick * hard;
    g_push_speed += punch * kPush;
    g_climb_speed = g_climb_speed + Vec{1 + about(kUnevenClimb), stray, about(kAside)} * punch;
}

Place HoldGun(uint32_t player, const Place& gun, Vec grip, const Place& chest, const Place& off_ready,
              const Action& doing) {
    static uint32_t last_type = 0;
    static Share lowered;
    static Weight weight;
    static Place last;  // where it was held
    static bool was_raised = false;
    static Vec shift{};
    static Place shown;
    float seconds = std::max(FrameSeconds(), 0.0001f);
    // it comes up again after a ride or a fall
    static uint32_t last_ms = 0;
    uint32_t now_ms = R32(SYM_TimerMs);
    bool away = now_ms - last_ms > kAwayMs;
    if (away) last_type = 0;
    last_ms = now_ms;
    if (Paused() && !away) return shown;
    g_hand_open = 0;
    g_flipped = {};
    uint32_t held = R32(player + XDK_Human_HeldItem);
    uint32_t item = held ? R32(held + kItemGun) : 0;
    g_bare = !item && (!held || !R32(held + kItemType));
    uint32_t type = item ? R32(item + kGunType) : 0;
    if (!type && Throws(R32(player + kAction))) type = last_type;  // the last one he had is on its way
    uint32_t kind = type ? R32(type + kTypeClass) : 0;
    static float without = 0.0f;  // seconds
    bool consumes = Consumes(R32(player + kAction));
    bool hands_free = consumes || Swims(player);
    without = hands_free ? without + seconds : 0.0f;
    g_puts_away = hands_free && type && without < kPutAwaySeconds;
    g_consumes = consumes && !g_puts_away;
    if (hands_free && !g_puts_away) {
        item = type = kind = 0;
        g_bare = true;
        g_sprint = {};
    }
    bool melee = type && R32(type + kTypeUse) >= kThrows;
    const Place& melee_carry = MeleeCarry(kind);
    bool bat = kind == kBat;
    uint32_t hands = bat ? 2 : 1;
    g_melee_hands = melee ? hands : 0;
    g_hand_hangs = g_melee_hands == 1 && !HandsBusy(player);
    uint32_t action = R32(player + kAction);
    std::span<const Key> swing = melee ? SwingOf(kind, action) : std::span<const Key>{};
    bool slaps = kind == kStick;
    if (melee) kind = bat ? kRifle : 0;  // as heavy as one, or a pistol
    // a sprint and a jump take the shooting bits away
    static float lost = 0.0f;
    bool shoots = R32(player + XDK_Human_FootActions) & kGuns;
    if (melee) shoots = R32(player + kState) == kStanding;  // it goes away to climb or swim
    bool running = R32(player + kGait) == kSprint || InAir(player);
    lost = shoots || running ? 0.0f : lost + seconds;
    bool reloading = item && Reloading(item);
    bool melees = type && Melees(action);
    bool held_on = lost < kLostSeconds && type && (melee || R32(type + kTypeUse) < kThrows);
    bool usable = shoots || reloading || melees || held_on;
    bool ready = type && usable && kind < std::size(kKicks);
    bool small = kind <= kSmg;
    g_launcher = kind == kLauncher;
    Vec wanted = small ? kShortShift : kLongShift;
    Ease(shift, ready ? wanted : Vec{}, 1 / kHoldSeconds, seconds);
    g_sway = Sway(player, kind, seconds);
    SettleKick(item, kind, seconds);
    Place own = gun;
    own.at = own.at + shift;
    static Vec off_face{}, turned{}, sip{};
    static Share faces;  // it eases out, he can be hit with a bottle at his mouth
    if (g_consumes) {
        uint32_t meal = R32(player + kAction);
        auto off = std::find_if(std::begin(kOffFace), std::end(kOffFace),
                                [&](const OffFace& face) { return meal <= face.last; });
        // he can walk off or stop halfway
        float rate = faces.at < 1 ? 1 / seconds : kMealTurns;
        Ease(off_face, off->by, rate, seconds);
        Ease(turned, off->turned, rate, seconds);
        float sips = Eased((doing.into - kSips) / kSipSeconds);
        Ease(sip, {off->sip.up * sips, off->sip.turned * sips, 0}, rate, seconds);
        g_meal.right = off->right;
        g_meal.left = off->left;
        faces = {1, 0};
    } else {
        faces.Go(0, seconds, kHoldSeconds);
    }
    if (g_consumes && R32(player + kConsumed)) g_meal_held = {1, 0};
    else g_meal_held.Go(0, seconds, kLetGoOfMeal);
    g_meal.held = g_meal_held.at;
    if (faces.at > 0) {
        Vec by = turned * kDegree;
        Vec more = sip * kDegree;
        Place about_hand =
            Place{grip} * TurnedBy(0, more.x, 0) * TurnedBy(-by.y - more.y, 0, by.z) * Place{grip * -1};
        own = Mix(own, g_sway * Place{off_face} * TurnedBy(0, by.x, 0) * about_hand * gun, faces.at);
    }
    if (type == last_type) WorkPump(reloading, doing.into);
    else g_reload = {};
    g_reload.Go(type == last_type && reloading && Loads() ? 1.0f : 0.0f, seconds, kReloadSeconds);
    Place reload = TurnedBy(-kReloadTurn * kDegree, 0, 0) * Inverse(chest) * gun;
    Vec reloads_at = small ? kShortReload : kLongReload;
    if (kind == kShotgun) reloads_at = reloads_at + (Unturned(chest, grip - chest.at) - kLoadsAt) * kLoadMoves;
    reload.at = reloads_at - Turned(reload, Unturned(gun, grip - gun.at));
    reload = Place{reloads_at} * g_pump_moves * Place{reloads_at * -1} * reload;

    if (type != last_type) g_look = g_melee = {};
    const Blow(&blows)[kBlows] = small ? kWhip : kButt;
    float into = doing.into;
    static float thrown = 0.0f;  // seconds into a throw
    static std::span<const Key> arm;
    if (melee && Throws(action) && into >= 0) {
        into = thrown = into * kLetsGo / kGameLetsGo[action - kFirstThrow];
        arm = swing;
    } else if (melee && thrown >= kLetsGo && thrown < kArmGone) {
        // he can walk off once it has left his hand, the arm goes through all the same
        into = thrown += seconds;
        swing = arm;
    } else {
        thrown = 0;
    }
    g_hand_empty = thrown >= kLetsGo;
    float ends = !swing.empty() ? swing.back().at : melees ? blows[kBlows - 1].at : 0.0f;
    bool hits = into >= 0 && into < ends;
    g_melee.Go(hits ? 1.0f : 0.0f, seconds, hits ? kBlowSeconds : kBackSeconds);
    // on the move he has another pose, which would twist it
    bool works = type && Firing(player) && kind == kLauncher && !R32(player + kGait);
    g_work.Go(works ? 1.0f : 0.0f, seconds, works ? kWorkSeconds : kWorkedSeconds);

    auto placed = [&] { return shown = Mix(Mix(own, last, g_held.at), g_sway * reload, g_reload.at); };
    if (!ready) {
        Aim(0, seconds);
        g_held.Go(0, seconds, kHoldSeconds);
        g_look.Go(0, seconds, kLookedSeconds);
        if (!type || type != last_type) {
            g_held = g_look = {};
            last_type = 0;
        }
        g_spin = std::min(g_spin, g_look.at);
        g_handled = std::min(g_handled, g_look.at);
        g_let_go = std::min(g_let_go, g_look.at);
        g_turning = std::min(g_turning, g_look.at);
        g_left_hand = {};
        return placed();
    }
    bool drawn = type != last_type;
    if (drawn) {
        lowered = {1, 0};
        Aim(0, kAimSeconds);
        g_sights = SightsOf(ReadCString(R32(type), 32));
        g_shot_ms = 0;
    }
    last_type = type;

    // the game raises the gun before the first shot, and for fine aim, which goes from and to the carry
    bool raised = R32(player + XDK_Human_PoseFlags) & kRaised;
    if (Firing(player) || (raised && !was_raised && !FineAiming())) g_since_shot = 0.0f;
    was_raised = raised;
    g_since_shot += seconds;
    bool sightless = FineAiming() && g_sights.distance <= 0;
    bool up = !melee && (g_since_shot < kLinger || sightless);
    bool snaps = !melee && (g_since_shot < kSnapSeconds || sightless);
    bool busy = HandsBusy(player);
    g_held.Go(busy ? 0.0f : 1.0f, seconds, kHoldSeconds);
    float aims = FineAiming() && g_sights.distance > 0 && !busy && !melees ? 1.0f : 0.0f;
    // the aim waits behind a reload, so the gun goes straight there and back and not by the hip
    if (!reloading) Aim(aims, seconds);
    else if (g_reload.at > 0.99f) Aim(aims, kAimSeconds);
    g_firing.Go(up ? 1.0f : 0.0f, seconds, up ? kFireSeconds : kCarrySeconds);
    lowered.Go(hands_free ? 1.0f : 0.0f, seconds, hands_free ? kPutAwaySeconds : kRaiseSeconds);

    Place carry = kind == kSmg ? kSmgCarry : small ? kShortCarry : kLongCarry;
    Place pose = Mix(carry, small ? kShortFire : kLongFire, GunFiring());
    if (melee) pose = melee_carry;
    const Swing& one_hand = melee ? kStickRun : kFist;
    const Swing& both_hands = melee ? kBatRun : kLongRun;
    Place runs = small ? SwungFist(one_hand, g_fists + kTurn / 2) : SwungLong(both_hands, g_phase + kTurn / 2);
    pose = Mix(pose, runs, GunSprint());
    Vec off = Unturned(gun, grip - gun.at);
    // a bottle held low comes up as far, so the hand stays in view
    if (R32(type + kTypeUse) == kThrows) off.y += g_sights.right.y;
    static Action look;
    bool looks = Idles(action) && !reloading && !up && doing.into >= 0;
    if (looks) {
        look = doing;
        look.other = action % 2;
    }
    g_look.Go(looks ? 1.0f : 0.0f, seconds, Firing(player) || hits ? kFireSeconds : kLookedSeconds);
    g_spin = g_spun = g_handled = g_let_go = 0;
    g_left_hand = {};
    slaps = slaps && !look.other;
    bool juggles = melee && !bat && !slaps;
    if (melee && !bat) {
        pose = Mix(pose, Keyed(slaps ? std::span<const Key>(kSlaps) : kJuggles, look.into, pose), g_look.at);
        const auto& [come, go] = slaps ? kPalmWorks : kPassWorks;
        g_handled = Eased((look.into - come) / kLeftComes + 1) * Eased((go - look.into) / kLeftGoes + 1);
        g_handled *= g_look.at;
        if (g_handled > 0) g_hand_hangs = false;
    } else if (small) {
        bool spins = look.spun > 0 && g_sights.hole.z != 0;
        bool checks = look.spun <= 0;
        std::span<const Key> keys = kAfterSpin, hand = kSpinHand;
        std::span<const Works> works = kSpinWorks, grips = kSpinGrips;
        if (checks) {
            keys = kMagCheck;
            hand = kCheckHand;
            works = kCheckWorks;
            grips = kCheckGrips;
        }
        pose = Mix(pose, Keyed(keys, look.into, pose), g_look.at);
        g_handled = Worked(works, look.into, kLeftComes, kLeftGoes) * g_look.at;
        if (g_handled > 0) {
            Place on_top{{g_sights.rear.x - off.x, g_sights.rear.y - off.y, 0}};
            g_left_hand.wrist = on_top * Keyed(hand, look.into, pose);
            g_left_hand.on_slide = Worked(grips, look.into, kFingersClose, kFingersOpen);
            if (checks) {
                g_left_hand.magazine = true;
                g_left_hand.magazine_at = Place{off} * Keyed(kMagazine, look.into, pose);
                Place holds = Keyed(kMagHand, look.into, pose) * kOnMagazine;
                float over = Eased((look.into - kToSlide) / kToSlideSeconds);
                g_left_hand.wrist = Mix(holds, g_left_hand.wrist, over);
                g_left_hand.wrist.at.x -= kRoundTheGun * Bump(over);
            }
            g_left_hand.wrist = Place{off} * g_left_hand.wrist;
        }
        float from = look.into - look.spins + kSpinEarly;
        float left = look.spun + kSpinLate - look.into;
        if (spins && from > 0 && left > 0) {
            g_spin = Eased(from / kOntoFinger) * Eased(left / kOntoFinger) * g_look.at;
            // it leaves the palm before it turns, and never slows down for the catch
            float share = std::max(from - kSpinWaits, 0.0f) / (from + left - kSpinWaits);
            g_spun = kTurn * (kSpinTurns * share - kSpinRamp * std::sin(kTurn * share));
        }
        Place round = TurnedBy(0, g_spun + kTurn / 4, 0);  // a quarter turn ahead, so it pulls the gun along
        Place spin_pose = kSpinPose;
        spin_pose.at = spin_pose.at + Turned(kSpinPose, round.row[2] * kSwirl);
        Turn(spin_pose, TurnedBy(round.row[2].y * kSwirlTurn * kDegree, round.row[2].z * kSwirlTurn * kDegree, 0));
        spin_pose.at = spin_pose.at + Turned(spin_pose, off - g_sights.hole);
        pose = Mix(pose, spin_pose, g_spin);
        if (spins) {
            float dips = Bump((from + 0.15f) / kThrowSeconds) + 0.8f * Bump(1 - left / kThrowSeconds);
            float arm = kThrow * Bump((from - 0.2f) / (2 * kThrowSeconds)) - kDip * dips;
            arm *= g_look.at;
            Turn(pose, TurnedBy(0, arm * kThrowTip * kDegree, 0));
            pose.at.y += arm;
        }
    } else {
        const LongIdle& idle = kind == kLauncher ? kLauncherIdle : (bat ? kBatIdles : kLongIdles)[look.other];
        pose = Mix(pose, Keyed(idle.keys, look.into, pose), g_look.at);
        if (idle.on > 0) {
            g_let_go = Eased((look.into - idle.off) / kLetGoSeconds);
            g_let_go *= Eased((idle.on - look.into) / kLetGoSeconds + 1) * g_look.at;
        }
        if (bat && !look.other) {
            const auto& [come, go] = kBarrelHeld;
            g_handled = Eased((look.into - come) / kLeftComes + 1) * Eased((go - look.into) / kLeftGoes + 1);
            g_handled *= g_look.at;
            g_left_hand.closed = 1;
        }
    }
    pose = Restless(pose, seconds);
    static Place blow;
    static Place from;  // where the last swing left it
    static float last_into = 0.0f;
    static uint32_t last_action = 0;
    if (hits && !swing.empty() && (action != last_action || into < last_into)) {
        from = weight.at;
        g_melee = {1, 0};
    }
    last_into = into;
    last_action = action;
    if (hits) blow = swing.empty() ? Struck(blows, into) : Keyed(swing, into, from);
    pose = Mix(pose, blow, g_melee.at);
    if (drawn) weight = {pose};
    // the slide and the magazine need a steady gun
    float trails = g_look.at * (1 - g_handled);
    weight.Follow(pose, snaps || hits ? kFireStiffness : kStiffness, trails, seconds);
    g_turning = std::min(Length(weight.speed[1]) + Length(weight.speed[2]), kTurnsFast) / kTurnsFast * g_look.at;
    pose = weight.at;
    float down = lowered.at * (melee ? kMeleeLowered : 1);
    float tip = kLoweredTip * down * kDegree;
    Place hold = TurnedBy(0, tip, 0);
    hold.at = pose.at + kLowered * down;
    hold.at = hold.at + kLoadShift * g_work.at;
    Place kicked = Kicked(1, 1) * Worked(off_ready) * g_pump_moves;
    Place level = hold * kicked * Place{{}, {pose.row[0], pose.row[1], pose.row[2]}} * Place{off * -1};
    if (g_aimed > 0) {
        const auto& [right, top] = small ? kSideways : kUpright;
        Place aimed = TurnedBy(0, tip * kAimLowered, 0) * AtEye(g_sights, right, top);
        Vec held = (aimed * Place{off}).at;
        kicked = Kicked(kAimKick, kAimPush) * Mix(Place{}, g_pump_moves, kAimPump);
        aimed = Place{held} * kicked * Place{held * -1} * aimed;
        level = Mix(level, aimed, g_aimed);
    }
    last = g_sway * level;
    if (g_melee_hands == 1 && g_handled > 0 && slaps) {
        // his palm gives as the stick lands
        float gives = std::clamp((kStickSlap.row[1].y - weight.at.row[1].y) / kPalmGives, 0.0f, 1.0f);
        g_left_hand.wrist = Inverse(level) * Mix(kStickSlap, weight.at, gives) * kPalm;
    }
    const Place& drawn_at = placed();
    float twirled = Eased((look.into - kTwirlsAt) / kTwirlSeconds);
    if (melee && slaps && twirled < 1) {
        // about his hand, which is off the model's middle
        g_flipped = Place{off} * TurnedBy(0, 0, std::remainder(kTurn * twirled, kTurn) * g_look.at) * Place{off * -1};
        g_hand_open = 2 * twirled * (1 - twirled) * g_look.at;
    }
    if (bat && !look.other && g_handled > 0) {
        // that hand waits for the bat, and lets it go where it was
        const auto& [come, go] = kBarrelHeld;
        static Place barrel;
        float met = Eased((look.into - come) / kBarrelMeets + 1);
        if (look.into < go) barrel = Mix(kStretchLow * Place{off * -1}, drawn_at, met);
        g_left_hand.wrist = Inverse(drawn_at) * barrel * kOnBarrel;
    }
    float flown = (look.into - kFlipsAt) / kInAir;
    if (juggles && flown > 0 && flown < 1) {
        g_hand_open = std::min({flown, 1 - flown, kHandOpens / kInAir}) * kInAir / kHandOpens * g_look.at;
        g_flipped = Flipped(drawn_at, flown, g_look.at);
    }
    if (juggles && g_handled > 0) {
        Place in_left = Inverse(weight.at) * Mirrored(Keyed(kLeftJuggles, look.into, kFlipHold));
        const auto& [there, back] = kPassesAt;
        float over = std::clamp((look.into - there) / kPassSeconds, 0.0f, 1.0f) -
                     std::clamp((look.into - back) / kPassSeconds, 0.0f, 1.0f);  // 1 in his left hand
        float rise = 4 * kPassUp * over * (1 - over);
        Place thing = Mix(Place{}, in_left, over);
        thing.at = thing.at + Unturned(weight.at, {0, rise, 0});
        thing = Mix(Place{}, thing, g_look.at);
        // off the grip, which is off the model's middle
        g_flipped = Place{off} * thing * Place{off * -1};
        g_hand_open = std::min(over / kShutsBy, 1.0f) * g_look.at;
        g_left_hand.passes = true;
        g_left_hand.wrist = Place{off} * in_left * Place{off * -1};
        g_left_hand.closed = std::clamp((over - 1) / kShutsBy + 1, 0.0f, 1.0f);
    }
    return drawn_at;
}

void RaiseCarGun(uint32_t player, float seconds) {
    uint32_t held = R32(player + XDK_Human_HeldItem);
    uint32_t item = held ? R32(held + kItemGun) : 0;
    uint32_t type = item ? R32(item + kGunType) : 0;
    bool up = type && R32(type + kTypeUse) < 2 && (R32(player + XDK_Human_PoseFlags) & kRaised);
    g_car.Go(up ? 1.0f : 0.0f, seconds, up ? kCarUpSeconds : kCarDownSeconds);
}

float CarGunUp() { return std::clamp(g_car.at, 0.0f, 1.0f); }

float CarGunBothHands() { return g_car_both; }

Place HoldCarGun(uint32_t player, const Place& gun, Vec grip, bool left) {
    static Weight weight;
    static Share reload;
    static ViewTurn lag{};
    static uint32_t last_ms = 0;
    float seconds = std::max(FrameSeconds(), 0.0001f);
    uint32_t now_ms = R32(SYM_TimerMs);
    bool fresh = now_ms - last_ms > kAwayMs;
    last_ms = now_ms;
    static Place shown;
    if (Paused() && !fresh) return shown;
    uint32_t item = R32(R32(player + XDK_Human_HeldItem) + kItemGun);
    uint32_t type = R32(item + kGunType);
    uint32_t kind = std::min(R32(type + kTypeClass), uint32_t(std::size(kKicks) - 1));
    bool small = kind <= kSmg;
    g_sights = SightsOf(ReadCString(R32(type), 32));
    g_pumped = 0;
    if (fresh) reload = {};
    reload.Go(Reloading(item) ? 1.0f : 0.0f, seconds, kReloadSeconds);
    g_car_both = small ? 0.0f : 1 - reload.at;
    SettleKick(item, kind, seconds);
    ViewTurn turn = TurnView(seconds);
    if (fresh) turn = lag = {};
    Ease(lag.yaw, turn.yaw, 12.0f, seconds);
    Ease(lag.pitch, turn.pitch, 12.0f, seconds);

    Place pose = small ? kShortFire : kLongFire;
    pose.at = small ? kCarShort : kCarLong;
    Place lower = small ? kCarReload : kLongFire;
    if (!small) lower.at = kCarLongReload;
    pose = Mix(pose, lower, reload.at);
    float tip = kLoweredTip * (1 - CarGunUp());
    pose.at = pose.at + kCarLowered * (1 - CarGunUp());
    if (left) pose = Mirrored(pose);
    if (fresh) weight = {pose};
    weight.Follow(pose, kStiffness, 0, seconds);
    const auto& [at, rows] = weight.at;
    Place hold = TurnedBy(-lag.yaw * kCarLag * kDegree, (tip - lag.pitch * kCarLag) * kDegree, 0);
    hold.at = at;
    Place turned = Kicked(1, 1) * Place{{}, {rows[0], rows[1], rows[2]}};
    return shown = hold * turned * Place{Unturned(gun, grip - gun.at) * -1};
}

}  // namespace sr
