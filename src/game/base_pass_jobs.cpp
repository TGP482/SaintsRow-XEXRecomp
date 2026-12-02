// The base pass recorded as three jobs side by side: pool 0's two spare recorders (82185498, 8263D8D8), templated each
// frame but never taken, each record a third of the opaque list, run after the base pass's in list order.
// Ambient occlusion walks the list twice around its own pass and keeps the one job.
#include <algorithm>
#include <array>
#include <cstring>

#include "common/settings.h"
#include "core/log.h"
#include "game/render_state.h"

using namespace kernel;

namespace {

constexpr uint32_t kSpares = 2;
constexpr uint32_t kChunks = kSpares + 1;
constexpr uint32_t kFrames = 2;  // command buffer sets, RecordFrame picks one

// recorder, 0x1550 bytes apart (82196738)
constexpr uint32_t kRecorderSize = 0x1550;
constexpr uint32_t kRecorderHandle = 0x1534;
constexpr uint32_t kRecorderBuffer = 0x153C;
constexpr uint32_t kRecorderDrawn = 0x1544;
constexpr uint32_t kRecorderTaken = 0x1549;
constexpr uint32_t kBasePassPool = 1;

// command buffer header as 82196500 makes them, the light recorders' size
constexpr uint32_t kHeaderBytes = 0xB8;
constexpr uint32_t kHeaderType = 0x100009;
constexpr uint32_t kHeaderRefs = 0x4;
constexpr uint32_t kHeaderBaseFlush = 0x14;
constexpr uint32_t kHeaderMemory = 0x98;
constexpr uint32_t kHeaderSize = 0x9C;
constexpr uint32_t kBufferBytes = 0x160000;
constexpr uint32_t kHeaderFlags = 0x64800000;
constexpr uint32_t kMemoryFlags = 0x85800000;
constexpr uint32_t kDataFlags = 0x24800000;

// job descriptor (8212ACB8), 82636BB0 calls +8 with +0x14 and +0x18
constexpr uint32_t kJobSize = 0x30;
constexpr uint32_t kJobFunction = 0x8;
constexpr uint32_t kJobPass = 0x14;
constexpr uint32_t kJobChunk = 0x18;
constexpr uint32_t kJobKind = 0x1C;
constexpr uint32_t kRenderJob = 4;

struct Spare {
    uint32_t slot = 0;  // the handle Recording_Begin stores
    uint32_t buffers[kFrames] = {};
};

std::array<Spare, kSpares> g_spares;
uint32_t g_job = 0;
bool g_tried = false;
bool g_ready = false;
uint32_t g_chunks = 1;  // the frame's base pass jobs

thread_local uint32_t t_chunk = 0;
thread_local uint32_t t_first = 0;
thread_local uint32_t t_end = UINT32_MAX;

uint32_t Alloc(PPCContext& ctx, uint32_t size, uint32_t flags) {
    uint32_t at = uint32_t(CallGuest(ctx, SYM_Physical_Alloc, {size, flags}));
    if (at) std::memset(HostPtr(at), 0, size);
    return at;
}

}  // namespace

namespace sr {

uint32_t AllocData(PPCContext& ctx, uint32_t size) { return Alloc(ctx, size, kDataFlags); }

uint32_t MakeCommandBuffer(PPCContext& ctx) {
    uint32_t header = Alloc(ctx, kHeaderBytes, kHeaderFlags);
    uint32_t memory = uint32_t(CallGuest(ctx, SYM_Physical_Alloc, {kBufferBytes, kMemoryFlags}));
    if (!header || !memory) return 0;
    W32(header, kHeaderType);
    W32(header + kHeaderRefs, 1);
    W32(header + kHeaderBaseFlush, 0xFFFF0000);
    W32(header + kHeaderMemory, memory);
    W32(header + kHeaderSize, kBufferBytes);
    return header;
}

}  // namespace sr

namespace {

bool MakeAll(PPCContext& ctx) {
    g_job = Alloc(ctx, kJobSize, kDataFlags);
    if (!g_job) return false;
    for (Spare& s : g_spares) {
        s.slot = Alloc(ctx, 4, kDataFlags);
        if (!s.slot) return false;
        for (uint32_t& buffer : s.buffers) {
            buffer = sr::MakeCommandBuffer(ctx);
            if (!buffer) return false;
        }
    }
    return true;
}

uint32_t SpareRecorder(uint32_t chunk) { return SYM_SpareRecorders + (chunk - 1) * kRecorderSize; }

bool SplitsThisFrame(PPCContext& ctx) {
    if (!SYM_SpareRecorders) return false;  // the demo has no recorder pools
    if (!R32(SYM_OpaqueCount) || !R32(SYM_LightCount) || !R8(SYM_RenderJobs)) return false;
    if (sr::Get().ambient_occlusion != gpu::kAoOff) return false;
    if (!g_tried) {
        g_tried = true;
        g_ready = MakeAll(ctx);
        if (!g_ready) LOGE("base pass jobs: no room for the spare recorders' buffers, the base pass stays one job");
    }
    return g_ready;
}

void Queue(PPCContext& ctx, uint32_t queue, uint32_t pass, uint32_t chunk, uint32_t group) {
    CallGuest(ctx, SYM_Job_Init, {g_job});
    W32(g_job + kJobFunction, SYM_BasePass_Job);
    W32(g_job + kJobPass, pass);
    W32(g_job + kJobChunk, chunk);
    W32(g_job + kJobKind, kRenderJob);
    CallGuest(ctx, queue, {0, g_job, group});
}

}  // namespace

