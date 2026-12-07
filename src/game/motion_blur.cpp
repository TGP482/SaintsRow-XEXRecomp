// MOTION BLUR: the scene smeared along each pixel's motion over the last few milliseconds, more the faster the player
// goes: walking, sprinting, falling, blown over by an explosion or driving. The motion vectors carry each object's own
// motion, so the player and the car the camera follows stay sharp.
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <utility>

#include "common/mouse.h"
#include "common/settings.h"
#include "game/render_state.h"

using namespace kernel;

namespace {

// ms of motion a pixel smears over, and the farthest it reaches in uv
struct Strength {
    float ms;
    float most;
};
constexpr Strength kOnFoot = {1.5f, 0.01f};
constexpr Strength kSprint = {3.0f, 0.5f};
constexpr Strength kFalling = {5.0f, 0.025f};
constexpr Strength kBlownOver = {13.0f, 0.5f};
constexpr Strength kDriving = {4.0f, 0.5f};
constexpr float kFallFrom = 1.0f;  // m/s down where falling starts to take over
constexpr float kFallTo = 6.5f;

constexpr uint32_t kPosition = 0x14;  // Human x, y, z with y up
constexpr uint8_t kSprinting = 4;     // XDK_Human_SprintFlags bit

struct Last {
    uint32_t player = 0;
    float height = 0;
};

Last g_last;
std::atomic<bool> g_blown_over{false};  // until the player's ragdoll gets up
std::atomic<uint64_t> g_now{0};  // gpu::MotionBlur's two floats

// 0 standing or rising, 1 falling as fast as kFallTo
float FallShare(uint32_t player, float seconds) {
    float height = GF(player + kPosition + 4);
    Last was = std::exchange(g_last, {player, height});
    if (was.player != player) return 0;
    float down = (was.height - height) / seconds;
    return std::clamp((down - kFallFrom) / (kFallTo - kFallFrom), 0.0f, 1.0f);
}

Strength Pick(uint32_t player, float seconds) {
    if (!sr::OnFoot()) {
        g_last = {};
        return kDriving;
    }
    if (R32(player + XDK_Human_Ragdoll) == 0) g_blown_over = false;
    bool sprinting = (R8(player + XDK_Human_SprintFlags) & kSprinting) != 0;
    Strength s = sprinting ? kSprint : kOnFoot;
    if (g_blown_over) s = kBlownOver;
    float fall = FallShare(player, seconds);
    return {std::lerp(s.ms, kFalling.ms, fall), std::lerp(s.most, kFalling.most, fall)};
}

void Store(const gpu::MotionBlur& b) {
    g_now = uint64_t(std::bit_cast<uint32_t>(b.scale)) << 32 | std::bit_cast<uint32_t>(b.most);
}

}  // namespace

// 82458A50 once an explosion's push knocked r31 into a ragdoll
void ExplosionKnockdown(PPCContext& ctx, uint8_t*) {
    if (uint32_t(ctx.r[31]) == R32(SYM_Player)) g_blown_over = true;
}

// Frame_Build once it handed the renderer its camera, once a game frame
void MotionBlurFrame(PPCContext&, uint8_t*) {
    uint32_t player = R32(SYM_Player);
    float seconds = GF(SYM_FrameTimeRaw);
    if (!sr::Get().motion_blur || !player || !sr::InPlay() || seconds <= 0) {
        g_last = {};
        Store({});
        return;
    }
    Strength s = Pick(player, seconds);
    Store({s.ms / (seconds * 1000.0f), s.most});
}

namespace sr {

gpu::MotionBlur MotionBlurNow() {
    uint64_t v = g_now.load(std::memory_order_relaxed);
    return {std::bit_cast<float>(uint32_t(v >> 32)), std::bit_cast<float>(uint32_t(v))};
}

}  // namespace sr
