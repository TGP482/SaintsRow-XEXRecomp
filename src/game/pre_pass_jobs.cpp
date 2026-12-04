// The depth pre pass (82190AD0) as jobs side by side: the render thread draws the opaque list's first part itself
// while idle workers each record a later part on recorders of their own, which run after it in list order.
// The game's six recorders are all taken by then, so three more are made as 82185498 makes its own (a recorder, a
// screen copy, a view and a command buffer device in its slot) and reset each frame as 82188FB8 resets them. Each
// chunk records with the render thread's targets, viewport and scissor as the pre pass found them.
#include <array>
#include <cstring>

#include "core/log.h"
#include "cpu/dispatch.h"
#include "game/render_state.h"

using namespace kernel;

namespace {

constexpr uint32_t kChunks = 4;
constexpr uint32_t kExtras = kChunks - 1;
// the render thread draws this share itself, the workers split the rest; at a quarter it waited on them
constexpr uint32_t kMainShare = 2;
constexpr uint32_t kShares = 4;
constexpr uint32_t kFrames = 2;  // command buffer sets, RecordFrame picks one
constexpr uint32_t kHandleBase = 0x10000000;  // pool bits 0, which Recorder_Find never answers
constexpr uint32_t kRecordingPool = 1;  // Recording_Begin's pool with its flag set

// the thread block r13 points at: what the thread draws with
constexpr uint32_t kThreadDevice = 0x1E08;
constexpr uint32_t kThreadState = 0x1E0C;  // the recorder whose state cache it uses
constexpr uint32_t kThreadSlot = 0x1E10;
constexpr uint32_t kThreadView = 0x1E24;
constexpr uint32_t kThreadScreen = 0x1E28;

// recorder (82196738), its state cache the thread's
constexpr uint32_t kRecorderSize = 0x1550;
constexpr uint32_t kRecorderTemplate = 0x1130;  // what 82193A20 copies from the render thread's each scene
constexpr uint32_t kTemplateBytes = 640;
constexpr uint32_t kStatePrePassMode = 0xF68;  // 8 while the pre pass draws (82192940)
constexpr uint32_t kRecorderHandle = 0x1534;
constexpr uint32_t kRecorderBuffer = 0x153C;
constexpr uint32_t kRecorderTaken = 0x1549;

// screen copy (8263DC28), view (82630ED8) and device slot (82645EF0), as the game's arrays hold them
constexpr uint32_t kScreenBytes = 0xB0;
constexpr uint32_t kScreenSize = 0xC0;
constexpr uint32_t kViewSize = 0x1630;
constexpr uint32_t kSlotSize = 0xA0;
constexpr uint32_t kCommandBufferDevice = 2;  // Device_Create's kind

// device: owning thread, and SetViewport's, SetScissorRect's and SetScissorTest's fields
constexpr uint32_t kDeviceOwner = 0x2A08;
constexpr uint32_t kDeviceScissorTest = 0x2D50;
constexpr uint32_t kDeviceViewport = 0x3068;
constexpr uint32_t kViewportBytes = 24;
constexpr uint32_t kDeviceScissor = 0x3080;
constexpr uint32_t kScissorBytes = 16;

// job descriptor (8212ACB8), 82636BB0 calls +8 with +0x14 and +0x18
constexpr uint32_t kJobSize = 0x30;
constexpr uint32_t kJobFunction = 0x8;
constexpr uint32_t kJobChunk = 0x14;
constexpr uint32_t kJobKind = 0x1C;
constexpr uint32_t kRenderJob = 4;

struct Extra {
    uint32_t handle = 0;
    uint32_t holder = 0;  // the handle Recording_Begin stores
    uint32_t recorder = 0;
    uint32_t screen = 0;
    uint32_t view = 0;
    uint32_t slot = 0;  // the device at +0
    uint32_t buffers[kFrames] = {};
};

// the render thread's targets as the pre pass found them
struct Targets {
    uint32_t colour[4] = {};
    uint32_t depth = 0;
    uint32_t scissor_test = 0;
    uint32_t rects = 0;  // guest copy of the viewport, then the scissor
};

std::array<Extra, kExtras> g_extras;
Targets g_targets;
uint32_t g_job = 0;
uint32_t g_job_function = 0;
uint32_t g_mode = 0;
uint32_t g_entries = 0;
bool g_tried = false;
bool g_ready = false;

thread_local uint32_t t_chunk = 0;  // 0 on the render thread
thread_local uint32_t t_first = 0;
thread_local uint32_t t_end = UINT32_MAX;

uint32_t ThreadBlock(const PPCContext& ctx) { return R32(uint32_t(ctx.r[13])); }

// a chunk's first entry, and so the one past the chunk before
uint32_t ChunkStart(uint32_t chunk) {
    if (chunk == 0) return 0;
    uint32_t main_end = g_entries * kMainShare / kShares;
    return main_end + (g_entries - main_end) * (chunk - 1) / kExtras;
}

void Fill(uint32_t at, uint32_t words, uint32_t value) {
    for (uint32_t i = 0; i < words; i++) W32(at + i * 4, value);
}

// as 8263DC28 sets a screen copy from the render thread's
void ResetScreen(uint32_t screen) {
    uint32_t from = SYM_Screen + kScreenBytes;
    uint32_t w = R32(from + 8);
    uint32_t h = R32(from + 12);
    std::memset(HostPtr(screen), 0, kScreenBytes);
    const uint32_t fields[][2] = {{0, w}, {4, h}, {8, w}, {12, h}, {16, R32(from + 16)}, {24, w - 1}, {32, h - 1},
                                  {36, w}, {40, h}, {108, R32(SYM_FloatZero)}, {112, R32(SYM_FloatOne)}};
    for (const auto& f : fields) W32(screen + f[0], f[1]);
    W8(screen + 104, 1);
}

// as 82630ED8: the view's three matrices identity, its depth range and matrix stacks back to the start
void ResetView(uint32_t view) {
    constexpr uint32_t kMatrices[] = {0x50, 0x90, 0xD0};
    constexpr uint32_t kStacks[] = {0x1420, 0x155C, 0x15A0, 0x15E4};
    for (uint32_t m : kMatrices) {
        Fill(view + m, 16, 0);
        for (uint32_t i = 0; i < 4; i++) W32(view + m + i * 20, R32(SYM_FloatOne));
    }
    W32(view + 0x118, R32(SYM_DepthNear));
    W32(view + 0x11C, R32(SYM_DepthFar));
    for (uint32_t s : kStacks) W32(view + s, 0);
}

// as 82645EF0: what the slot last bound, forgotten
void ResetSlot(uint32_t slot) {
    constexpr uint32_t kCleared[] = {4, 8, 12, 24, 28, 40, 108, 112};
    for (uint32_t at : kCleared) W32(slot + at, 0);
    Fill(slot + 44, 16, UINT32_MAX);
    Fill(slot + 116, 3, R32(SYM_FloatZero));
    Fill(slot + 128, 5, R32(SYM_FloatOne));
}

// as 82196660 resets the game's recorders each frame
void Reset(PPCContext& ctx, const Extra& e) {
    CallGuest(ctx, SYM_Recorder_Init, {e.recorder});
    std::memcpy(HostPtr(e.recorder + kRecorderTemplate), HostPtr(SYM_MainRecorder + kRecorderTemplate),
                kTemplateBytes);
    ResetScreen(e.screen);
    ResetView(e.view);
    ResetSlot(e.slot);
}

void PrePassJob(PPCContext& ctx, uint8_t* base);

bool MakeExtra(PPCContext& ctx, uint32_t k, Extra& e) {
    e.handle = kHandleBase | k;
    e.holder = sr::AllocData(ctx, 4);
    e.recorder = sr::AllocData(ctx, kRecorderSize);
    e.screen = sr::AllocData(ctx, kScreenSize);
    e.view = sr::AllocData(ctx, kViewSize);
    e.slot = sr::AllocData(ctx, kSlotSize);
    if (!e.holder || !e.recorder || !e.screen || !e.view || !e.slot) return false;
    CallGuest(ctx, SYM_Device_Create, {0, kCommandBufferDevice, 0, 0, 0, e.slot});
    uint32_t device = R32(e.slot);
    if (!device) return false;
    W32(device + kDeviceOwner, 0);
    W32(e.recorder + kRecorderHandle, e.handle);
    for (uint32_t& buffer : e.buffers) {
        buffer = sr::MakeCommandBuffer(ctx);
        if (!buffer) return false;
    }
    Reset(ctx, e);
    return true;
}

bool MakeAll(PPCContext& ctx) {
    g_job = sr::AllocData(ctx, kJobSize);
    g_targets.rects = sr::AllocData(ctx, kViewportBytes + kScissorBytes);
    if (!g_job || !g_targets.rects) return false;
    g_job_function = dispatch::HostThunk(PrePassJob);
    for (uint32_t k = 0; k < kExtras; k++) {
        if (!MakeExtra(ctx, k, g_extras[k])) return false;
    }
    return true;
}

const Extra* ExtraOf(uint32_t handle) {
    uint32_t k = handle - kHandleBase;
    return k < kExtras && g_extras[k].handle == handle ? &g_extras[k] : nullptr;
}

// as Recorder_Select and 8263DCF0 put a recorder's state cache, screen copy, view and device on the thread
void Select(PPCContext& ctx, const Extra& e) {
    uint32_t thread = ThreadBlock(ctx);
    uint32_t device = R32(e.slot);
    W32(thread + kThreadState, e.recorder);
    W32(thread + kThreadScreen, e.screen);
    W32(thread + kThreadView, e.view);
    W32(thread + kThreadSlot, e.slot);
    W32(thread + kThreadDevice, device);
    W32(device + kDeviceOwner, uint32_t(CallGuest(ctx, SYM_Thread_Id, {})));
}

bool Splits(PPCContext& ctx) {
    if (!SYM_Device_Create) return false;  // the demo has no recorder pools
    if (R8(SYM_OpaqueQueries) || int32_t(R32(SYM_OpaqueCount)) <= 0) return false;
    if (R8(R32(ThreadBlock(ctx) + kThreadDevice) + XDK_Device_TilingFlags) & XDK_Device_TilingOn) return false;
    if (!g_tried) {
        g_tried = true;
        g_ready = MakeAll(ctx);
        if (!g_ready) LOGE("pre pass jobs: no room for their recorders, the pre pass stays on the render thread");
    }
    return g_ready;
}

// the render thread's pre pass mode, targets and state template, which every chunk records with
void TakeMain(PPCContext& ctx) {
    uint32_t thread = ThreadBlock(ctx);
    uint32_t state = R32(thread + kThreadState);
    uint32_t device = R32(thread + kThreadDevice);
    g_mode = R32(state + kStatePrePassMode);
    for (const Extra& e : g_extras) {
        std::memcpy(HostPtr(e.recorder + kRecorderTemplate), HostPtr(state + kRecorderTemplate), kTemplateBytes);
    }
    for (uint32_t i = 0; i < 4; i++) g_targets.colour[i] = R32(device + XDK_Device_RenderTargets + i * 4);
    g_targets.depth = R32(device + XDK_Device_DepthStencil);
    g_targets.scissor_test = R32(device + kDeviceScissorTest);
    std::memcpy(HostPtr(g_targets.rects), HostPtr(device + kDeviceViewport), kViewportBytes);
    std::memcpy(HostPtr(g_targets.rects + kViewportBytes), HostPtr(device + kDeviceScissor), kScissorBytes);
}

// after Recording_Begin set the scene's targets, the ones the pre pass found
void ApplyMain(PPCContext& ctx, uint32_t device) {
    for (uint32_t i = 0; i < 4; i++) CallGuest(ctx, SYM_D3DDevice_SetRenderTarget, {device, i, g_targets.colour[i]});
    CallGuest(ctx, SYM_D3DDevice_SetDepthStencilSurface, {device, g_targets.depth});
    CallGuest(ctx, SYM_D3DDevice_SetViewport, {device, g_targets.rects});
    CallGuest(ctx, SYM_D3DDevice_SetScissorTest, {device, g_targets.scissor_test});
    CallGuest(ctx, SYM_D3DDevice_SetScissorRect, {device, g_targets.rects + kViewportBytes});
}

void Queue(PPCContext& ctx, uint32_t chunk, uint32_t group) {
    CallGuest(ctx, SYM_Job_Init, {g_job});
    W32(g_job + kJobFunction, g_job_function);
    W32(g_job + kJobChunk, chunk);
    W32(g_job + kJobKind, kRenderJob);
    CallGuest(ctx, SYM_Jobs_Queue, {0, g_job, group});
}

// (job, chunk) on a worker: the chunk recorded into its own recorder's command buffer
void PrePassJob(PPCContext& ctx, uint8_t*) {
    uint32_t chunk = uint32_t(ctx.r[4]);
    const Extra& e = g_extras[chunk - 1];
    t_chunk = chunk;
    t_first = ChunkStart(chunk);
    t_end = ChunkStart(chunk + 1);
    CallGuest(ctx, SYM_Recording_Begin, {e.holder, 1});
    ApplyMain(ctx, R32(ThreadBlock(ctx) + kThreadDevice));
    W32(e.recorder + kStatePrePassMode, g_mode);
    CallGuest(ctx, SYM_PrePass_Draw, {});
    CallGuest(ctx, SYM_Recording_End, {e.holder});
    t_chunk = 0;
    t_first = 0;
    t_end = UINT32_MAX;
}

}  // namespace

