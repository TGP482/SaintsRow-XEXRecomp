// The DEBUG page's noclip: the noclip key flies the player through walls along the camera. While flying the player's
// own movement and character proxy step are skipped, so nothing pulls it down; leaving drops it where it is. Jump
// rises, crouch sinks, sprint and kick step the speed up and down, each wrapping round.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include "common/keys.h"
#include "common/menu.h"
#include "common/settings.h"
#include "core/input.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;
namespace K = sr::keys;

namespace {

// human
constexpr uint32_t kPosition = 0x14;  // x, y, z with y up
constexpr uint32_t kVehicle = 0x9C0;  // handle of the vehicle it is in, 0 on foot
// Camera: its 3x3 matrix rows
constexpr uint32_t kCameraRight = 0x50;
constexpr uint32_t kCameraForward = 0x68;

constexpr float kBaseSpeed = 12.0f;  // metres a second at the base step
constexpr float kSpeedSteps[] = {0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f};
constexpr int kBaseStep = 3;
constexpr int kStickDead = 7849;

// the pad buttons noclip takes, keys included as they ride on the pad
constexpr uint16_t kRise = input::kX;                // jump
constexpr uint16_t kSink = input::kLeftThumb;        // crouch
constexpr uint16_t kFaster = input::kRightShoulder;  // sprint
constexpr uint16_t kSlower = input::kLeftShoulder;   // kick

// pad poll writes, the game thread reads
std::atomic<bool> g_on{false};
std::atomic<float> g_strafe{0.0f};
std::atomic<float> g_forward{0.0f};
std::atomic<float> g_rise{0.0f};
std::atomic<int> g_step{kBaseStep};

float Stick(int16_t value) { return std::abs(value) < kStickDead ? 0.0f : std::max(value / 32767.0f, -1.0f); }

void StepSpeed(bool faster, bool slower) {
    static bool was_faster = false;
    static bool was_slower = false;
    int count = int(std::size(kSpeedSteps));
    int step = g_step;
    if (faster && !was_faster) step = (step + 1) % count;
    if (slower && !was_slower) step = (step + count - 1) % count;
    g_step = step;
    was_faster = faster;
    was_slower = slower;
}

void WF(uint32_t addr, float value) {
    uint32_t raw;
    std::memcpy(&raw, &value, 4);
    W32(addr, raw);
}

// strafe along the camera's right, forward along its look, rise straight up
void Fly(PPCContext& ctx, uint32_t player, float seconds) {
    float distance = kBaseSpeed * kSpeedSteps[g_step] * seconds;
    float strafe = g_strafe * distance;
    float forward = g_forward * distance;
    float rise = g_rise * distance;
    if (strafe == 0.0f && forward == 0.0f && rise == 0.0f) return;
    uint32_t right = SYM_Camera + kCameraRight;
    uint32_t ahead = SYM_Camera + kCameraForward;
    uint32_t from = player + kPosition;
    static const uint32_t to = mem::AllocSystem(12);
    WF(to, GF(from) + GF(right) * strafe + GF(ahead) * forward);
    WF(to + 4, GF(from + 4) + GF(right + 4) * strafe + GF(ahead + 4) * forward + rise);
    WF(to + 8, GF(from + 8) + GF(right + 8) * strafe + GF(ahead + 8) * forward);
    CallGuest(ctx, SYM_Human_SetPosition, {player, to, 0, 0xFFFFFFFFu});
}

}  // namespace

namespace sr {

// port 0 after the keys merged in: the toggle, and while flying the move and the buttons noclip takes
void NoclipPad(input::Pad& pad) {
    static bool was_key = false;
    bool key = K::ActionHeld(K::kNoclip);
    uint32_t player = R32(SYM_Player);
    bool on_foot = player && !R32(player + kVehicle);
    if (!Get().noclip || !on_foot) g_on = false;
    else if (key && !was_key) g_on = !g_on;
    was_key = key;
    // the pause menu keeps its controls
    if (!g_on || int32_t(R32(SYM_PauseDepth)) > 0) return;
    uint16_t buttons = pad.buttons;
    StepSpeed(buttons & kFaster, buttons & kSlower);
    g_strafe = Stick(pad.lx);
    g_forward = Stick(pad.ly);
    g_rise = float(bool(buttons & kRise)) - float(bool(buttons & kSink));
    pad.buttons = buttons & ~(kRise | kSink | kFaster | kSlower);
    pad.lx = 0;
    pad.ly = 0;
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(Human_Move));

// (r3 human, f1 seconds) the flying player skips its own movement
PPC_FUNC(GUEST(Human_Move)) {
    uint32_t human = uint32_t(ctx.r[3]);
    if (!g_on || human != R32(SYM_Player)) {
        GUEST_ORIG(Human_Move)(ctx, base);
        return;
    }
    Fly(ctx, human, float(ctx.f[1]));
}
