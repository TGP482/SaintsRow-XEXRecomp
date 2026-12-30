#include "common/sights.h"

#include <numbers>

namespace sr {
namespace {

// a stock with a scope close over it, then a launcher's tube held from above and the laser one's wider tube
constexpr Fingers kUnderScope = {0.34f, 1.33f, 0.32f, 1.38f, {0.9f, 0.31f, 0.31f}, {0.18f, 0.14f, 0.97f}};
constexpr Fingers kOverTube = {0.39f, 1.21f, 0.61f, 1.22f, {0.8f, 0.61f, 0}, {0.96f, 0.23f, 0.17f}};
constexpr Fingers kOverWideTube = {0.68f, 1.17f, 0.38f, 0.74f, {0.87f, 0.47f, -0.12f}, {0.83f, 0.47f, 0.31f}};

// measured on the models, short guns have no left hand on them. The sniper rifle has its scope and the rocket
// launchers their sight at the side
constexpr struct {
    std::string_view gun;
    Sights sights;
} kSights[] = {
    {"beretta", {{0, 0.098f, -0.002f}, {0, 0.098f, 0.178f}, 0.6f, 0,
     {}, {-0.017f, 0.006f, -0.013f}, kUnderBarrel, {0, 0.028f, 0.07f}}},
    {"glock", {{0.0045f, 0.032f, -0.126f}, {0.004f, 0.031f, 0.071f}, 0.6f, 0,
     {}, {-0.012f, 0, -0.003f}, kUnderBarrel, {0.004f, -0.036f, -0.021f}}},
    {"desert eagle", {{0.001f, 0.0985f, -0.026f}, {0.0005f, 0.0985f, 0.183f}, 0.6f, 0,
     {}, {-0.017f, 0.003f, 0.001f}, kUnderBarrel, {0, 0.031f, 0.052f}}},
    {"desert_eagle_gold", {{0.001f, 0.0985f, -0.026f}, {0.0005f, 0.0985f, 0.183f}, 0.6f, 0,
     {}, {-0.017f, 0.003f, 0.001f}, kUnderBarrel, {0, 0.031f, 0.052f}}},
    {"magnum", {{0.0065f, 0.018f, -0.073f}, {0.0065f, 0.0215f, 0.134f}, 0.6f, 0,
     {}, {-0.013f, 0.012f, 0.002f}, kUnderBarrel, {0, -0.074f, -0.042f}}},
    {"tec9", {{0.0025f, 0.155f, -0.155f}, {0.002f, 0.155f, 0.153f}, 0.54f, 0,
     {}, {-0.019f, -0.001f, -0.006f}, kUnderBarrel, {0, 0.054f, -0.056f}}},
    {"tec9b", {{0.0025f, 0.155f, -0.155f}, {0.002f, 0.155f, 0.153f}, 0.54f, 0,
     {}, {-0.019f, -0.001f, -0.006f}, kUnderBarrel, {0, 0.054f, -0.056f}}},
    {"mac10", {{0, 0.139f, -0.148f}, {0, 0.128f, 0.085f}, 0.54f, 0,
     {}, {-0.009f, -0.01f, -0.006f}, kUnderBarrel, {0, 0.036f, -0.006f}}},
    {"m16", {{0.0255f, 0.157f, -0.15f}, {0.0255f, 0.147f, 0.291f}, 0.26f, 10,
     {-0.011f, 0.019f, 0}, {-0.03f, -0.004f, -0.01f}}},
    {"ak47", {{-0.0125f, 0.075f, 0.122f}, {-0.013f, 0.074f, 0.55f}, 0.38f, 0,
     {-0.019f, 0.026f, 0}, {-0.018f, -0.004f, -0.006f}}},
    {"pump_action_shotgun", {{0, 0.112f, -0.056f}, {0, 0.1145f, 0.486f}, 0.3f, 0,
     {-0.013f, -0.008f, 0}, {-0.017f, -0.005f, -0.012f}, kUnderBarrel, {},
     {0.08f, {1, 1.15f}, {1.88f, 2.14f}, 0.12f, 0.37f}}},
    {"spas12", {{0, 0.1f, -0.1f}, {0, 0.1f, 0.1f}, 0.275f, 0,
     {-0.017f, -0.007f, 0}, {-0.018f, 0, -0.019f}, kUnderBarrel, {}, {0.08f, {}, {1.94f, 2.18f}}}},
    {"spas12b", {{0, 0.1f, -0.1f}, {0, 0.1f, 0.1f}, 0.275f, 0,
     {-0.017f, -0.007f, 0}, {-0.018f, 0, -0.019f}, kUnderBarrel, {}, {0.08f, {}, {1.94f, 2.18f}}}},
    {"twelve_gauge", {{0, 0.012f, -0.14f}, {0, 0.012f, 0.243f}, 0.3f, 0,
     {-0.011f, -0.003f, 0}, {-0.014f, 0.003f, -0.016f}}},
    {"pimpcane", {{-0.001f, 0.111f, -0.05f}, {-0.001f, 0.102f, 0.8f}, 0.3f, 0,
     {-0.018f, 0.008f, 0}, {-0.041f, -0.01f, -0.021f}, kUnderBarrel, {}, {0.08f, {1, 1.15f}}}},
    {"sniper_rifle", {{}, {}, 0, 0,
     {-0.022f, 0.019f, -0.002f}, {-0.018f, 0, -0.02f}, kUnderScope}},
    {"rpg_launcher", {{}, {}, 0, 0,
     {-0.016f, -0.008f, -0.001f}, {-0.018f, 0, -0.017f}, kOverTube}},
    {"rpg_laser", {{}, {}, 0, 0,
     {-0.021f, 0.003f, -0.006f}, {-0.018f, 0, -0.017f}, kOverWideTube}},
    // from here on their up goes along the handle, each has the hand closed around its own shape
    {"grenade", {.right = {0.004f, 0.005f, -0.01f},
     .grip = {0.22f, 0.42f, 0.31f, 0.56f, {0.68f, 0.65f, 0.35f}, {0.71f, 0.68f, 0.18f}}}},
    {"molotov", {.right = {0.019f, -0.068f, -0.002f},
     .grip = {0.53f, 0.63f, 0.31f, 0.4f, {0.53f, 0.82f, 0.19f}, {0.66f, 0.75f, 0.05f}}}},
    {"pipe_bomb", {.right = {0.013f, -0.001f, 0.007f},
     .grip = {0.88f, 0.95f, 0.64f, 0.74f, {0.46f, 0.77f, 0.44f}, {0.88f, 0.39f, 0.27f}}}},
    {"tire_iron", {.right = {-0.011f, 0.016f, -0.008f},
     .grip = {1.21f, 1.89f, 0.55f, 1.69f, {0.98f, 0.1f, 0.17f}, {0.6f, 0.1f, 0.79f}}}},
    {"nightstick", {.right = {0.003f, -0.022f, 0.011f},
     .hole = {0, 0.32f, 0},
     .grip = {1.24f, 1.37f, 0.86f, 1.09f, {0.61f, 0.76f, 0.22f}, {0.99f, -0.14f, -0.06f}}}},
    {"knife", {.right = {-0.005f, -0.012f, 0.015f},
     .grip = {1.48f, 1.68f, 1.13f, 1.76f, {0.81f, 0.26f, 0.52f}, {0.98f, 0.11f, -0.16f}}}},
    {"40oz", {.right = {0.012f, -0.081f, -0.002f},
     .grip = {0.25f, 0.32f, 0.25f, 0.32f, {0.22f, 0.94f, 0.25f}, {0.77f, 0.15f, 0.62f}}}},
    {"gin_n_juice", {.right = {0.046f, 0.005f, -0.003f},
     .grip = {0.23f, 0.56f, 0.87f, 1.03f, {0.85f, 0.52f, -0.04f}, {0.29f, 0.86f, 0.42f}}}},
    {"hennessy", {.right = {-0.028f, 0.004f, -0.005f},
     .grip = {1.05f, 1.56f, 0.87f, 1.51f, {1, 0.04f, -0.04f}, {0.41f, 0.91f, -0.06f}}}},
    {"krystal", {.right = {0.01f, -0.06f, 0.001f},
     .grip = {0.38f, 0.48f, 0.44f, 0.51f, {0.78f, 0.47f, 0.41f}, {0, 0.79f, 0.62f}}}},
    {"large_softdrink", {.right = {0.033f, -0.026f, -0.004f},
     .grip = {0.14f, 0.22f, 0.01f, 0.11f, {0.4f, 0.28f, 0.87f}, {0.44f, 0.23f, 0.87f}}}},
    {"pcp", {.right = {0.014f, -0.065f, -0.01f},
     .grip = {1.27f, 1.42f, 0.8f, 0.95f, {0.77f, 0.6f, 0.19f}, {0.36f, -0.02f, 0.93f}}}},
    // the game's swing has the hands off the end of it, they go up onto the handle
    {"baseball_bat", {.left = {-0.026f, 0.182f, 0.035f}, .right = {0.007f, 0.152f, 0.025f},
     .around = {1.2f, 1.32f, 0.68f, 1.07f, {0.77f, 0.41f, 0.48f}, {0.7f, 0.6f, 0.4f}},
     .grip = {1.09f, 1.2f, 0.71f, 0.94f, {0.57f, 0.72f, 0.41f}, {0.91f, 0.11f, 0.39f}}}},
};

}  // namespace

Sights SightsOf(std::string_view gun) {
    for (const auto& known : kSights) {
        if (known.gun == gun) return known.sights;
    }
    return {};
}

Place AtEye(const Sights& sights, Vec right, Vec up) {
    float lean = sights.lean * std::numbers::pi_v<float> / 180.0f;
    Vec top = {std::sin(lean), std::cos(lean), 0};
    // the sights' own right, up and way ahead on the model, then those in the view
    Place line{sights.rear, {}};
    line.row[2] = Unit(sights.front - sights.rear);
    line.row[0] = Unit(Cross(top, line.row[2]));
    line.row[1] = Cross(line.row[2], line.row[0]);
    return Place{{0, 0, sights.distance}, {right, up, {0, 0, 1}}} * Inverse(line);
}

}  // namespace sr
