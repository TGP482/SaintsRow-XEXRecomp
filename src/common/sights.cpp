#include "common/sights.h"

#include <numbers>

namespace sr {
namespace {

// measured on the models, short guns have no left hand on them. The sniper rifle has its scope and the rocket
// launchers their sight at the side
constexpr struct {
    std::string_view gun;
    Sights sights;
} kSights[] = {
    {"beretta", {{0, 0.098f, -0.002f}, {0, 0.098f, 0.178f}, 0.6f, 0,
     {}, {-0.017f, 0.006f, -0.013f}}},
    {"glock", {{0.0045f, 0.032f, -0.126f}, {0.004f, 0.031f, 0.071f}, 0.6f, 0,
     {}, {-0.012f, 0, -0.003f}}},
    {"desert eagle", {{0.001f, 0.0985f, -0.026f}, {0.0005f, 0.0985f, 0.183f}, 0.6f, 0,
     {}, {-0.017f, 0.003f, 0.001f}}},
    {"desert_eagle_gold", {{0.001f, 0.0985f, -0.026f}, {0.0005f, 0.0985f, 0.183f}, 0.6f, 0,
     {}, {-0.017f, 0.003f, 0.001f}}},
    {"magnum", {{0.0065f, 0.018f, -0.073f}, {0.0065f, 0.0215f, 0.134f}, 0.6f, 0,
     {}, {-0.013f, 0.012f, 0.002f}}},
    {"tec9", {{0.0025f, 0.155f, -0.155f}, {0.002f, 0.155f, 0.153f}, 0.54f, 0,
     {}, {-0.019f, -0.001f, -0.006f}}},
    {"tec9b", {{0.0025f, 0.155f, -0.155f}, {0.002f, 0.155f, 0.153f}, 0.54f, 0,
     {}, {-0.019f, -0.001f, -0.006f}}},
    {"mac10", {{0, 0.139f, -0.148f}, {0, 0.128f, 0.085f}, 0.54f, 0,
     {}, {-0.009f, -0.01f, -0.006f}}},
    {"m16", {{0.0255f, 0.157f, -0.15f}, {0.0255f, 0.147f, 0.291f}, 0.26f, 10,
     {-0.012f, 0.031f, 0}, {-0.03f, -0.004f, -0.01f}}},
    {"ak47", {{-0.0125f, 0.075f, 0.122f}, {-0.013f, 0.074f, 0.55f}, 0.36f, 0,
     {-0.019f, 0.03f, 0}, {-0.018f, -0.004f, -0.006f}}},
    {"pump_action_shotgun", {{0, 0.112f, -0.056f}, {0, 0.1145f, 0.486f}, 0.3f, 0,
     {-0.009f, -0.004f, 0}, {-0.017f, -0.005f, -0.012f}}},
    {"spas12", {{0, 0.1f, -0.1f}, {0, 0.1f, 0.1f}, 0.26f, 0,
     {-0.009f, 0.025f, 0}, {-0.018f, 0, -0.019f}}},
    {"spas12b", {{0, 0.1f, -0.1f}, {0, 0.1f, 0.1f}, 0.26f, 0,
     {-0.009f, 0.025f, 0}, {-0.018f, 0, -0.019f}}},
    {"twelve_gauge", {{0, 0.012f, -0.14f}, {0, 0.012f, 0.243f}, 0.3f, 0,
     {-0.014f, 0.004f, 0}, {-0.014f, 0.003f, -0.016f}}},
    {"pimpcane", {{-0.001f, 0.111f, -0.05f}, {-0.001f, 0.102f, 0.8f}, 0.3f, 0,
     {-0.014f, 0.006f, 0}, {-0.041f, -0.01f, -0.021f}}},
    {"sniper_rifle", {{}, {}, 0, 0,
     {-0.027f, 0.023f, 0}, {-0.018f, 0, -0.02f}}},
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
