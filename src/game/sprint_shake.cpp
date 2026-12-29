// SPRINT CAMERA SHAKE: while the player sprints on foot the drawn camera bobs and sways side to side. Only the frame
// handed to the renderer turns, so aiming and the game's own camera are left alone.
#include <algorithm>
#include <bit>
#include <cmath>
#include <random>

#include "common/head_view.h"
#include "common/mouse.h"
#include "common/settings.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr int32_t kStepMs = 250;  // a new target this often
constexpr int32_t kLongestFrameMs = 100;
constexpr float kBob = 0.0045f;  // radians
constexpr float kSway = kBob * 20.0f;
constexpr float kBobKept = 0.9f;  // of the last drawn bob, per 30 fps frame
constexpr float kFrameMs = 1000.0f / 30.0f;
constexpr float kSwayFollow = 1.4f;  // of the way to the sway, per second

// FrameCamera: +0 position, +0xC right, up and forward rows
constexpr uint32_t kRight = 0xC;
constexpr uint32_t kUp = 0x18;
constexpr uint32_t kForward = 0x24;
constexpr uint8_t kSprinting = 4;  // XDK_Human_SprintFlags bit, set while stamina lasts (82484F68)

struct Ease {
    float from = 0.0f;
    float to = 0.0f;
    float At(float t) const { return std::lerp(from, to, t); }
};

struct Shake {
    Ease bob;
    Ease sway;
    int32_t step_ms = 0;
    bool sprinting = false;
    float drawn_bob = 0.0f;
    float drawn_sway = 0.0f;
    uint32_t last_ms = 0;
};

Shake g_shake;
std::minstd_rand g_random;

float Random(float most) { return std::uniform_real_distribution<float>(-most, most)(g_random); }

bool Sprinting() {
    uint32_t player = R32(SYM_Player);
    if (!player || !sr::OnFoot() || !sr::InPlay()) return false;
    return (R8(player + XDK_Human_SprintFlags) & kSprinting) != 0;
}

// eases from where it is now; the sway swings to the other side each step
void NextStep(Shake& s, bool sprinting) {
    float t = std::min(float(s.step_ms) / kStepMs, 1.0f);
    float side = s.sway.to > 0.0f ? -1.0f : 1.0f;
    s.bob = {s.bob.At(t), sprinting ? Random(kBob) + Random(kBob / 2) : 0.0f};
    s.sway = {s.sway.At(t), sprinting ? side * std::abs(Random(kSway)) : 0.0f};
    s.step_ms = 0;
    s.sprinting = sprinting;
}

void Update(Shake& s, int32_t ms) {
    bool sprinting = Sprinting();
    s.step_ms += ms;
    if (s.step_ms >= kStepMs || sprinting != s.sprinting) NextStep(s, sprinting);
    float bob = s.bob.At(float(s.step_ms) / kStepMs);
    s.drawn_bob += (bob - s.drawn_bob) * (1.0f - std::pow(kBobKept, ms / kFrameMs));
    float sway = s.sway.At(float(s.step_ms) / kStepMs);
    s.drawn_sway += (sway - s.drawn_sway) * std::min(kSwayFollow * ms / 1000.0f, 1.0f);
}

void ReadRow(uint32_t at, float (&row)[3]) {
    for (int i = 0; i < 3; i++) row[i] = GF(at + i * 4);
}

void WriteRow(uint32_t at, const float (&row)[3]) {
    for (int i = 0; i < 3; i++) W32(at + i * 4, std::bit_cast<uint32_t>(row[i]));
}

// turns a toward b and b away from a
void Turn(float (&a)[3], float (&b)[3], float radians) {
    float c = std::cos(radians);
    float s = std::sin(radians);
    for (int i = 0; i < 3; i++) {
        float ai = a[i];
        a[i] = ai * c + b[i] * s;
        b[i] = b[i] * c - ai * s;
    }
}

}  // namespace

void SprintShakeCamera(PPCContext& ctx, uint8_t*) {
    sr::PlaceHeadView(ctx);
    Shake& s = g_shake;
    uint32_t now = R32(SYM_GameMs);
    int32_t ms = std::clamp(int32_t(now - s.last_ms), 0, kLongestFrameMs);
    s.last_ms = now;
    if (!sr::Get().sprint_shake) {
        s = {.last_ms = now};
        return;
    }
    Update(s, ms);
    uint32_t camera = SYM_FrameCamera;
    float right[3];
    float up[3];
    float forward[3];
    ReadRow(camera + kRight, right);
    ReadRow(camera + kUp, up);
    ReadRow(camera + kForward, forward);
    Turn(up, forward, s.drawn_bob);
    Turn(right, up, s.drawn_sway);
    WriteRow(camera + kRight, right);
    WriteRow(camera + kUp, up);
    WriteRow(camera + kForward, forward);
}