namespace sr {

bool PrePassLaterChunk() { return t_chunk != 0; }

// Recorder_Take on a chunk's job: its own recorder, with this frame's command buffer
bool PrePassTake(PPCContext& ctx) {
    if (t_chunk == 0 || uint32_t(ctx.r[3]) != kRecordingPool) return false;
    const Extra& e = g_extras[t_chunk - 1];
    W8(e.recorder + kRecorderTaken, 1);
    uint32_t buffer = e.buffers[R32(SYM_RecordFrame) % kFrames];
    if (!R32(e.recorder + kRecorderBuffer)) W32(e.recorder + kRecorderBuffer, buffer);
    Select(ctx, e);
    ctx.r[3] = e.handle;
    return true;
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(PrePass_Draw));

// on the render thread: the first chunk drawn in place, the later ones recorded on workers, then run in order
PPC_FUNC(GUEST(PrePass_Draw)) {
    if (t_chunk != 0 || !Splits(ctx)) {
        GUEST_ORIG(PrePass_Draw)(ctx, base);
        return;
    }
    g_entries = R32(SYM_OpaqueCount);
    TakeMain(ctx);
    uint32_t group = uint32_t(CallGuest(ctx, SYM_Jobs_NewGroup, {}));
    for (uint32_t k = 1; k < kChunks; k++) Queue(ctx, k, group);
    t_end = ChunkStart(1);
    GUEST_ORIG(PrePass_Draw)(ctx, base);
    t_end = UINT32_MAX;
    CallGuest(ctx, SYM_Jobs_Wait, {group, 0});
    for (const Extra& e : g_extras) CallGuest(ctx, SYM_Recorder_Run, {e.handle});
}

PPC_EXTERN_FUNC(GUEST_ORIG(Recorder_Find));

// (handle) the recorder
PPC_FUNC(GUEST(Recorder_Find)) {
    if (const Extra* e = ExtraOf(uint32_t(ctx.r[3]))) {
        ctx.r[3] = e->recorder;
        return;
    }
    GUEST_ORIG(Recorder_Find)(ctx, base);
}

PPC_EXTERN_FUNC(GUEST_ORIG(Recorder_Select));

// (handle) the thread records with the recorder
PPC_FUNC(GUEST(Recorder_Select)) {
    if (const Extra* e = ExtraOf(uint32_t(ctx.r[3]))) {
        Select(ctx, *e);
        return;
    }
    GUEST_ORIG(Recorder_Select)(ctx, base);
}

// the pre pass loop's head, r30 the entry: false skips it
bool PrePassEntry(PPCContext& ctx, uint8_t*) {
    uint32_t entry = uint32_t(ctx.r[30]);
    return entry >= t_first && entry < t_end;
}

// the render loop once it reset the game's recorders
void PrePassReset(PPCContext& ctx, uint8_t*) {
    if (!g_ready) return;
    for (const Extra& e : g_extras) Reset(ctx, e);
}
