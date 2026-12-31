// FIRST PERSON: shadows are stencil volumes, counted up and down over the depth of what is in view. The player's own go
// first and the arms and gun then get their count back, so only what is around the player shades them
#include "common/body_shadow.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "common/gun_view.h"
#include "common/head_view.h"
#include "common/mesh_parts.h"
#include "common/swim.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// a ShadowCasters entry
constexpr uint32_t kEntrySize = 0x24;
constexpr uint32_t kFlags = 8;
constexpr uint32_t kInView = 0xC;  // u8
constexpr uint32_t kCasts = 0x14;  // a bit for each light
constexpr uint32_t kReflected = 0x18;
constexpr uint32_t kDrawArgument = 0x20;
constexpr uint32_t kSkipped = 0x400000;     // kFlags
constexpr uint32_t kNotInPrePass = 0x1840;  // kFlags
constexpr uint8_t kNoVolume = 0x20;         // a kReflected bit
// ShadowVolumes, by caster and then light
constexpr uint32_t kCasterVolumes = 0x80;
constexpr uint32_t kVolumeSize = 8;
constexpr uint32_t kClosed = 0x24;  // u8 of what ShadowVolume_Setup fills
// what an entry draws, its virtual functions
constexpr uint32_t kDraw = 0x2C;
constexpr uint32_t kDrawVolume = 0x38;
constexpr uint32_t kPrePass = 7;

// the thread's state cache
constexpr uint32_t kThreadState = 0x1E0C;
constexpr uint32_t kStateLitCount = 0xF64;  // the count of what no volume covers
constexpr uint32_t kStatePassMode = 0xF68;
constexpr uint32_t kPrePassMode = 8;

// D3DRENDERSTATETYPE, and values
constexpr uint32_t kDepthFunc = 0x2C;
constexpr uint32_t kStencilFail = 0x74;
constexpr uint32_t kStencilDepthFail = 0x78;
constexpr uint32_t kStencilPass = 0x7C;
constexpr uint32_t kStencilFunc = 0x80;
constexpr uint32_t kStencilRef = 0x84;
constexpr uint32_t kBackFail = 0x90;
constexpr uint32_t kBackDepthFail = 0x94;
constexpr uint32_t kBackPass = 0x98;
constexpr uint32_t kBackFunc = 0x9C;
constexpr uint32_t kKeep = 0;
constexpr uint32_t kReplace = 2;
constexpr uint32_t kGreaterEqual = 6;
constexpr uint32_t kAlways = 7;

constexpr float kFlatten = 0.1f;  // all of it is as near as 11 cm then, no wall gets that close

struct Queued {
    uint32_t drawn[32];
    uint32_t count = 0;

    void Add(uint32_t entry) {
        if (count < std::size(drawn)) drawn[count++] = R32(entry);
    }
    bool Has(uint32_t object) const { return std::find(drawn, drawn + count, object) != drawn + count; }
};
Queued g_unseen;
Queued g_held;
float g_held_depth = 1.0f;
bool g_on_foot = true;

thread_local bool g_own_drawn = false;  // the light's loop is past the player's own volumes

template <typename F>
void EachEntry(const Queued& queued, F&& use) {
    uint32_t count = R32(SYM_ShadowCasterCount);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t entry = SYM_ShadowCasters + i * kEntrySize;
        if (queued.Has(R32(entry)) && !(R32(entry + kFlags) & kSkipped)) use(entry, i);
    }
}

void CallDrawn(PPCContext& ctx, uint32_t entry, uint32_t function, uint32_t a, uint32_t b) {
    uint32_t object = R32(entry);
    CallGuest(ctx, R32(R32(object) + function), {object, a, b, R32(entry + kDrawArgument)});
}

// the arms and gun as the pre pass drew them, but into the count alone
void Uncover(PPCContext& ctx) {
    uint32_t state = R32(uint32_t(ctx.r[13])) + kThreadState;
    uint32_t lit = R32(R32(state) + kStateLitCount);
    const uint32_t states[][2] = {{kDepthFunc, kAlways},     {kStencilFunc, kAlways},     {kStencilRef, lit},
                                  {kStencilPass, kReplace},  {kStencilFail, kKeep},       {kStencilDepthFail, kKeep},
                                  {kBackFunc, kAlways},      {kBackPass, kReplace},       {kBackFail, kKeep},
                                  {kBackDepthFail, kKeep}};
    for (const auto& s : states) CallGuest(ctx, SYM_Render_SetState, {s[0], s[1]});
    W32(R32(state) + kStatePassMode, kPrePassMode);
    EachEntry(g_held, [&](uint32_t entry, uint32_t) {
        if (R8(entry + kInView) && !(R32(entry + kFlags) & kNotInPrePass)) CallDrawn(ctx, entry, kDraw, kPrePass, 0);
    });
    W32(R32(state) + kStatePassMode, 0);
    CallGuest(ctx, SYM_Render_SetState, {kDepthFunc, kGreaterEqual});
    CallGuest(ctx, SYM_ShadowVolume_States, {});
}

}  // namespace

namespace sr {

void AddUnseen(uint32_t entry) { g_unseen.Add(entry); }
void AddHeld(uint32_t entry) { g_held.Add(entry); }
bool IsHeld(uint32_t object) { return g_held.Has(object); }
float HeldDepth() { return g_held_depth; }
bool HeldOnFoot() { return g_on_foot; }

}  // namespace sr

// Frame_Build before it queues the frame's draws, the render thread idle
void FirstPersonFrame(PPCContext&, uint8_t*) {
    g_unseen.count = 0;
    g_held.count = 0;
    g_on_foot = !sr::ByHead();
    // his arms go into the water, and in a car they come off the wheel to shoot
    float own = g_on_foot ? sr::Swimming() : 1 - std::min(sr::CarGunUp() * 2, 1.0f);
    g_held_depth = std::lerp(kFlatten, 1.0f, own);
    sr::g_gun_pump.object = 0;
}

// a light about to draw its volumes, r28 its index and r25 the light
void OwnShadows(PPCContext& ctx, uint8_t*) {
    uint32_t light = uint32_t(ctx.r[28]);
    uint32_t light_at = uint32_t(ctx.r[25]);
    g_own_drawn = false;
    if (!g_unseen.count || !g_held.count) return;
    EachEntry(g_unseen, [&](uint32_t entry, uint32_t i) {
        if (!(R32(entry + kCasts) >> light & 1) || (R8(entry + kReflected) & kNoVolume)) return;
        CallDrawn(ctx, entry, kDrawVolume, SYM_ShadowVolumes + i * kCasterVolumes + light * kVolumeSize, light_at);
        g_own_drawn = true;
    });
    if (g_own_drawn) Uncover(ctx);
}

PPC_EXTERN_FUNC(GUEST_ORIG(ShadowVolume_Setup));
PPC_EXTERN_FUNC(GUEST_ORIG(ShadowVolume_Draw));

// r3 what casts, r4 its volume. The game leaves a volume open where what casts it covers the hole, an unseen one
// can't and its outline shows as a shadow
PPC_FUNC(GUEST(ShadowVolume_Setup)) {
    uint32_t caster = uint32_t(ctx.r[3]);
    uint32_t volume = uint32_t(ctx.r[4]);
    GUEST_ORIG(ShadowVolume_Setup)(ctx, base);
    if (g_unseen.Has(caster)) W8(volume + kClosed, 1);
}

PPC_FUNC(GUEST(ShadowVolume_Draw)) {
    if (g_own_drawn && g_unseen.Has(uint32_t(ctx.r[3]))) return;
    GUEST_ORIG(ShadowVolume_Draw)(ctx, base);
}
