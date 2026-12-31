// FIRST PERSON: as he swims the game keeps his place at the surface and not his feet, so eyes a man's height over that
// would walk on the water. They float over it with the neck of the game's own animation
#include "common/swim.h"

#include <algorithm>
#include <cmath>

using namespace kernel;

namespace sr {
namespace {

constexpr uint32_t kPosition = 0x14;  // of any object
constexpr uint32_t kState = 0x1FC;    // of a human
constexpr uint32_t kSwimming = 1;
constexpr uint32_t kObjectSize = 0x10;  // in Objects
// off Object_Water
constexpr uint8_t kInWater = 0x80;
constexpr uint32_t kSurface = 8;  // float, its height

constexpr float kAfloat = 0.34f;    // metres from his neck up to the eyes
constexpr float kAhead = 0.2f;      // and ahead of it, or looking down shows it cut off
constexpr float kClear = 0.2f;      // that the view stays over the water, twice the near plane
constexpr float kSeconds = 0.25f;   // from his feet to swimming
constexpr float kSettles = 9.0f;    // a second
constexpr float kHighestNeck = 0.1f;  // over the surface, that of the pose he stood in is still mixed in at first
constexpr float kComesUp = 2.5f;      // metres a second, getting out
constexpr float kMostOut = 0.5f;      // metres his place is over the surface at most, in the water
constexpr float kMostStep = 2.0f;     // metres, further in one frame and he was put somewhere else
constexpr float kPutSeconds = 0.5f;   // after that the eyes don't ease from where they were
constexpr uint32_t kAwayMs = 200;

float g_share = 0.0f;

float Surface(uint32_t object) { return GF(object + SYM_Object_Water + kSurface); }

// the game takes a few frames to see that something was put on land
bool InWater(uint32_t object) {
    bool touches = R8(object + SYM_Object_Water) & kInWater;
    return touches && GF(object + kPosition + 4) < Surface(object) + kMostOut;
}

}  // namespace

bool Swims(uint32_t player) { return R32(player + kState) == kSwimming && InWater(player); }

float Swimming() { return g_share * g_share * (3 - 2 * g_share); }

Vec FloatingEyes(uint32_t player, Vec eyes, Vec neck) {
    static bool swam = false;
    static float last = 0.0f;  // height
    static Vec last_place{};
    static float left = 0.0f;   // of the way from the height they were at
    static float since = 0.0f;  // seconds he was put here ago
    static uint32_t last_ms = 0;
    uint32_t now_ms = R32(SYM_TimerMs);
    bool swims = Swims(player);
    float seconds = GF(SYM_FrameTime);
    Vec place = ReadVec(player + kPosition);
    bool put = now_ms - last_ms > kAwayMs || Length(place - last_place) > kMostStep;
    since = put ? 0.0f : since + seconds;
    if (swims) eyes.y = Surface(player) + std::min(neck.y, kHighestNeck) + kAfloat;
    if (swims != swam) left = last - eyes.y;
    if (since < kPutSeconds) left = 0;
    // he sinks from the surface to his feet as he wades out, so up is slower than down
    if (swims) left *= std::exp(-kSettles * seconds);
    else left -= std::clamp(left, -kComesUp * seconds, kComesUp * seconds);
    eyes.y += left;
    float step = since < kPutSeconds ? 1.0f : seconds / kSeconds;
    g_share = std::clamp(g_share + (swims ? step : -step), 0.0f, 1.0f);
    last_ms = now_ms;
    last_place = place;
    swam = swims;
    eyes = OverWater(player, eyes);
    last = eyes.y;
    return eyes;
}

Vec OverWater(uint32_t player, Vec eyes) {
    uint32_t vehicle = R32(player + XDK_Human_Vehicle);
    uint32_t car = vehicle ? R32(SYM_Objects + (vehicle & 0xFFFF) * kObjectSize) : 0;
    uint32_t object = car ? car : player;
    if (InWater(object)) eyes.y = std::max(eyes.y, Surface(object) + kClear);
    return eyes;
}

Place SwimmingBody(uint32_t player, const Place& view, Vec neck) {
    Vec ahead = Unit({view.row[2].x, 0, view.row[2].z});
    Place body{view.at - ahead * (neck.z + kAhead), {Cross({0, 1, 0}, ahead), {0, 1, 0}, ahead}};
    body.at.y = Surface(player);  // his place sinks under it as he falls in
    return body;
}

}  // namespace sr