namespace sr {

bool BasePassTakes(uint32_t entry) { return entry >= t_first && entry < t_end; }
bool BasePassFirstJob() { return t_chunk == 0; }

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(BasePass_Queue));

// (pass) on the render thread, the frame's lists built
PPC_FUNC(GUEST(BasePass_Queue)) {
    g_chunks = 1;
    if (!SplitsThisFrame(ctx)) {
        GUEST_ORIG(BasePass_Queue)(ctx, base);
        return;
    }
    g_chunks = kChunks;
    uint32_t pass = uint32_t(ctx.r[3]) & 0xFF;
    uint32_t group = uint32_t(CallGuest(ctx, SYM_Jobs_NewGroup, {}));
    W32(SYM_BasePassGroup, group);
    W32(SYM_BasePassDrawn, 0);
    // the job descriptor is copied as it is queued; QueueFirst holds one job at a time
    Queue(ctx, SYM_Jobs_QueueFirst, pass, 0, group);
    for (uint32_t k = 1; k < kChunks; k++) Queue(ctx, SYM_Jobs_Queue, pass, k, group);
}

// (job, pass, chunk)
PPC_FUNC(GUEST(BasePass_Job)) {
    uint32_t pass = uint32_t(ctx.r[4]);
    uint32_t chunk = uint32_t(ctx.r[5]);
    uint32_t chunks = g_chunks;
    uint32_t slot = chunk ? g_spares[chunk - 1].slot : SYM_BasePassSlot;
    if (chunks > 1) {
        uint32_t entries = uint32_t(std::max(int32_t(R32(SYM_OpaqueCount)), 0));
        t_chunk = chunk;
        t_first = entries * chunk / chunks;
        t_end = entries * (chunk + 1) / chunks;
    }

    CallGuest(ctx, SYM_Recording_Begin, {slot, 1});
    uint32_t drawn = uint32_t(CallGuest(ctx, SYM_BasePass_Draw, {pass != 0}));
    if (chunks > 1) {
        AtomicAdd32(SYM_BasePassDrawn, int32_t(drawn));
    } else {
        W32(SYM_BasePassDrawn, drawn);
    }
    uint32_t recorder = uint32_t(CallGuest(ctx, SYM_Recorder_Find, {R32(slot)}));
    W32(recorder + kRecorderDrawn, R32(recorder + kRecorderDrawn) + drawn);
    CallGuest(ctx, SYM_Recording_End, {slot});

    t_chunk = 0;
    t_first = 0;
    t_end = UINT32_MAX;
}

PPC_EXTERN_FUNC(GUEST_ORIG(Stencil_Clear));

// BasePass_Draw and PrePass_Draw clear the stencil as they start; later chunks keep what earlier ones wrote
PPC_FUNC(GUEST(Stencil_Clear)) {
    if (t_chunk == 0 && !sr::PrePassLaterChunk()) GUEST_ORIG(Stencil_Clear)(ctx, base);
}

PPC_EXTERN_FUNC(GUEST_ORIG(Recorder_Take));

// (pool) a chunk's job takes its own spare recorder where the base pass takes pool 1's one
PPC_FUNC(GUEST(Recorder_Take)) {
    if (sr::PrePassTake(ctx)) return;
    if (uint32_t(ctx.r[3]) != kBasePassPool || t_chunk == 0) {
        GUEST_ORIG(Recorder_Take)(ctx, base);
        return;
    }
    const Spare& s = g_spares[t_chunk - 1];
    uint32_t recorder = SpareRecorder(t_chunk);
    W8(recorder + kRecorderTaken, 1);
    if (!R32(recorder + kRecorderBuffer)) W32(recorder + kRecorderBuffer, s.buffers[R32(SYM_RecordFrame) % kFrames]);
    uint32_t handle = R32(recorder + kRecorderHandle);
    CallGuest(ctx, SYM_Recorder_Select, {handle});
    ctx.r[3] = handle;
}

// the render thread ran the base pass's command buffer; the spares' follow in list order
void BasePassRunRest(PPCContext& ctx, uint8_t*) {
    if (g_chunks == 1) return;
    for (const Spare& s : g_spares) CallGuest(ctx, SYM_Recorder_Run, {R32(s.slot)});
}
