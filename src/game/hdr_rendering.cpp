// HDR RENDERING: the scene drawn in half floats, then a soft glow of the whole scene added over it and a warm, muted
// colour grade, both following the time of day.
#include <algorithm>
#include <array>
#include <cmath>

#include "common/menu.h"
#include "common/settings.h"
#include "game/render_state.h"

namespace {

// minutes past midnight, the glow's reach, then the grade: tint out of 255 times its multiplier, saturation, added
// brightness over 1, contrast
struct Hour {
    int minutes;
    float reach;
    float tint[3];
    float multiplier;
    float saturation;
    float brightness;
    float contrast;
};
constexpr std::array<Hour, 8> kDay = {{
    {3 * 60 + 30, 15, {163, 187, 194}, 1.0f, 0.65f, 1.16f, 1.2f},
    {5 * 60 + 15, 25, {180, 168, 183}, 1.1f, 0.45f, 1.05f, 1.25f},
    {9 * 60, 20, {202, 181, 166}, 1.1f, 0.5f, 1.05f, 1.25f},
    {12 * 60, 25, {202, 175, 149}, 1.1f, 0.5f, 1.0f, 1.3f},
    {17 * 60, 25, {185, 155, 134}, 1.1f, 0.5f, 1.02f, 1.25f},
    {19 * 60, 30, {197, 156, 126}, 1.1f, 0.6f, 1.05f, 1.25f},
    {20 * 60, 20, {148, 152, 171}, 1.1f, 0.6f, 1.1f, 1.25f},
    {21 * 60 + 30, 15, {163, 187, 194}, 1.0f, 0.65f, 1.16f, 1.2f},
}};
static_assert(std::is_sorted(kDay.begin(), kDay.end(),
                             [](const Hour& a, const Hour& b) { return a.minutes < b.minutes; }));
constexpr float kSpreadPerReach = 1.0f / 10000;  // a blur tap's step in uv of the screen's height
constexpr int kMinutesPerDay = 24 * 60;

}  // namespace

namespace sr {

gpu::HdrLook HdrLookNow() {
    int now = GameTime();
    if (!Get().hdr_rendering || now < 0) return {};
    size_t next = 0;
    while (next < kDay.size() && kDay[next].minutes <= now) next++;
    // past the last hour of the day it eases into the first of the next
    const Hour& a = kDay[(next + kDay.size() - 1) % kDay.size()];
    const Hour& b = kDay[next % kDay.size()];
    int span = (b.minutes - a.minutes + kMinutesPerDay) % kMinutesPerDay;
    float t = float((now - a.minutes + kMinutesPerDay) % kMinutesPerDay) / float(span);
    auto mix = [t](float x, float y) { return std::lerp(x, y, t); };
    gpu::HdrLook look;
    look.spread = mix(a.reach, b.reach) * kSpreadPerReach;
    look.saturation = mix(a.saturation, b.saturation);
    look.contrast = mix(a.contrast, b.contrast);
    look.brightness = mix(a.brightness, b.brightness) - 1;
    look.tint = 0;
    for (int i = 0; i < 3; i++) {
        float c = mix(a.tint[i] * a.multiplier, b.tint[i] * b.multiplier);
        look.tint = look.tint << 8 | uint32_t(std::clamp(c, 0.0f, 255.0f));
    }
    return look;
}

}  // namespace sr
