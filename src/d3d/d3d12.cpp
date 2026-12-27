#include "gpu/backend.h"
#include "gpu/compiler.h"
#include "gpu/latency.h"
#include "gpu/ext.h"
#include "gpu/shaders.h"
#include "gpu/texturedumper.h"
#include "gpu/xenos_format.h"

#include <dxgi1_6.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "app/app.h"
#include "common/aspect.h"
#include "common/menu.h"
#include "common/settings.h"
#include "d3d/cas_shader.h"
#include "d3d/fsr.h"
#include "d3d/motion.h"
#include "d3d/occlusion.h"
#include "d3d/pass_hlsl.h"
#include "d3d/pipeline_list.h"
#include "d3d/renderer_common.h"
#include "d3d/shader_archive.h"
#include "d3d/smaa_shader.h"
#include "d3d/smaa_textures.h"
#include "backends/imgui_impl_dx12.h"
#include "backends/imgui_impl_win32.h"
#include "core/diag.h"
#include "core/log.h"
#include "imgui.h"
#include "kernel/memory.h"

namespace gpu {
namespace {

// a translation of the title's microcode for one set of options
struct Variant {
    ShaderInfo info;
    std::vector<uint8_t> dxil;
    uint64_t key = 0;  // of the DXIL, so a cached pipeline of other DXIL never matches
    const Shader* source = nullptr;
    ShaderOptions opt;
    std::atomic<bool> building{false};  // compiling on a build thread; dxil and key are read once it is done
    Wanted wanted{0};
};

// the variants this renderer built for a shader
struct DxilShader final : ShaderHost {
    FirstFetch first_fetch;  // pixel: what an alpha tested draw's test reads in RTAO's scene
    std::unordered_map<uint64_t, std::unique_ptr<Variant>> variants;
};

DxilShader& Host(const Shader* s) { return static_cast<DxilShader&>(*s->host[size_t(ShaderTarget::Dxil)]); }

using Microsoft::WRL::ComPtr;

const wchar_t* Profile(ShaderStage stage) { return stage == ShaderStage::Vertex ? L"vs_6_0" : L"ps_6_0"; }

uint64_t VariantKey(uint64_t shader, const ShaderOptions& opt) { return Hash64(&opt, sizeof(opt), shader); }

// variants a recorded pipeline translated, so a draw's first use of one skips the translation
struct Translated {
    ShaderInfo info;
    HlslKey hlsl;
};
std::mutex g_translated_lock;
std::unordered_map<uint64_t, Translated> g_translated;

// a recorded pipeline's translation and DXIL; false when it has none
bool FindTranslated(uint64_t key, ShaderInfo& info, std::vector<uint8_t>& dxil) {
    std::lock_guard lock(g_translated_lock);
    auto it = g_translated.find(key);
    if (it == g_translated.end() || !FindDxil(it->second.hlsl, dxil)) return false;
    info = it->second.info;
    return true;
}

void KeepTranslation(uint64_t key, const ShaderInfo& info, const HlslKey& hlsl) {
    std::lock_guard lock(g_translated_lock);
    g_translated.try_emplace(key, Translated{info, hlsl});
}

// what anti latency waits on: the frame fence
class FenceWaiter final : public latency::FrameFence {
public:
    explicit FenceWaiter(ComPtr<ID3D12Fence> fence)
        : fence_(std::move(fence)), event_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}
    ~FenceWaiter() override { CloseHandle(event_); }
    void Wait(uint64_t value) override {
        if (fence_->GetCompletedValue() < value && SUCCEEDED(fence_->SetEventOnCompletion(value, event_))) {
            WaitForSingleObject(event_, INFINITE);
        }
    }

private:
    ComPtr<ID3D12Fence> fence_;
    HANDLE event_;
};

constexpr int kFrames = 3;  // frames in flight, one more queued than the GPU runs
// upload memory a frame starts with, each later chunk doubles
constexpr uint64_t kDrawUploads = 16ull << 20;   // a draw's indices, vertices and constants, at most
constexpr uint64_t kDrawConsts = 64ull << 10;    // the constants and padding of those, at most
constexpr uint64_t kUploadChunk = kDrawUploads;  // the render thread's, which any draw fits once a wait empties it
constexpr uint64_t kLaneChunk = 4ull << 20;      // each batch lane's
constexpr uint64_t kTexelChunk = 8ull << 20;     // texture data
constexpr uint64_t kGrownChunk = 64ull << 20;    // chunks stop doubling here
constexpr uint32_t kViewsPerFrame = 1u << 18;
constexpr uint32_t kLanes = 8;  // the render thread's and seven that record batches of draws (DrawBatch)
// the render thread's lane takes half of a frame's descriptors, the batch lanes share the rest
constexpr uint32_t kRenderLaneViews = kViewsPerFrame / 2;
constexpr uint32_t kBatchLaneViews = (kViewsPerFrame - kRenderLaneViews) / (kLanes - 1);
constexpr size_t kLaneDraws = 64;  // fewest draws a lane takes; smaller batches stay on the render thread
constexpr uint32_t kSamplerCount = kSamplerHeapSlots;
constexpr uint32_t kSamplerHeaps = 8;  // a full heap is used again once the GPU is past its draws
constexpr uint32_t kRtvCount = 1024;
constexpr uint32_t kDsvCount = 256;
constexpr uint32_t kQueryCount = kQuerySlots;
constexpr uint32_t kVsTextures = 16;
constexpr uint32_t kPsTextures = 32;
constexpr uint32_t kTextureViews = 16384;  // made views kept for copying, started over when full
constexpr uint32_t kConstBytes = 256 * 16;
constexpr uint32_t kCbAlign = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
constexpr uint32_t kEdramTiles = 2048;
constexpr uint32_t kTileRows = 16;  // samples per EDRAM tile column
constexpr DXGI_FORMAT kSwapFormat = DXGI_FORMAT_B8G8R8A8_UNORM;
// HDR10 output: back buffers in PQ over BT.2020, the frame and the panel drawn into their own targets first; SDR white
// and peak in nits when Windows can't tell
constexpr DXGI_FORMAT kHdr10Format = DXGI_FORMAT_R10G10B10A2_UNORM;
constexpr DXGI_FORMAT kOutFrameFormat = DXGI_FORMAT_R16G16B16A16_UNORM;  // the frame before PQ
constexpr int kOutFrame = 0;
constexpr int kOutPanel = 1;
constexpr int kOutTargets = 2;
constexpr uint32_t kNullRtv = kRtvCount + kFrames;  // a target slot between bound ones, written nowhere
constexpr DXGI_FORMAT kNullRtvFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr uint32_t kOutRtv = kNullRtv + 1;  // the HDR10 output's frame and panel targets
constexpr int kSmaaTargets = 3;
constexpr uint32_t kSmaaRtv = kOutRtv + kOutTargets;  // SMAA's edges, blend weights and blended frame
// SMAA's own targets: edges, then blend weights, then the blended frame in the frame's format
constexpr DXGI_FORMAT kSmaaEdgeFormat = DXGI_FORMAT_R8G8_UNORM;
constexpr DXGI_FORMAT kSmaaWeightFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr int kAoTargets = 2;
constexpr uint32_t kAoRtv = kSmaaRtv + kSmaaTargets;  // ambient occlusion's raw pass and first blur
constexpr DXGI_FORMAT kAoFormat = DXGI_FORMAT_R16G16_FLOAT;
constexpr uint32_t kCloudRtv = kAoRtv + kAoTargets;  // the volumetric clouds' march at half size, then their sky mask
constexpr DXGI_FORMAT kCloudFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr DXGI_FORMAT kSkyMaskFormat = DXGI_FORMAT_R8_UNORM;
constexpr uint32_t kShadowMaskRtv = kCloudRtv + 2;  // the stencil volumes' mask and its casters' distance
constexpr uint32_t kMotionRtv = kShadowMaskRtv + 1;  // motion vectors as the draws wrote them, then completed
constexpr DXGI_FORMAT kMotionFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;  // z marks dither for TAA
constexpr uint32_t kTaaRtv = kMotionRtv + 2;  // TAA's two histories, this frame's and the last
constexpr uint32_t kHudlessRtv = kTaaRtv + 2;  // frame generation's two back buffers without the HUD
constexpr uint32_t kMotionDepthRtv = kHudlessRtv + 2;  // frame generation's depth: a multisampled scene's sample 0
constexpr uint32_t kBlurRtv = kMotionDepthRtv + 1;  // MOTION BLUR's frame before it goes back
constexpr uint32_t kBloomRtv = kBlurRtv + 1;  // HDR RENDERING's lit scene, then its glow at a quarter size twice
constexpr DXGI_FORMAT kBloomFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr DXGI_FORMAT kTaaFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr uint64_t kSceneTarget = 1ull << 62;  // targets_ key bit of a target at the scene's scale, before FSR
constexpr uint64_t kHdrTarget = 1ull << 61;  // with it, a scene target in kBloomFormat for HDR RENDERING
constexpr DXGI_FORMAT kUpscaledFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr uint32_t kStencilDsv = kDsvCount;  // past the targets' views: a read only view of a depth target
constexpr uint32_t kRayCounter = 8;  // bytes of a draw's stream output counter
constexpr DXGI_FORMAT kGammaLutFormat = DXGI_FORMAT_R16G16B16A16_UNORM;
constexpr int kResolveConsts = 20;  // kResolveHlsl's cbuffer, zero past what a caller sets

enum : uint32_t {
    kRootVsConsts,
    kRootPsConsts,
    kRootFlow,
    kRootDraw,
    kRootFetch,
    kRootPrevConsts,  // a motion draw's vertex constants last frame
    kRootMotion,
    kRootVsViews,
    kRootPsViews,
    kRootVsSamplers,
    kRootPsSamplers,
    kRootSamplerHeap,  // the whole sampler heap, for translated shaders
    kRootHeap,         // the whole view heap, for RTAO's alpha tests; only with ray tracing
    kRootCount,
};

uint32_t Bits(uint32_t v, uint32_t at, uint32_t n) { return v >> at & ((1u << n) - 1); }
int32_t SignedBits(uint32_t v, uint32_t at, uint32_t n) { return int32_t(Bits(v, at, n) << (32 - n)) >> (32 - n); }

uint32_t Be32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return __builtin_bswap32(v);
}

// GPU addresses are physical, read through the 4 KB page window
const uint8_t* Guest(uint32_t address) { return mem::Base() + mem::VirtualFromPhysical(address); }

D3D12_RESOURCE_DESC BufferDesc(uint64_t bytes) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = bytes;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return d;
}

D3D12_RESOURCE_DESC TextureDesc(DXGI_FORMAT fmt, uint32_t w, uint32_t h, uint32_t depth = 1, uint32_t mips = 1,
                                bool volume = false) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = volume ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = std::max(w, 1u);
    d.Height = std::max(h, 1u);
    d.DepthOrArraySize = UINT16(std::max(depth, 1u));
    d.MipLevels = UINT16(std::max(mips, 1u));
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    return d;
}

// render target formats (RB_COLOR_INFO), held in the closest host format with at least their range
DXGI_FORMAT ColorFormat(uint32_t f) {
    switch (f) {
        case 0: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case 1: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case 2:
        case 10: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case 4:
        case 6: return DXGI_FORMAT_R16G16_FLOAT;
        case 14: return DXGI_FORMAT_R32_FLOAT;
        case 15: return DXGI_FORMAT_R32G32_FLOAT;
        default: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    }
}
DXGI_FORMAT ColorResourceFormat(uint32_t f) { return f <= 1 ? DXGI_FORMAT_R8G8B8A8_TYPELESS : ColorFormat(f); }
DXGI_FORMAT ColorReadFormat(uint32_t f) { return f <= 1 ? DXGI_FORMAT_R8G8B8A8_UNORM : ColorFormat(f); }
bool WideColor(uint32_t f) { return f == 5 || f == 7 || f == 15; }

// D3D12 compare functions are the console's plus one; depth is stored reversed
D3D12_COMPARISON_FUNC Compare(uint32_t f) { return D3D12_COMPARISON_FUNC(f + 1); }
D3D12_COMPARISON_FUNC ReversedCompare(uint32_t f) {
    static const uint8_t kSwap[8] = {0, 4, 2, 6, 1, 5, 3, 7};
    return Compare(kSwap[f & 7]);
}

D3D12_BLEND BlendFactor(uint32_t f, bool alpha) {
    switch (f) {
        case 0: return D3D12_BLEND_ZERO;
        case 1: return D3D12_BLEND_ONE;
        case 4: return alpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_SRC_COLOR;
        case 5: return alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_INV_SRC_COLOR;
        case 6: return D3D12_BLEND_SRC_ALPHA;
        case 7: return D3D12_BLEND_INV_SRC_ALPHA;
        case 8: return alpha ? D3D12_BLEND_DEST_ALPHA : D3D12_BLEND_DEST_COLOR;
        case 9: return alpha ? D3D12_BLEND_INV_DEST_ALPHA : D3D12_BLEND_INV_DEST_COLOR;
        case 10: return D3D12_BLEND_DEST_ALPHA;
        case 11: return D3D12_BLEND_INV_DEST_ALPHA;
        case 12:
        case 14: return D3D12_BLEND_BLEND_FACTOR;
        case 13:
        case 15: return D3D12_BLEND_INV_BLEND_FACTOR;
        case 16: return D3D12_BLEND_SRC_ALPHA_SAT;
        default: return D3D12_BLEND_ONE;
    }
}

D3D12_BLEND_OP BlendOp(uint32_t f) {
    switch (f) {
        case 1: return D3D12_BLEND_OP_SUBTRACT;
        case 2: return D3D12_BLEND_OP_MIN;
        case 3: return D3D12_BLEND_OP_MAX;
        case 4: return D3D12_BLEND_OP_REV_SUBTRACT;
        default: return D3D12_BLEND_OP_ADD;
    }
}

D3D12_TEXTURE_ADDRESS_MODE AddressMode(uint32_t clamp) {
    switch (clamp) {
        case 0: return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        case 1: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
        case 3:
        case 5:
        case 7: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE;
        case 6: return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        default: return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    }
}

// a resource a texture view shows, read in the shader resource state
struct Shown {
    ID3D12Resource* res;
    D3D12_RESOURCE_STATES* state;
};

// what a texture fetch constant points at, uploaded once per change of its guest bytes
struct Texture {
    ComPtr<ID3D12Resource> res;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_DEST;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t levels = 1;
    uint64_t hash = 0;
    uint64_t checked = ~0ull;  // present it was last hashed in
    uint8_t flags = 0;         // Extension::Decoded's
    // the guest bytes it covers, hashed ahead for the present in hashed_for
    xenos::TextureFetch guest;
    std::vector<xenos::Level> guest_levels;
    uint64_t next_hash = 0;
    uint64_t hashed_for = ~0ull;
    std::atomic<uint32_t> next_state = 0;  // HashState of next_hash
    // checks the bytes held; once watched, the write counts of its pages then and the write count it last saw
    uint32_t stable = 0;
    bool watched = false;
    uint64_t write_sum = 0;
    uint64_t writes_seen = 0;
    // the key the texture pack and the dumps know the bytes by, the texturedumper::Generation it was taken at, and
    // the pack image drawn in place of the guest's
    uint64_t pack_key = 0;
    uint32_t pack_gen = 0;
    Texture* swap = nullptr;
};

// who hashes a texture ahead: a pool thread or, when it is wanted first, the render thread
enum HashState : uint32_t { kHashWaiting, kHashTaken, kHashDone };
void TakeHash(Texture& tex);

// a resolve's copy, read in place of the guest texture at its address
struct Resolved {
    ComPtr<ID3D12Resource> res;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t width = 0;  // title texels
    uint32_t height = 0;
    uint32_t view = 0;  // RTV slot
    float scale = 1;    // host texels per title texel
    uint32_t faces = 1;  // 6 for a cube, a slice each
    int32_t copied = -1;  // the guest format a D3DX copy wrote, which block compressed fetches may read
};

constexpr uint32_t kReadSlots = 4;  // copies of one texture on their way back: frames in flight plus one

// a texture the title's CPU reads: each resolve to it copied back and written to guest memory once the GPU finished
// it, as the console's resolve lands in RAM
struct CpuRead {
    uint32_t fetch[6] = {};  // from its lock, host order
    ComPtr<ID3D12Resource> buffer[kReadSlots];
    uint64_t fence[kReadSlots] = {};  // the submission each copy lands in, 0 once written
    uint32_t row_pitch[kReadSlots] = {};
    float scale[kReadSlots] = {};  // host texels per title texel in the copy
    uint32_t next = 0;
};

// everything a pipeline depends on beyond the root signature
struct PipelineKey {
    uint64_t vs = 0;
    uint64_t ps = 0;
    uint32_t rt_formats[4] = {};
    uint32_t ds_format = 0;
    uint32_t samples = 1;
    uint32_t blend[4] = {};
    uint32_t color_mask = 0;
    uint32_t color_control = 0;
    uint32_t depth_control = 0;
    uint32_t stencil = 0;  // read and write masks
    uint32_t su_mode = 0;
    float poly_offset[2] = {};
    uint32_t topology = 0;
    uint32_t strip_cut = 0;
    uint32_t stream_out = 0;  // RTAO's
    uint32_t motion = 0;      // kMotionTarget's format, 0 none
    uint32_t title_samples = 1;  // what samples came from, so a recorded list makes it at any MSAA
};

// cache/pipelines.bin: the header, then per pipeline its record, the shaders' DXIL and the driver's blob
constexpr uint32_t kPipelineCacheMagic = 0x33505358;
struct PipelineRecord {
    PipelineKey key;
    uint32_t vs_size = 0;
    uint32_t ps_size = 0;
    uint32_t blob_size = 0;
    uint32_t unused = 0;  // no padding: written as bytes
};

// a pipeline read from the cache, pointing into the file's bytes
struct CachedPipeline {
    PipelineKey key;
    D3D12_SHADER_BYTECODE vs{};
    D3D12_SHADER_BYTECODE ps{};
    D3D12_CACHED_PIPELINE_STATE blob{};
};

// a pipeline for a build thread to make, handed back with what it made
struct BuiltPipeline {
    PipelineKey key;
    D3D12_SHADER_BYTECODE vs{};
    D3D12_SHADER_BYTECODE ps{};
    ComPtr<ID3D12PipelineState> pso;
};

struct UploadChunk {
    ComPtr<ID3D12Resource> res;
    uint8_t* map = nullptr;
    uint64_t size = 0;
    uint64_t used = 0;
    uint32_t idle = 0;  // the ring's turns since a frame last reached it
};

// a chunk the ring stopped reaching stays this many turns: making one again zeroes it and maps it, milliseconds
constexpr uint32_t kChunkIdleTurns = 600;

struct UploadChunks {
    std::vector<UploadChunk> list;
    size_t at = 0;  // the chunk in use
};

struct Frame {
    ComPtr<ID3D12CommandAllocator> alloc;
    UploadChunks texels;  // apart from the lanes' rings, as a draw's vertex view covers one ring chunk
    uint64_t fence = 0;
    std::vector<ComPtr<ID3D12Resource>> garbage;
};

// a draw's render targets as OMSetRenderTargets takes them, 0 for none
struct TargetViews {
    SIZE_T rtv[kMotionTarget + 1] = {};
    SIZE_T dsv = 0;
};

struct Alloc {
    ID3D12Resource* res;
    uint64_t offset;
    uint8_t* cpu;
    D3D12_GPU_VIRTUAL_ADDRESS gpu;
};

UploadChunk MakeChunk(ID3D12Device* dev, uint64_t size) {
    UploadChunk c;
    c.size = size;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
    D3D12_RESOURCE_DESC bd = BufferDesc(size);
    dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                 IID_PPV_ARGS(&c.res));
    c.res->Map(0, nullptr, reinterpret_cast<void**>(&c.map));
    return c;
}

// where size bytes fit in the chunk in use, the next one or a new one
uint64_t Room(ID3D12Device* dev, UploadChunks& chunks, uint64_t size, uint64_t align, uint64_t least) {
    for (; chunks.at < chunks.list.size(); chunks.at++) {
        const UploadChunk& c = chunks.list[chunks.at];
        uint64_t o = (c.used + align - 1) & ~(align - 1);
        if (o + size <= c.size) return o;
    }
    uint64_t grown = chunks.list.empty() ? 0 : std::min(chunks.list.back().size * 2, kGrownChunk);
    chunks.list.push_back(MakeChunk(dev, std::max({size, least, grown})));
    return 0;
}

Alloc Take(UploadChunks& chunks, uint64_t offset, uint64_t size) {
    UploadChunk& c = chunks.list[chunks.at];
    c.used = offset + size;
    return {c.res.Get(), offset, c.map + offset, c.res->GetGPUVirtualAddress() + offset};
}

// once the frame's GPU work is done; chunks it did not reach last time go
void Recycle(UploadChunks& chunks) {
    if (chunks.list.empty()) return;
    for (size_t i = 0; i < chunks.list.size(); i++) {
        UploadChunk& c = chunks.list[i];
        c.idle = i <= chunks.at ? 0 : c.idle + 1;
        c.used = 0;
    }
    while (chunks.list.size() > chunks.at + 1 && chunks.list.back().idle > kChunkIdleTurns) chunks.list.pop_back();
    chunks.at = 0;
}

// the vertex bytes: a whole ring chunk, raw
D3D12_SHADER_RESOURCE_VIEW_DESC RawView(const UploadChunk& c) {
    D3D12_SHADER_RESOURCE_VIEW_DESC raw{};
    raw.Format = DXGI_FORMAT_R32_TYPELESS;
    raw.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    raw.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    raw.Buffer.NumElements = UINT(c.size / 4);
    raw.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    return raw;
}

// Fenced draws read guest memory the title leaves alone until a fence past them passes, so what a fenced draw
// uploaded is used again by later ones until a fence passes or the upload ring starts over (an epoch)
constexpr size_t kKeptUploads = 4096;  // a power of two

struct KeptVertices {
    const uint8_t* data = nullptr;
    uint64_t first = 0;
    uint64_t end = 0;
    uint64_t epoch = 0;
    uint64_t offset = 0;  // in the upload ring
    // a stream read at computed indices is copied to the end of its buffer, so draws starting further in share it
    const uint8_t* tail = nullptr;
    // a big one stays kept past passing fences while its watched pages go unwritten
    const ID3D12Resource* chunk = nullptr;
    uint64_t frame = 0;
    bool watched = false;
    uint32_t pa = 0;
    uint32_t bytes = 0;
    uint64_t write_sum = 0;
    uint64_t writes_seen = 0;
    uint32_t rewrites = 0;  // times in a row the title wrote it between draws: past kRewritesWatched no longer watched
};

constexpr uint64_t kWatchedStream = 256 << 10;
constexpr uint32_t kRewritesWatched = 4;

// nothing wrote the kept stream's pages since its copy
bool Unwritten(KeptVertices& k) {
    if (!k.watched) return false;
    uint64_t writes = mem::Writes();
    if (writes == k.writes_seen) return true;
    if (mem::WriteSum(k.pa, k.bytes) != k.write_sum) {
        k.watched = false;
        k.rewrites++;
        return false;
    }
    k.writes_seen = writes;
    return true;
}

// counts before protection, the copy after: a write landing between them is in the copy
void WatchKept(KeptVertices& k, const uint8_t* bytes, uint64_t size) {
    uint32_t va = uint32_t(bytes - mem::Base());
    if (!mem::InPhysical(va)) return;
    k.pa = va & (mem::kPhysicalSize - 1);
    k.bytes = uint32_t(size);
    k.writes_seen = mem::Writes();
    k.write_sum = mem::WriteSum(k.pa, k.bytes);
    k.watched = mem::Watch(k.pa, k.bytes);
}

struct KeptIndices {
    const uint8_t* data = nullptr;
    uint32_t count = 0;
    uint32_t format = 0;  // index32, then the endian from bit 1
    uint64_t epoch = 0;
    D3D12_GPU_VIRTUAL_ADDRESS gpu = 0;
    uint32_t min = 0;
    uint32_t max = 0;
};

size_t KeptSlot(const void* data, uint64_t a, uint64_t b) {
    uint64_t h = (uint64_t(reinterpret_cast<uintptr_t>(data)) + a * 31 + b) * 0x9E3779B97F4A7C15ull;
    return size_t(h >> 52) & (kKeptUploads - 1);
}

struct Query {
    uint64_t fence = 0;  // submission the result is resolved in, 0 while recording
    bool open = false;
    float scale = 1;  // host samples per title sample of its draws
};

uint64_t ResolvedKey(uint32_t base, uint64_t key) { return uint64_t(base) | key << 32; }

// XEX_PERF: what one second of frames cost, logged once a second
struct Perf {
    uint32_t frames = 0;
    uint32_t draws = 0;
    uint32_t clears = 0;
    uint32_t resolves = 0;
    uint32_t tex_uploads = 0;
    uint64_t tex_bytes = 0;
    uint64_t upload_bytes = 0;
    uint32_t shaders = 0;
    uint32_t pipelines = 0;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
};
Perf g_perf;

void LogPerf() {
    Perf& p = g_perf;
    p.frames++;
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - p.start).count();
    if (secs < 1) return;
    double n = p.frames;
    constexpr double kMb = 1048576.0;
    LOGR("perf: %.1f fps, %.2f ms/frame | per frame %.0f draws, %.1f resolves, %.1f clears, %.1f texture uploads "
         "%.2f MB, %.2f MB upload ring | %u shaders, %u pipelines made",
         n / secs, secs * 1000 / n, p.draws / n, p.resolves / n, p.clears / n, p.tex_uploads / n,
         p.tex_bytes / n / kMb, p.upload_bytes / n / kMb, p.shaders, p.pipelines);
    p = Perf{};
}

// BMP: BITMAPFILEHEADER then BITMAPINFOHEADER, 32 bit top down
constexpr uint32_t kBmpHeaderBytes = 54;
constexpr uint32_t kBmpInfoBytes = 40;

void WriteBmp(const std::filesystem::path& path, uint32_t w, uint32_t h, const std::vector<uint8_t>& bgra) {
    uint8_t hd[kBmpHeaderBytes] = {'B', 'M'};
    auto put = [&](int at, uint32_t v) { std::memcpy(hd + at, &v, 4); };
    put(2, kBmpHeaderBytes + uint32_t(bgra.size()));
    put(10, kBmpHeaderBytes);
    put(14, kBmpInfoBytes);
    put(18, w);
    put(22, uint32_t(-int32_t(h)));
    hd[26] = 1;   // planes
    hd[28] = 32;  // bits per pixel
    put(34, uint32_t(bgra.size()));
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(hd), kBmpHeaderBytes);
    f.write(reinterpret_cast<const char*>(bgra.data()), std::streamsize(bgra.size()));
}

// runs a job over an index range on the workers, with the caller (Run) or in the background (Start, then Wait).
// Start wakes a worker per index, up to their count; Wait runs what none took yet and waits only for those awake
class WorkPool {
public:
    WorkPool() {
        uint32_t workers = std::max(1u, std::thread::hardware_concurrency() / 2) - 1;
        for (uint32_t i = 0; i < workers; i++) threads_.emplace_back([this] { Work(); });
    }
    ~WorkPool() {
        {
            std::lock_guard lock(lock_);
            stop_ = true;
        }
        wake_.notify_all();
        for (std::thread& t : threads_) t.join();
    }

    void Run(size_t count, const std::function<void(size_t)>& job) {
        Start(count, job);
        Wait();
    }
    // job lives until Wait returns
    void Start(size_t count, const std::function<void(size_t)>& job) {
        Wait();
        if (!count) return;
        size_t wake = std::min(count, threads_.size());
        {
            std::lock_guard lock(lock_);
            job_ = &job;
            count_ = count;
            next_ = 0;
            tickets_ = wake;
            busy_ = wake;
        }
        for (size_t i = 0; i < wake; i++) wake_.notify_one();
    }
    void Wait() {
        if (job_) Take();
        std::unique_lock lock(lock_);
        busy_ -= tickets_;
        tickets_ = 0;
        done_.wait(lock, [&] { return busy_ == 0; });
        job_ = nullptr;
    }

private:
    void Take() {
        for (size_t i = next_++; i < count_; i = next_++) (*job_)(i);
    }

    void Work() {
        for (;;) {
            {
                std::unique_lock lock(lock_);
                wake_.wait(lock, [&] { return stop_ || tickets_ > 0; });
                if (stop_) return;
                tickets_--;
            }
            Take();
            std::lock_guard lock(lock_);
            if (--busy_ == 0) done_.notify_one();
        }
    }

    std::vector<std::thread> threads_;
    std::mutex lock_;
    std::condition_variable wake_;
    std::condition_variable done_;
    const std::function<void(size_t)>* job_ = nullptr;
    size_t count_ = 0;
    std::atomic<size_t> next_ = 0;
    size_t tickets_ = 0;  // wakes Start gave that no worker took yet
    size_t busy_ = 0;
    bool stop_ = false;
};

// a texture view as the draw needs it; Texture pointers live as long as the backend
struct ViewKey {
    const Texture* tex = nullptr;
    uint32_t dimension = 0;
    uint32_t mapping = 0;
    uint32_t fits = 0;
    uint32_t unused = 0;  // keeps the hashed bytes defined
    bool operator==(const ViewKey&) const = default;
};

struct ViewKeyHash {
    size_t operator()(const ViewKey& k) const { return size_t(Hash64(&k, sizeof(k))); }
};

struct FetchHash {
    size_t operator()(const std::array<uint32_t, 6>& f) const { return size_t(Hash64(f.data(), sizeof(f))); }
};

// dst = dst * src.a + src; the alpha the game's blends read stays
void OcclusionBlend(D3D12_RENDER_TARGET_BLEND_DESC& b) {
    b.BlendEnable = TRUE;
    b.SrcBlend = D3D12_BLEND_ONE;
    b.SrcBlendAlpha = D3D12_BLEND_ZERO;
    b.DestBlend = D3D12_BLEND_SRC_ALPHA;
    b.DestBlendAlpha = D3D12_BLEND_ONE;
    b.BlendOp = D3D12_BLEND_OP_ADD;
    b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
}

// a record: the clip position, then the interpolator an alpha test reads or nothing; a lone position leaves the
// stride's padding unnamed, as vkd3d-proton reads every entry's semantic and a null gap entry crashes it
D3D12_STREAM_OUTPUT_DESC RayOutput(uint32_t stream) {
    static const auto kDecls = [] {
        std::array<std::array<D3D12_SO_DECLARATION_ENTRY, 2>, 17> d{};
        for (uint32_t i = 0; i < d.size(); i++) {
            d[i][0] = {0, "SV_Position", 0, 0, 4, 0};
            if (i) d[i][1] = {0, "TEXCOORD", i - 1, 0, 4, 0};
        }
        return d;
    }();
    static const UINT kStrides[] = {kRayStride};
    uint32_t n = stream - kStreamPosition;
    UINT entries = n ? 2 : 1;
    return {kDecls[n].data(), entries, kStrides, 1, 0};
}

// a raw view of bytes of r from offset
D3D12_SHADER_RESOURCE_VIEW_DESC RawBufferView(uint64_t offset, uint64_t bytes) {
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = DXGI_FORMAT_R32_TYPELESS;
    v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Buffer.FirstElement = offset / 4;
    v.Buffer.NumElements = UINT(bytes / 4);
    v.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    return v;
}

class D3D12Backend final : public Backend, public Context {
public:
    ~D3D12Backend() override;
    bool Init(uint32_t width, uint32_t height) override;
    void Adopt(Shader& s, const std::string& hlsl) override;
    bool MakeListed(const PipelineKey& recorded, D3D12_SHADER_BYTECODE vs, D3D12_SHADER_BYTECODE ps);
    void Draw(const State& s, const DrawArgs& a) override;
    bool BatchesDraws() const override { return !ext_ && !cap_ && !open_queries_ && !ray_capture_; }
    void DrawBatch(size_t count, const DrawSource& get, const DrawFinish& finish) override;
    void Clear(const State& s, uint32_t flags, const float color[4], float z, uint32_t stencil,
               const Rect* rect) override;
    void Resolve(const State& s, const ResolveArgs& r) override;
    void Copy(const CopyArgs& c) override;
    void Present(const uint32_t front[6]) override;
    void SetGamma(const uint16_t* ramp) override;
    void BeginQuery(uint32_t query) override;
    void EndQuery(uint32_t query) override;
    bool QueryResult(uint32_t query, uint32_t& samples) override;
    bool Lost() override { return lost_.load(std::memory_order_relaxed); }

    // Context
    ID3D12Device* Device() override { return dev_.Get(); }
    ID3D12GraphicsCommandList* List() override { return L().cl.Get(); }
    void Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES& cur, D3D12_RESOURCE_STATES want) override;
    void Release(ComPtr<ID3D12Resource> r) override { CurrentFrame().garbage.push_back(std::move(r)); }
    D3D12_CPU_DESCRIPTOR_HANDLE View(const Target& t) override { return Rtv(t.view); }
    void Unbind() override;
    ID3D12Resource* Feedback(Target& t) override;
    void Blit(ID3D12Resource* src, DXGI_FORMAT fmt, const float uvrect[4], bool gamma, bool alpha, uint32_t taps,
              float mul, DXGI_FORMAT rtv) override;
    void Pass(const char* hlsl, const char* entry, DXGI_FORMAT rtv, D3D12_CPU_DESCRIPTOR_HANDLE rh, uint32_t w,
              uint32_t h, ID3D12Resource* const src[3], const DXGI_FORMAT fmt[3], const float p[8],
              float blend) override;
    void Capture(Target& t, const char* tag, float mul) override;
    float Scale() const override { return scale_; }
    void GuestSize(uint32_t& w, uint32_t& h) const override {
        w = guest_w_;
        h = guest_h_;
    }
    uint64_t Presents() const override { return presents_; }

private:
    bool CreateDevice();
    bool CreateSwapChain();
    void CreateHeaps();
    bool CreateRootSignature();
    void CreateFrames();
    void LoadPipelineCache();
    void StorePipeline(const PipelineKey& k, D3D12_SHADER_BYTECODE vs, D3D12_SHADER_BYTECODE ps,
                       ID3D12PipelineState* pso);

    Frame& CurrentFrame() { return frames_[frame_ % kFrames]; }
    void Begin();
    void Submit(bool wait);
    void WaitFence(uint64_t value);
    uint64_t RingRoom(uint64_t size, uint64_t align);
    Alloc Upload(uint64_t size, uint64_t align);
    Alloc UploadTexels(uint64_t size);
    D3D12_GPU_VIRTUAL_ADDRESS UploadConstants(const void* data, uint32_t size);
    D3D12_GPU_VIRTUAL_ADDRESS HeldConstants(uint32_t root, const void* data, uint32_t size);
    uint32_t AllocViews(uint32_t n);
    D3D12_CPU_DESCRIPTOR_HANDLE ViewCpu(uint32_t i) const;
    D3D12_GPU_DESCRIPTOR_HANDLE ViewGuest(uint32_t i) const;
    D3D12_CPU_DESCRIPTOR_HANDLE Rtv(uint32_t i) const;
    D3D12_CPU_DESCRIPTOR_HANDLE CopyView(uint32_t i) const;
    D3D12_CPU_DESCRIPTOR_HANDLE TextureView(uint32_t i) const;
    D3D12_CPU_DESCRIPTOR_HANDLE Dsv(uint32_t i) const;

    // targets
    uint32_t TargetHeight(const State& s) const;
    Target* EnsureTarget(const Surface& sf, bool depth, uint32_t width, uint32_t height);
    void DropTargets();
    Target* ColorTarget(const State& s, uint32_t i, uint32_t height);
    Target* DepthTarget(const State& s, uint32_t height);
    uint32_t SpanTiles(const Target& t) const;
    void ClearTarget(Target& t, uint32_t flags, const float color[4], float z, uint8_t stencil, const D3D12_RECT* rects,
                     uint32_t count);
    void ClearSpan(const Target& cleared, uint32_t flags, const float color[4], float z, uint8_t stencil);
    void ApplySpanClear(Target& t);

    // shaders and pipelines
    Variant* EnsureVariant(Shader* s, const ShaderOptions& opt);
    Variant* FindVariant(Shader* s, const ShaderOptions& opt);
    ID3D12PipelineState* EnsurePipeline(const PipelineKey& k, const Variant& vs, const Variant* ps);
    ID3D12PipelineState* FindPipeline(const PipelineKey& k, const Variant& vs, const Variant* ps);
    ComPtr<ID3D12PipelineState> MakePipeline(const BuiltPipeline& b) const;
    void BuildPipeline(BuiltPipeline b);
    void TakeBuilt();
    bool Async() const { return app::Get().async_shaders && !cap_; }
    void FillPipelineDesc(const PipelineKey& k, D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) const;
    ID3D12PipelineState* EnsureResolvePipeline(DXGI_FORMAT rtv, bool ms, bool filter = false);
    uint32_t Samples(uint32_t want);
    uint32_t HostSamples(uint32_t title) const { return title > 1 ? msaa_ : title; }

    // textures
    Resolved* FindResolved(const xenos::TextureFetch& t, const TextureBinding& b, ShaderStage stage, uint32_t slot);
    void TexFlags(const State& s, const ShaderInfo& info, ShaderStage stage, uint8_t flags[32]);
    void ShadowFlags(const State& s, const ShaderInfo& info, uint8_t flags[32]);
    void TakeCascades(const SunCascades& c);
    void CascadeViews(uint32_t table);
    Shown FillTextureView(const TextureBinding& b, const uint32_t fetch[6], D3D12_CPU_DESCRIPTOR_HANDLE at,
                          ShaderStage stage, uint32_t slot);
    uint32_t MakeTextureView(const ViewKey& key, const D3D12_SHADER_RESOURCE_VIEW_DESC& v);
    Texture* EnsureTexture(const xenos::TextureFetch& t);
    ComPtr<ID3D12Resource> PlaceTexture(const D3D12_RESOURCE_DESC& d, D3D12_RESOURCE_STATES state);
    Texture* FrameTexture(const uint32_t fetch[6], const xenos::TextureFetch& t);
    void HashAhead();
    uint64_t NextHash(Texture& tex);
    void CheckBytes(Texture& tex, const xenos::TextureFetch& t, const std::vector<xenos::Level>& levels);
    void UploadTexture(Texture& tex, const xenos::TextureFetch& t);
    void UploadRows(ID3D12Resource* res, uint32_t sub, const std::vector<uint8_t>& rows, uint32_t pitch);
    void LatchPackKey(Texture& tex, const xenos::TextureFetch& t);
    void LatchPackImage(Texture& tex);
    void CreatePackTexture(Texture& r, const texturedumper::Image& img);
    void ReleasePackTextures();
    D3D12_SAMPLER_DESC SamplerDesc(const TextureBinding& b, const uint32_t fetch[6]) const;
    void NextSamplerHeap();
    uint32_t SamplerRun(const D3D12_SAMPLER_DESC* descs, uint32_t n);
    D3D12_GPU_DESCRIPTOR_HANDLE SamplerTable(uint32_t first) const;
    D3D12_GPU_DESCRIPTOR_HANDLE LinearSamplers();
    uint32_t BindTextures(const State& s, const ShaderInfo& info, ShaderStage stage, uint32_t first, uint32_t slots,
                          uint32_t* samplers, bool& made);
    void NullViews(uint32_t first, uint32_t count);
    void BindViews(const State& s, const ShaderInfo& vs, const ShaderInfo& ps);

    // draws
    struct Bound {
        uint32_t w = 0;  // title pixels
        uint32_t h = 0;
        float scale = 1;
        Target* rt = nullptr;  // the first colour target
        Target* ds = nullptr;
        bool motion = false;  // the motion target bound at kMotionTarget
    };
    bool BindTargets(const State& s, const ShaderInfo& ps, PipelineKey& k, Bound& b, bool motion = false);
    void FillDrawConstants(const State& s, const Bound& b, DrawConstants& c) const;
    Rect GuestScissor(const State& s, uint32_t w, uint32_t h) const;
    D3D12_RECT HostRect(const Rect& r, float scale) const;
    bool UploadIndices(const DrawArgs& a, D3D12_PRIMITIVE_TOPOLOGY& topo, uint32_t& count, uint32_t& min,
                       uint32_t& max);
    bool UploadDirectIndices(const DrawArgs& a, uint32_t& min, uint32_t& max);
    D3D12_GPU_VIRTUAL_ADDRESS UploadStreams(const DrawArgs& a, const ShaderInfo& vs, uint32_t min, uint32_t max);
    void BindConstants(const State& s, D3D12_GPU_VIRTUAL_ADDRESS fetch, DrawConstants& c, const Target* rt,
                       uint32_t src_blend);
    void BindFloats(uint32_t root, const uint8_t* be, const uint64_t (&read)[2]);
    void FillKeyStates(const State& s, float scale, PipelineKey& k) const;

    // present
    void ResizeSwap();
    bool ResizeBackBuffers(uint32_t w, uint32_t h, DXGI_FORMAT fmt, DXGI_COLOR_SPACE_TYPE space);
    void UpdateHdrDisplay();
    bool CreateOutTarget(int i, DXGI_FORMAT fmt);
    bool EnsureOutTargets();
    void BlitToSwap(ID3D12Resource* src, D3D12_RESOURCE_STATES& state, DXGI_FORMAT fmt, DXGI_FORMAT rtv,
                    D3D12_CPU_DESCRIPTOR_HANDLE target, UINT mapping, uint32_t w, uint32_t h);
    void DrawFront(const xenos::TextureFetch& t, DXGI_FORMAT rtv, D3D12_CPU_DESCRIPTOR_HANDLE target);
    ID3D12Resource* Smaa(ID3D12Resource* src, DXGI_FORMAT fmt, uint32_t w, uint32_t h);
    struct Lookup {
        DXGI_FORMAT fmt;
        uint32_t w;
        uint32_t h;
        uint32_t bpp;  // bytes per texel
        const uint8_t* data;
    };
    bool EnsureSmaaLookups();
    bool CreateLookupTexture(ComPtr<ID3D12Resource>& r, const Lookup& l);
    ID3D12Resource* GammaLut();
    bool EnsureSmaaTargets(DXGI_FORMAT fmt, uint32_t w, uint32_t h);
    bool CreateSmaaTarget(int i, DXGI_FORMAT fmt, uint32_t w, uint32_t h);
    bool DrawSmaaPasses(ID3D12Resource* src, DXGI_FORMAT fmt, uint32_t w, uint32_t h, const char* hlsl);
    D3D12_CPU_DESCRIPTOR_HANDLE SmaaView(int i) { return Rtv(kSmaaRtv + i); }
    // one full screen pass of kViewHlsl with kAoHlsl or kCloudHlsl, t0 the depth, t1 src, t2 RTAO's scene
    struct AoPass {
        const char* entry;
        DXGI_FORMAT out = kAoFormat;
        uint32_t samples = 1;  // of the target drawn to
        bool blend = false;    // OcclusionBlend
        D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
        ID3D12Resource* src = nullptr;
        float step_x = 0;
        float step_y = 0;
        DXGI_FORMAT src_format = kAoFormat;
        bool clouds = false;  // kCloudHlsl's, t2 the sky mask
        bool half = false;    // into the top left quarter of its target
        bool stencil = false;  // kCloudHlsl's, drawn where the depth's stencil is 0, through kStencilDsv
        bool shadow = false;   // kShadowMaskHlsl's
        ID3D12Resource* src_ms = nullptr;  // kShadowMaskHlsl's multisampled mask at t2
        D3D12_GPU_VIRTUAL_ADDRESS scene = 0;
    };
    void Occlusion(const State& s, const OcclusionArgs& a);
    void BeginRayScene();
    uint32_t RayVertices(const State& s, const DrawArgs& a, const PipelineKey& k, D3D12_PRIMITIVE_TOPOLOGY topo,
                         uint32_t count, bool alpha_test, RayDraw& d);
    void StreamOut(const DrawConstants& c, RayDraw d);
    D3D12_GPU_VIRTUAL_ADDRESS BuildRayScene(const OcclusionArgs& a);
    bool CreateDividePipeline();
    void DivideRecords(const OcclusionArgs& a);
    bool BuildStructure(ID3D12GraphicsCommandList4* cl4, const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& in,
                        ComPtr<ID3D12Resource>& dst);
    bool Grow(ComPtr<ID3D12Resource>& r, uint64_t bytes, D3D12_RESOURCE_STATES state);
    bool MakeBuffer(ComPtr<ID3D12Resource>& r, uint64_t bytes, D3D12_RESOURCE_STATES state);
    // buffers are back in COMMON once a list ran
    void BuffersDecayed() {
        ray_vertices_state_ = D3D12_RESOURCE_STATE_COMMON;
        ray_counters_state_ = D3D12_RESOURCE_STATE_COMMON;
    }
    bool EnsureOcclusionTargets(uint32_t w, uint32_t h);
    void VolumetricClouds(const State& s, const OcclusionArgs& a);
    void ShadowMask(const State& s, const OcclusionArgs& a);
    bool EnsureShadowMaskTarget(uint32_t w, uint32_t h);
    bool EnsureCloudTarget(uint32_t w, uint32_t h);
    bool EnsureSkyMask(uint32_t w, uint32_t h, uint32_t samples);
    static bool SkyDraw(const State& s);
    ID3D12PipelineState* EnsureOcclusionPipeline(const AoPass& p, bool ms_depth);
    bool OcclusionPass(const AoPass& p, Target& depth, float c[kAoConstants], const D3D12_RECT& rect);
    // motion vectors of the scene's draws, then TAA over the scene where they end
    void BeginMotion(const State& s, const MotionCamera& camera);
    void EndMotion(const State& s);
    void EndScene(const State& s, const MotionBlur& blur, const HdrLook& look);
    // FSR: the camera's pass at the render resolution in its own targets, upscaled into the title's at its end
    bool Fsr() const { return sr::Get().fsr && fsr::Upscaling(); }
    bool SceneScaled(uint32_t width) const { return upscale_.scene && width == guest_w_; }
    // HDR RENDERING: the camera's pass in its own half float targets, its glow added before they go to the title's
    static bool Hdr() { return sr::Get().hdr_rendering; }
    uint64_t SceneKey(uint32_t width) const;
    bool EnsureBloom(uint32_t w, uint32_t h);
    bool AddBloom(Target& scene, const HdrLook& look);
    Target* SceneToTitle(Target& scene, Target* depth, ID3D12Resource* src, D3D12_RESOURCE_STATES& state,
                         DXGI_FORMAT fmt);
    uint64_t MapKey(const Target& t) const;
    float BaseScale() const;
    float SceneScale() const;
    void BeginScene();
    Target* Upscale(Target& scene, Target* depth);
    bool EnsureUpscaled(uint32_t w, uint32_t h);
    void DrawStretched(ID3D12Resource* src, D3D12_RESOURCE_STATES& state, DXGI_FORMAT fmt, Target& out);
    void CopyDepth(Target& from, Target& to);
    // frame generation through FSR's swap chain, from the scene's depth and motion and the frame without the HUD
    bool GenerationWanted() const { return sr::Get().frame_generation && fsr::FrameGeneration(); }
    bool SceneInputs(Target& color, Target* depth, fsr::Frame& f);
    void PrepareGeneration(const fsr::Frame& f);
    void ConfigureGeneration(bool enabled, uint32_t render_w = 0, uint32_t render_h = 0);
    void KeepHudless(const State& s);
    bool EnsureHudless();
    void DrawHudless(const xenos::TextureFetch& t);
    void RecreateSwapChain();
    bool EnsureMotionTargets(uint32_t w, uint32_t h, uint32_t samples);
    bool MotionWanted(const State& s, const ShaderInfo& ps) const;
    bool MotionVariants(const State& s, ShaderOptions vs_opt, ShaderOptions ps_opt, Variant*& vs, Variant*& ps);
    void BindMotion(const State& s, const DrawArgs& a, const ShaderInfo& vs);
    void CompleteMotion(Target& depth, const DrawConstants& d);
    void TargetView(ID3D12Resource* res, DXGI_FORMAT fmt, uint32_t samples, uint32_t slot);
    static bool Taa() { return sr::Get().taa; }
    bool EnsureHistory(uint32_t w, uint32_t h);
    void ResolveTemporal(Target& scene);
    void ResolveDither(Target& scene, fsr::Frame& f, const char* entry = "dither");
    void SmoothDither(Target& scene);
    bool EnsureBlurred(uint32_t w, uint32_t h);
    void BlurMotion(Target& out, const MotionBlur& blur);
    bool DrawSharpened(ID3D12Resource* src, D3D12_RESOURCE_STATES& state, ID3D12Resource* alpha, DXGI_FORMAT alpha_fmt,
                       const float shift[2], Target& out);
    void RenderUi();
    void PresentHdr(const xenos::TextureFetch& t, D3D12_CPU_DESCRIPTOR_HANDLE bb);
    void ShowFrame(const xenos::TextureFetch& t);
    void CopyResolve(Target& src, Resolved& dst, const ResolveArgs& r);
    void LatchCpuRead(const uint32_t fetch[6]);
    void ReadBackResolve(CpuRead& read, Resolved& from);
    void LandCpuReads();
    Resolved& EnsureResolved(uint64_t key, DXGI_FORMAT format, uint32_t w, uint32_t h, float scale,
                             uint32_t faces = 1);
    void DropSpare(std::unordered_multimap<uint64_t, Resolved>::iterator it);
    void DropResolved(uint32_t base);
    void CopyResolved(Resolved& from, Resolved& to, const Rect& src, const Rect& dst);

    // passes
    ID3D12PipelineState* EnsurePassPipeline(const std::string& hlsl, const char* entry, DXGI_FORMAT rtv, float blend,
                                            const char* vs_entry = "vs", uint32_t samples = 1);
    // Pass with its own vertex entry; false when its pipeline can't be made
    bool DrawPass(const char* hlsl, const char* vs_entry, const char* entry, DXGI_FORMAT rtv,
                  D3D12_CPU_DESCRIPTOR_HANDLE rh, uint32_t w, uint32_t h, ID3D12Resource* const src[3],
                  const DXGI_FORMAT fmt[3], const float p[8], float blend);
    void ShaderView(ID3D12Resource* res, DXGI_FORMAT fmt, uint32_t slot);
    void FullScreen(ID3D12PipelineState* pso, uint32_t views, const float p[8]);

    // F3 capture under XEX_CAPTURE_DIR, else captures beside the exe: the next frame's draws listed, each target
    // saved as the frame leaves it
    void StartCapture();
    void FinishCapture(const xenos::TextureFetch& front);
    void CapStep(Target* rt);
    void CapSave(ID3D12Resource* res, D3D12_RESOURCE_STATES& state, DXGI_FORMAT view, uint32_t samples, bool depth,
                 uint32_t w, uint32_t h, float mul, const std::string& name);
    void CapSave(Target& t, const std::string& name, float mul);
    void CapState(const State& s);
    void CapFetch(const uint32_t fetch[6], const xenos::TextureFetch& t);
    void CapShader(const Shader* sh, const ShaderOptions& opt, uint64_t key);
    void CapConstants(const char* stage, const uint8_t* be, const ShaderInfo& info);
    void CapStreams(const DrawArgs& a, const ShaderInfo& vs, uint32_t min, uint32_t max);
    FILE* cap_ = nullptr;
    std::unordered_set<uint64_t> cap_shaders_;  // variant keys whose HLSL this capture wrote
    std::filesystem::path cap_dir_;
    uint32_t cap_i_ = 0;
    Target* cap_rt_ = nullptr;

    ComPtr<IDXGIFactory4> factory_;
    ComPtr<ID3D12Device> dev_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<IDXGISwapChain4> swap_;
    ComPtr<ID3D12Resource> bb_[kFrames];
    ComPtr<ID3D12DescriptorHeap> view_heap_, sampler_heap_, rtv_heap_, dsv_heap_, ui_heap_;
    uint32_t view_inc_ = 0, sampler_inc_ = 0, rtv_inc_ = 0, dsv_inc_ = 0;
    ComPtr<ID3D12DescriptorHeap> copy_heap_;  // copied into tables: kPsTextures null views, then each frame's raw ring
    ComPtr<ID3D12DescriptorHeap> texture_view_heap_;
    std::unordered_map<ViewKey, uint32_t, ViewKeyHash> texture_views_;  // to their slot in texture_view_heap_
    uint32_t texture_view_resets_ = 0;  // times texture_views_ started over
    std::vector<uint32_t> free_rtv_, free_dsv_;
    ComPtr<ID3D12RootSignature> root_;
    ComPtr<ID3D12Fence> fence_;
    std::shared_ptr<latency::FrameFence> latency_fence_;
    HANDLE event_ = nullptr;
    bool started_ = false;  // Init went through
    bool present_failed_ = false;  // logged once
    std::atomic<bool> lost_{false};
    uint64_t fence_value_ = 0;
    Frame frames_[kFrames];
    uint64_t frame_ = 0;
    uint64_t presents_ = 0;
    bool tearing_ = false;
    uint32_t swap_w_ = 0, swap_h_ = 0;
    // HDR10 output: the window's display, the output asked and in use, the frame and panel targets it draws first
    HMONITOR hdr_mon_ = nullptr;
    bool hdr_display_ = false;
    bool hdr_want_ = false;
    bool hdr_out_ = false;
    float peak_nits_ = kDefaultPeakNits;
    float paper_nits_ = kDefaultPaperNits;
    ComPtr<ID3D12Resource> out_[kOutTargets];
    D3D12_RESOURCE_STATES out_state_[kOutTargets] = {};
    uint32_t out_w_ = 0, out_h_ = 0;
    // SMAA: edges, blend weights and the blended frame, at the frame's size; its area and search lookups
    ComPtr<ID3D12Resource> smaa_[kSmaaTargets];
    ComPtr<ID3D12Resource> smaa_lut_[2];
    // the title's gamma ramp (red, green, blue) and its lookup, made at the next frame shown
    std::array<uint16_t, 3 * 256> ramp_{};
    bool ramp_dirty_ = false;
    ComPtr<ID3D12Resource> gamma_lut_;
    D3D12_RESOURCE_STATES smaa_state_[kSmaaTargets] = {};
    uint32_t smaa_w_ = 0;
    uint32_t smaa_h_ = 0;
    DXGI_FORMAT smaa_fmt_ = DXGI_FORMAT_UNKNOWN;
    // ambient occlusion: the raw pass and its first blur, each with view distance beside it
    ComPtr<ID3D12Resource> ao_[kAoTargets];
    D3D12_RESOURCE_STATES ao_state_[kAoTargets] = {};
    uint32_t ao_w_ = 0;
    uint32_t ao_h_ = 0;
    std::unordered_map<uint64_t, ComPtr<ID3D12PipelineState>> ao_pipelines_;
    // RTAO: inline ray tracing, null without; the world's streamed out triangles and their scene
    ComPtr<ID3D12Device5> dev5_;
    bool ray_capture_ = false;  // between OcclusionScene and Occlusion
    std::vector<RayDraw> ray_draws_;
    uint64_t ray_used_ = 0;  // vertices
    Alloc ray_casters_{};    // the scene's draws' casters, as BuildRayScene uploaded them
    ComPtr<ID3D12Resource> ray_vertices_;
    ComPtr<ID3D12Resource> ray_counters_;
    D3D12_RESOURCE_STATES ray_vertices_state_ = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES ray_counters_state_ = D3D12_RESOURCE_STATE_COMMON;
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> ray_geometry_;
    ComPtr<ID3D12Resource> ray_bottom_;
    ComPtr<ID3D12Resource> ray_top_;
    ComPtr<ID3D12Resource> ray_scratch_;
    ComPtr<ID3D12RootSignature> divide_root_;
    ComPtr<ID3D12PipelineState> divide_pso_;
    // volumetric clouds' march at half size, grown to the largest target so far
    ComPtr<ID3D12Resource> clouds_;
    D3D12_RESOURCE_STATES clouds_state_ = D3D12_RESOURCE_STATE_COMMON;
    uint32_t clouds_w_ = 0;
    uint32_t clouds_h_ = 0;
    // the stencil volumes' mask and its casters' distance, grown to the largest mask so far
    ComPtr<ID3D12Resource> shadow_mask_;
    D3D12_RESOURCE_STATES shadow_mask_state_ = D3D12_RESOURCE_STATE_COMMON;
    uint32_t shadow_mask_w_ = 0;
    uint32_t shadow_mask_h_ = 0;
    // where the sky draws, at the scene's size and samples
    ComPtr<ID3D12Resource> sky_mask_;
    D3D12_RESOURCE_STATES sky_mask_state_ = D3D12_RESOURCE_STATE_COMMON;
    uint32_t sky_mask_w_ = 0;
    uint32_t sky_mask_h_ = 0;
    uint32_t sky_mask_samples_ = 0;
    std::atomic<bool> sky_drawn_{false};  // since the last colour or stencil clear
    bool clouds_pending_ = false;  // a marker came, the sky still to draw
    // the sun shadow cascades the sun map's receivers read, and their rows per frame in flight
    uint32_t cascade_count_ = 0;
    uint32_t cascade_bases_[kSunCascades] = {};
    uint32_t sun_level_ = 0;  // 1 for a sun map past the first, its edge held lower
    ComPtr<ID3D12Resource> cascade_rows_[kFrames];
    float* cascade_mapped_[kFrames] = {};
    OcclusionArgs clouds_args_;
    // motion vectors: as the scene's draws wrote them, then completed by reprojecting the depth where none did
    struct Motion {
        bool open = false;       // between kClearMotionBegin and kClearSceneEnd
        bool completed = false;  // EndMotion completed the open one's
        uint64_t rt_key = 0;     // the scene's colour target
        uint32_t width = 0;      // its title pixels, the width TAA jitters
        ComPtr<ID3D12Resource> drawn;  // at the scene's samples
        ComPtr<ID3D12Resource> done;
        ComPtr<ID3D12Resource> depth;  // a multisampled scene's sample 0, for frame generation
        D3D12_RESOURCE_STATES drawn_state = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES done_state = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES depth_state = D3D12_RESOURCE_STATE_COMMON;
        uint32_t w = 0;
        uint32_t h = 0;
        uint32_t samples = 1;
        double inverse[4][4] = {};  // this frame's title clip space back to the world
        float last_clip[16] = {};
        bool has_last = false;
        float reproject[16] = {};
        D3D12_GPU_VIRTUAL_ADDRESS consts[2] = {};  // b5 by MotionConstants::prev
        uint32_t draws = 0;
        uint32_t matched = 0;
    } motion_;
    MotionHistory motion_history_;
    MotionCamera motion_camera_;  // the open motion's
    // a motion draw as BindMotion found it; a lane's slots are filled in draw order once its batch is done
    struct MotionDraw {
        uint64_t signature = 0;
        float pos[3] = {};
        bool placed = false;
        uint64_t read[2] = {};
        const uint8_t* consts = nullptr;
        uint8_t* prev = nullptr;
        uint8_t* flags = nullptr;  // its MotionConstants
    };
    MotionDraw FindMotionDraw(const State& s, const DrawArgs& a, const ShaderInfo& vs) const;
    const MotionHistory::Draw* MatchMotion(const MotionDraw& m);
    // TAA: this frame's history and the last, at the scene's host size
    struct Taa {
        ComPtr<ID3D12Resource> history[2];
        D3D12_RESOURCE_STATES state[2] = {};
        uint32_t w = 0;
        uint32_t h = 0;
        uint32_t now = 0;
        uint64_t last = 0;  // the present the history was made for
        uint32_t jitters = 0;
        bool reset = true;  // nothing carries over from the last frame, for TAA and FSR
    } taa_;
    // MOTION BLUR's frame, at the size of what it blurs
    struct Blurred {
        ComPtr<ID3D12Resource> res;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        uint32_t w = 0;
        uint32_t h = 0;
    } blurred_;
    struct Bloomed {
        ComPtr<ID3D12Resource> res[3];
        D3D12_RESOURCE_STATES state[3] = {D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET};
        uint32_t w = 0;
        uint32_t h = 0;
    } bloom_;
    float jitter_[2] = {};  // host pixels the scene's draws are offset by
    bool jittered_ = false;  // by TAA or FSR this frame
    float after_jitter_[2] = {};  // the scene's jitter in NDC, for the draws after it that test its depth
    // FSR: the scene's own targets between kClearSceneBegin and kClearSceneEnd, and its upscaled colour
    struct Upscaled {
        bool scene = false;
        ComPtr<ID3D12Resource> out;
        D3D12_RESOURCE_STATES out_state = D3D12_RESOURCE_STATE_COMMON;
        uint32_t w = 0;
        uint32_t h = 0;
        uint64_t configured = ~0ull;  // the present frame generation was last set up for
    } upscale_;
    // frame generation tells the HUD apart by the frame without it, in the back buffer's form
    struct Hudless {
        ComPtr<ID3D12Resource> frame;  // the front target as the post effects left it, before the HUD
        D3D12_RESOURCE_STATES frame_state = D3D12_RESOURCE_STATE_COMMON;
        DXGI_FORMAT frame_format = DXGI_FORMAT_UNKNOWN;
        uint64_t kept = ~0ull;  // the frame it was kept for
        // two: the swap chain may still generate from the last one while this frame draws the next
        ComPtr<ID3D12Resource> out[2];
        D3D12_RESOURCE_STATES out_state[2] = {};
        uint32_t w = 0;
        uint32_t h = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        uint64_t used = ~0ull;  // the frame frame generation was handed it for
    } hudless_;
    bool generation_wanted_ = false;  // GenerationWanted when swap_ was made
    bool generation_swap_ = false;    // swap_ is frame generation's
    float scene_scale_ = 1;
    uint32_t guest_w_ = 0, guest_h_ = 0;
    float scale_ = 1;
    uint32_t msaa_ = 1;         // host samples of the title's multisampled targets
    uint32_t msaa_set_ = 0;     // app::Settings::msaa they came from
    uint32_t shadow_side_ = 0;  // sr::Settings::shadow_resolution they came from
    Extension* ext_ = nullptr;

    std::unordered_map<uint64_t, Target> targets_;
    // a clear of a target's EDRAM range, held until the target is next drawn to, read or cleared
    struct SpanClear {
        uint32_t flags = 0;
        float color[4] = {};
        float z = 0;
        uint8_t stencil = 0;
    };
    std::unordered_map<const Target*, SpanClear> span_clears_;
    // before textures_, so their placed resources go first
    std::vector<ComPtr<ID3D12Heap>> texture_heaps_;
    uint64_t texture_heap_used_ = 0;
    std::unordered_map<uint64_t, Texture> textures_;
    std::unordered_map<uint64_t, Texture> pack_textures_;  // by pack key, shared by the textures drawing them
    std::unordered_map<std::array<uint32_t, 6>, Texture*, FetchHash> frame_textures_;  // by fetch constant, this frame
    std::vector<Texture*> hash_ahead_;
    std::function<void(size_t)> hash_job_ = [this](size_t i) { TakeHash(*hash_ahead_[i]); };
    WorkPool pool_;  // after what its jobs use, so it stops first
    std::unordered_map<uint64_t, Resolved> resolved_;  // by ResolvedKey
    std::unordered_multimap<uint64_t, Resolved> spare_resolved_;  // earlier formats or sizes of a key
    std::unordered_map<uint32_t, CpuRead> cpu_reads_;  // by address
    std::unordered_map<uint64_t, ComPtr<ID3D12PipelineState>> pass_pipelines_;
    std::unordered_map<uint64_t, ComPtr<ID3D12PipelineState>> pipelines_;
    std::unordered_map<uint64_t, ComPtr<ID3D12PipelineState>> resolve_pipelines_;
    std::unordered_map<uint64_t, uint32_t> sampler_sets_;
    uint32_t samplers_used_ = 0;
    // sampler_heap_ is sampler_heaps_[sampler_at_]; each one's fence is past its last draws
    ComPtr<ID3D12DescriptorHeap> sampler_heaps_[kSamplerHeaps];
    uint64_t sampler_fences_[kSamplerHeaps] = {};
    uint32_t sampler_at_ = 0;
    uint32_t sampler_switches_ = 0;
    // a stage slot's last texture readied in a batch, so the draws after it with the same fetch skip the lookups
    struct PreparedSlot {
        const TextureBinding* binding = nullptr;
        uint32_t fetch[6] = {};
        uint32_t heap = 0;  // sampler_switches_ once its sampler was made
        ID3D12Resource* res = nullptr;
        D3D12_RESOURCE_STATES* state = nullptr;
    };
    PreparedSlot prepared_[2][kPsTextures];
    // the target registers the last prepared draw readied its targets for, all of them false at a batch's start
    std::array<uint32_t, 11> prepared_targets_{};
    bool targets_prepared_ = false;
    // every texture slot a batch prepared, so a draw sharing an earlier draw's texture skips finding it again
    struct PreparedKey {
        uint32_t fetch[6] = {};
        const TextureBinding* binding = nullptr;
        uint32_t slot = 0;  // vertex slots first, then pixel
        uint32_t unused = 0;  // keeps the hashed bytes defined
        bool operator==(const PreparedKey&) const = default;
    };
    // open addressed and emptied by a new generation per batch, so finding a slot allocates nothing
    struct PreparedEntry {
        PreparedKey key;
        PreparedSlot slot;
        uint32_t generation = 0;
    };
    static constexpr size_t kPreparedEntries = 1 << 14;  // a power of two, far past a batch's textures
    std::vector<PreparedEntry> prepared_batch_ = std::vector<PreparedEntry>(kPreparedEntries);
    uint32_t prepared_generation_ = 1;
    PreparedEntry* FindPrepared(const PreparedKey& k, bool& added);
    void ClearPrepared();
    std::ofstream pipeline_cache_;  // each pipeline appended as it is made
    std::mutex pipeline_cache_lock_;
    std::unordered_set<uint64_t> cached_keys_;  // made from the cache at Init, read by the build threads
    std::mutex listed_lock_;
    std::unordered_set<uint64_t> listed_;  // recorded pipelines made this run, at the current MSAA
    // pipelines on the build threads and those they made
    std::unordered_set<uint64_t> building_;
    std::vector<BuiltPipeline> built_;
    std::mutex built_lock_;
    std::atomic<bool> built_ready_{false};

    // what the last draw set on the command list, set again only where a draw differs; Unbind forgets it
    struct Binds {
        bool valid = false;
        TargetViews targets;
        D3D12_VIEWPORT viewport{};
        D3D12_RECT scissor{};
        float blend[4] = {};
        uint32_t stencil_ref = 0;
        ID3D12PipelineState* pso = nullptr;
        D3D12_PRIMITIVE_TOPOLOGY topology{};
        UINT64 roots[kRootCount] = {};  // constant buffers, view and sampler tables
        // the textures a stage's last draw bound, vertex then pixel
        struct Stage {
            const ShaderInfo* info = nullptr;  // null: none kept
            uint32_t aniso = 0;
            uint32_t fetch[kPsTextures][6] = {};
            uint32_t table = 0;
            uint32_t samplers[kPsTextures] = {};
        } stages[2];
    };
    // a stage's texture tables made since Unbind, by shader and fetch constants; the upload chunk stays the same
    struct Table {
        const ShaderInfo* info;
        uint32_t aniso;
        uint32_t fetch[kPsTextures][6];
        uint32_t table;
        uint32_t samplers[kPsTextures];
        Shown shown[kPsTextures];
    };
    // true where now differs from what the last draw set, which keeps it
    template <class T>
    bool Latch(T& last, const T& now) {
        bool same = L().binds.valid && std::memcmp(&last, &now, sizeof(T)) == 0;
        std::memcpy(&last, &now, sizeof(T));
        return !same;
    }

    // a thread recording draws: its command list, upload ring and descriptors per frame, and what its last draws set.
    // lanes_[0] is the render thread's; the others record a batch's draws side by side (DrawBatch)
    struct Lane {
        ComPtr<ID3D12GraphicsCommandList> cl;
        ComPtr<ID3D12CommandAllocator> allocs[kFrames];  // lanes_[0] records with Frame::alloc
        UploadChunks rings[kFrames];
        uint32_t views[kFrames] = {};  // used of its slice of each frame's descriptors
        uint32_t view_base = 0;
        uint32_t view_count = kRenderLaneViews;
        uint64_t chunk_size = kUploadChunk;
        uint64_t unbinds = 0;  // unbinds_ as of its last batch
        Binds binds;
        std::unordered_map<uint64_t, Table> tables[2];  // vertex then pixel
        // the last constant blocks bound, skipped when unchanged; no address means upload again
        uint8_t const_last[kRootCount][kConstBytes] = {};
        D3D12_GPU_VIRTUAL_ADDRESS const_gpu[kRootCount] = {};
        uint32_t const_size[kRootCount] = {};  // HeldConstants: bytes of the upload
        uint64_t const_held[kRootCount][2] = {};  // the float constant blocks const_gpu holds, as ShaderInfo::constants
        PipelineKey last_key;  // the last draw's, found again without a hash
        ID3D12PipelineState* last_pso = nullptr;
        // pipelines and sampler sets found before, so draws skip shared_lock_; the sets until the heap switches
        std::unordered_map<uint64_t, ID3D12PipelineState*> pipelines;
        std::unordered_map<uint64_t, uint32_t> sampler_sets;
        uint32_t sampler_switches = 0;
        // variants by VariantKey and texture views by slot, found before; the views until texture_views_ starts over
        std::unordered_map<uint64_t, Variant*> kept_variants;
        std::unordered_map<ViewKey, uint32_t, ViewKeyHash> texture_views;
        uint32_t view_resets = 0;
        // each stage's last variant, found again without a hash, vertex then pixel
        struct LastVariant {
            Shader* shader = nullptr;
            ShaderOptions opt;
            Variant* variant = nullptr;
        } variants[2];
        uint32_t draw_samplers[2][kPsTextures] = {};  // BindViews' sampler slots, vertex then pixel
        // per draw scratch, kept to save allocations
        std::vector<uint32_t> index_src;
        std::vector<uint32_t> index_out;
        std::vector<VertexFetchConstant> stream_consts;
        std::vector<std::pair<std::pair<const uint8_t*, uint32_t>, uint32_t>> stream_copies;
        std::vector<KeptVertices> kept_vertices = std::vector<KeptVertices>(kKeptUploads);
        std::vector<KeptIndices> kept_indices = std::vector<KeptIndices>(kKeptUploads);
        uint64_t upload_epoch = 1;
        ID3D12Resource* vertex_chunk = nullptr;  // the ring chunk the bound vertex view covers
        uint64_t draw_fences = 0;  // DrawArgs::fences of the last draw
        std::vector<MotionDraw> motion;  // this batch's, for FillMotion
    };
    static thread_local Lane* t_lane_;  // a batch lane's, null on the render thread
    static std::vector<std::unique_ptr<Lane>> MakeLanes();
    std::vector<std::unique_ptr<Lane>> lanes_ = MakeLanes();
    uint64_t unbinds_ = 0;  // the render thread's Unbinds, which lanes follow at their next batch
    std::vector<std::pair<const State*, const DrawArgs*>> batch_;
    std::shared_mutex shared_lock_;  // variants, pipelines, samplers and texture views, which lanes find or make
    WorkPool lane_pool_;  // after what its jobs use, so it stops first
    Lane& L() const { return t_lane_ ? *t_lane_ : *lanes_[0]; }
    bool OnRenderThread() const { return !t_lane_; }
    UploadChunks& LaneRing() const { return L().rings[frame_ % kFrames]; }
    void Rebind();
    void RecycleLanes();
    void FillMotion(Lane& lane);
    void Prepare(const State& s);
    void PrepareTextures(const State& s, const ShaderInfo& info, ShaderStage stage, uint32_t slots);
    void RecordLane(Lane& lane, size_t first, size_t end, const DrawFinish& finish);

    ComPtr<ID3D12QueryHeap> query_heap_;
    ComPtr<ID3D12Resource> query_read_;
    Query queries_[kQueryCount];
    uint32_t open_queries_ = 0;  // a query begun and ended in one command list keeps batches whole
    float query_scale_ = 1;      // host samples per title sample of the last draw a query counted

    std::chrono::steady_clock::time_point fps_start_ = std::chrono::steady_clock::now();
    uint32_t fps_frames_ = 0;
    double fps_ = 0;

};

// the renderer build threads make pipelines and store the cache with, held shared while one does
std::shared_mutex g_d3d12_lock;
D3D12Backend* g_d3d12 = nullptr;

// ray tracing and the build threads' jobs go with the renderer
D3D12Backend::~D3D12Backend() {
    g_ray_tracing = false;
    {
        // a job using this renderer is finished first
        std::unique_lock lock(g_d3d12_lock);
        if (g_d3d12 == this) g_d3d12 = nullptr;
    }
    if (started_) {
        Submit(true);
        if (generation_swap_) fsr::DestroySwapChain(swap_.Get());
        fsr::Shutdown();
        ImGui_ImplDX12_Shutdown();
    }
    if (event_) CloseHandle(event_);
}

bool D3D12Backend::Init(uint32_t width, uint32_t height) {
    guest_w_ = width;
    guest_h_ = height;
    if (!g_shader_hooks) g_shader_hooks = &ShadowFilterHooks();
    fsr::Load();
    if (!CreateDevice()) return false;
    fsr::SetDevice(dev_.Get());
    if (!CreateSwapChain()) return false;
    CreateHeaps();
    if (!CreateRootSignature()) return false;
    if (dev5_ && !CreateDividePipeline()) LOGE("D3D12: no RTAO divide pipeline, GTAO in its place");
    CreateFrames();
    LoadPipelineCache();
    ImGui_ImplDX12_Init(dev_.Get(), kFrames, kSwapFormat, ui_heap_.Get(),
                        ui_heap_->GetCPUDescriptorHandleForHeapStart(), ui_heap_->GetGPUDescriptorHandleForHeapStart());
    scale_ = BaseScale();
    scene_scale_ = SceneScale();
    msaa_set_ = app::Get().msaa;
    msaa_ = Samples(msaa_set_);
    shadow_side_ = sr::Get().shadow_resolution;
    ext_ = g_extension.get();
    if (ext_) {
        ext_->Settings();
        ext_->Reset(*this);
    }
    Begin();
    LOGR("D3D12: %ux%u title, %ux%u window, render scale %.3f", width, height, swap_w_, swap_h_, scale_);
    // the recorded pipelines build their own variants
    if (Async() && !sr::Get().loading_shaders) {
        const wchar_t* vs = Profile(ShaderStage::Vertex);
        BuildArchiveShaders(ShaderTarget::Dxil, true, vs, Profile(ShaderStage::Pixel));
    }
    started_ = true;
    {
        // the build threads reach it from here, listed pipelines with the cache's keys and the MSAA set above
        std::unique_lock lock(g_d3d12_lock);
        g_d3d12 = this;
    }
    ListPipelinesFor(ShaderTarget::Dxil);
    return true;
}

bool D3D12Backend::CreateDevice() {
    if (GetEnvironmentVariableW(L"XEX_D3D12_DEBUG", nullptr, 0)) {
        ComPtr<ID3D12Debug> dbg;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg)))) dbg->EnableDebugLayer();
    }
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory_)))) return false;
    // the dedicated GPU first on hybrid laptops
    ComPtr<IDXGIFactory6> f6;
    ComPtr<IDXGIAdapter1> adapter;
    if (SUCCEEDED(factory_.As(&f6))) {
        f6->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
    }
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev_))) &&
        FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev_)))) {
        LOGE("D3D12: no device");
        return false;
    }
    DXGI_ADAPTER_DESC1 ad{};
    if (adapter) adapter->GetDesc1(&ad);
    LOGR("D3D12 adapter: %ls", adapter ? ad.Description : L"default");
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    dev_->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_));
    ComPtr<IDXGIFactory5> f5;
    BOOL tear = FALSE;
    if (SUCCEEDED(factory_.As(&f5))) f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tear, sizeof(tear));
    tearing_ = tear;
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5{};
    dev_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof(o5));
    if (o5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1) dev_.As(&dev5_);
    g_ray_tracing = dev5_ != nullptr;
    LOGR("D3D12: RTAO %s", dev5_ ? "available" : "unavailable, GTAO in its place");
    return true;
}

bool D3D12Backend::CreateSwapChain() {
    HWND hwnd = static_cast<HWND>(app::Window());
    RECT rc;
    GetClientRect(hwnd, &rc);
    swap_w_ = std::max<LONG>(rc.right - rc.left, 1);
    swap_h_ = std::max<LONG>(rc.bottom - rc.top, 1);
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = swap_w_;
    sd.Height = swap_h_;
    sd.Format = kSwapFormat;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = kFrames;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    IDXGISwapChain4* generated = nullptr;
    generation_wanted_ = GenerationWanted();
    generation_swap_ = generation_wanted_ && fsr::CreateSwapChain(factory_.Get(), queue_.Get(), hwnd, sd, &generated);
    ComPtr<IDXGISwapChain1> sc1;
    if (generation_swap_) {
        swap_.Attach(generated);
    } else if (SUCCEEDED(factory_->CreateSwapChainForHwnd(queue_.Get(), hwnd, &sd, nullptr, nullptr, &sc1))) {
        sc1.As(&swap_);
    } else {
        LOGE("D3D12: no swap chain");
        return false;
    }
    factory_->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    for (int i = 0; i < kFrames; i++) swap_->GetBuffer(i, IID_PPV_ARGS(&bb_[i]));
    return true;
}

void D3D12Backend::CreateHeaps() {
    auto make = [&](D3D12_DESCRIPTOR_HEAP_TYPE t, uint32_t n, bool visible, ComPtr<ID3D12DescriptorHeap>& out) {
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = t;
        hd.NumDescriptors = n;
        hd.Flags = visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        dev_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&out));
        return dev_->GetDescriptorHandleIncrementSize(t);
    };
    view_inc_ = make(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kViewsPerFrame * kFrames, true, view_heap_);
    for (auto& heap : sampler_heaps_) {
        sampler_inc_ = make(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, kSamplerCount, true, heap);
    }
    sampler_heap_ = sampler_heaps_[0];
    // every slot holds a sampler, as draws index the whole heap
    D3D12_SAMPLER_DESC fill{};
    fill.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    fill.AddressU = fill.AddressV = fill.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    fill.MaxLOD = D3D12_FLOAT32_MAX;
    for (auto& heap : sampler_heaps_) {
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
        for (uint32_t i = 0; i < kSamplerCount; i++) dev_->CreateSampler(&fill, {cpu.ptr + SIZE_T(i) * sampler_inc_});
    }
    rtv_inc_ = make(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kBloomRtv + 3, false, rtv_heap_);
    dsv_inc_ = make(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, kStencilDsv + 1, false, dsv_heap_);
    make(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, true, ui_heap_);
    make(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kPsTextures + kFrames, false, copy_heap_);
    make(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTextureViews, false, texture_view_heap_);
    D3D12_SHADER_RESOURCE_VIEW_DESC nv{};
    nv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    nv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    nv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    nv.Texture2D.MipLevels = 1;
    for (uint32_t i = 0; i < kPsTextures; i++) dev_->CreateShaderResourceView(nullptr, &nv, CopyView(i));
    for (uint32_t i = kRtvCount; i-- > 0;) free_rtv_.push_back(i);
    for (uint32_t i = kDsvCount; i-- > 0;) free_dsv_.push_back(i);
    for (int i = 0; i < kFrames; i++) dev_->CreateRenderTargetView(bb_[i].Get(), nullptr, Rtv(kRtvCount + i));
    D3D12_RENDER_TARGET_VIEW_DESC null{};
    null.Format = kNullRtvFormat;
    null.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    dev_->CreateRenderTargetView(nullptr, &null, Rtv(kNullRtv));
}

// b0 to b3 as root constant buffers, then a texture table and a sampler table per stage
bool D3D12Backend::CreateRootSignature() {
    D3D12_DESCRIPTOR_RANGE vs_views[2] = {};
    vs_views[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    vs_views[0].NumDescriptors = 1;
    vs_views[0].RegisterSpace = 1;
    vs_views[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    vs_views[1].NumDescriptors = kVsTextures;
    vs_views[1].OffsetInDescriptorsFromTableStart = 1;
    D3D12_DESCRIPTOR_RANGE ps_views{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kPsTextures, 0, 0, 0};
    D3D12_DESCRIPTOR_RANGE vs_samplers{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, kVsTextures, 0, 0, 0};
    D3D12_DESCRIPTOR_RANGE ps_samplers{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, kPsTextures, 0, 0, 0};
    D3D12_DESCRIPTOR_RANGE heap_samplers{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, kSamplerCount, 0, 1, 0};

    D3D12_ROOT_PARAMETER p[kRootCount] = {};
    auto cbv = [&](uint32_t i, uint32_t reg, D3D12_SHADER_VISIBILITY vis) {
        p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        p[i].Descriptor.ShaderRegister = reg;
        p[i].ShaderVisibility = vis;
    };
    auto table = [&](uint32_t i, const D3D12_DESCRIPTOR_RANGE* r, uint32_t n, D3D12_SHADER_VISIBILITY vis) {
        p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[i].DescriptorTable.NumDescriptorRanges = n;
        p[i].DescriptorTable.pDescriptorRanges = r;
        p[i].ShaderVisibility = vis;
    };
    cbv(kRootVsConsts, 0, D3D12_SHADER_VISIBILITY_VERTEX);
    cbv(kRootPsConsts, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    cbv(kRootFlow, 1, D3D12_SHADER_VISIBILITY_ALL);
    cbv(kRootDraw, 2, D3D12_SHADER_VISIBILITY_ALL);
    cbv(kRootFetch, 3, D3D12_SHADER_VISIBILITY_VERTEX);
    cbv(kRootPrevConsts, 4, D3D12_SHADER_VISIBILITY_VERTEX);
    cbv(kRootMotion, 5, D3D12_SHADER_VISIBILITY_VERTEX);
    table(kRootVsViews, vs_views, 2, D3D12_SHADER_VISIBILITY_VERTEX);
    table(kRootPsViews, &ps_views, 1, D3D12_SHADER_VISIBILITY_PIXEL);
    table(kRootVsSamplers, &vs_samplers, 1, D3D12_SHADER_VISIBILITY_VERTEX);
    table(kRootPsSamplers, &ps_samplers, 1, D3D12_SHADER_VISIBILITY_PIXEL);
    table(kRootSamplerHeap, &heap_samplers, 1, D3D12_SHADER_VISIBILITY_ALL);

    D3D12_DESCRIPTOR_RANGE heap_views{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 3, 0};
    table(kRootHeap, &heap_views, 1, D3D12_SHADER_VISIBILITY_PIXEL);
    D3D12_STATIC_SAMPLER_DESC alpha{};
    alpha.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    alpha.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    alpha.AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    alpha.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    alpha.MaxLOD = D3D12_FLOAT32_MAX;
    alpha.RegisterSpace = 3;
    alpha.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.NumParameters = dev5_ ? kRootCount : kRootHeap;
    rsd.pParameters = p;
    rsd.NumStaticSamplers = dev5_ ? 1 : 0;
    rsd.pStaticSamplers = &alpha;
    rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT;  // RTAO's world draws
    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> err;
    if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err))) {
        LOGE("D3D12: root signature: %s", err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
        return false;
    }
    return SUCCEEDED(dev_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                               IID_PPV_ARGS(&root_)));
}

void D3D12Backend::CreateFrames() {
    for (int i = 0; i < kFrames; i++) {
        Frame& f = frames_[i];
        dev_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&f.alloc));
        UploadChunks& ring = lanes_[0]->rings[i];
        ring.list.push_back(MakeChunk(dev_.Get(), kUploadChunk));
        D3D12_SHADER_RESOURCE_VIEW_DESC raw = RawView(ring.list[0]);
        dev_->CreateShaderResourceView(ring.list[0].res.Get(), &raw, CopyView(kPsTextures + i));
    }
    dev_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
    latency_fence_ = std::make_shared<FenceWaiter>(fence_);
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    dev_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, frames_[0].alloc.Get(), nullptr, IID_PPV_ARGS(&L().cl));
    for (size_t l = 1; l < lanes_.size(); l++) {
        Lane& lane = *lanes_[l];
        for (auto& alloc : lane.allocs) {
            dev_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
        }
        ID3D12CommandAllocator* first = lane.allocs[0].Get();
        dev_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, first, nullptr, IID_PPV_ARGS(&lane.cl));
        lane.cl->Close();
    }

    D3D12_QUERY_HEAP_DESC qd{D3D12_QUERY_HEAP_TYPE_OCCLUSION, kQueryCount, 0};
    dev_->CreateQueryHeap(&qd, IID_PPV_ARGS(&query_heap_));
    D3D12_HEAP_PROPERTIES readback{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC rd = BufferDesc(kQueryCount * sizeof(uint64_t));
    dev_->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                  IID_PPV_ARGS(&query_read_));
}

std::filesystem::path PipelineCachePath() { return app::ExeDir() / "cache" / "pipelines.bin"; }

std::vector<char> ReadWhole(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return {};
    std::vector<char> bytes(size_t(f.tellg()));
    f.seekg(0);
    f.read(bytes.data(), std::streamsize(bytes.size()));
    return bytes;
}

// the whole records; at is left past the last
std::vector<CachedPipeline> ParsePipelines(const std::vector<char>& file, size_t& at) {
    std::vector<CachedPipeline> cached;
    while (file.size() - at >= sizeof(PipelineRecord)) {
        PipelineRecord r;
        std::memcpy(&r, &file[at], sizeof(r));
        size_t size = sizeof(r) + size_t(r.vs_size) + r.ps_size + r.blob_size;
        if (file.size() - at < size) break;
        const char* p = &file[at + sizeof(r)];
        CachedPipeline c{r.key};
        c.vs = {p, r.vs_size};
        if (r.ps_size) c.ps = {p + r.vs_size, r.ps_size};
        c.blob = {p + r.vs_size + r.ps_size, r.blob_size};
        cached.push_back(c);
        at += size;
    }
    return cached;
}

// every pipeline earlier runs made is made again before the first frame, so none is made mid game; a driver change
// makes them from the DXIL and writes the file again
void D3D12Backend::LoadPipelineCache() {
    auto start = std::chrono::steady_clock::now();
    std::filesystem::path path = PipelineCachePath();
    std::vector<char> file = ReadWhole(path);
    const uint32_t header[2] = {kPipelineCacheMagic, sizeof(PipelineRecord)};
    size_t at = sizeof(header);
    bool known = file.size() >= at && std::memcmp(file.data(), header, at) == 0;
    std::vector<CachedPipeline> cached;
    if (known) cached = ParsePipelines(file, at);

    std::vector<ComPtr<ID3D12PipelineState>> made(cached.size());
    std::atomic<bool> stale = false;
    std::function<void(size_t)> make = [&](size_t i) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
        FillPipelineDesc(cached[i].key, d);
        d.VS = cached[i].vs;
        d.PS = cached[i].ps;
        d.CachedPSO = cached[i].blob;
        if (SUCCEEDED(dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&made[i])))) return;
        stale = true;
        d.CachedPSO = {};
        dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&made[i]));
    };
    pool_.Run(cached.size(), make);

    // a cut off record or a stale blob: written again from what was made
    bool rewrite = !known || at != file.size() || stale;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    pipeline_cache_.open(path, std::ios::binary | (rewrite ? std::ios::trunc : std::ios::app));
    if (rewrite) pipeline_cache_.write(reinterpret_cast<const char*>(header), sizeof(header));
    size_t count = 0;
    for (size_t i = 0; i < cached.size(); i++) {
        if (!made[i]) continue;
        uint64_t key = Hash64(&cached[i].key, sizeof(PipelineKey));
        pipelines_[key] = made[i];
        cached_keys_.insert(key);
        if (rewrite) StorePipeline(cached[i].key, cached[i].vs, cached[i].ps, made[i].Get());
        count++;
    }
    auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    LOGR("D3D12: %zu pipelines made from the cache in %lld ms%s", count, static_cast<long long>(took.count()),
         stale ? ", driver changed" : "");
}

// flushed per pipeline, so an exit or a crash keeps every one before it
void D3D12Backend::StorePipeline(const PipelineKey& k, D3D12_SHADER_BYTECODE vs, D3D12_SHADER_BYTECODE ps,
                                 ID3D12PipelineState* pso) {
    ComPtr<ID3DBlob> blob;
    if (!pipeline_cache_.is_open() || FAILED(pso->GetCachedBlob(&blob))) return;
    std::lock_guard lock(pipeline_cache_lock_);
    PipelineRecord r{k, uint32_t(vs.BytecodeLength), uint32_t(ps.BytecodeLength), uint32_t(blob->GetBufferSize())};
    pipeline_cache_.write(reinterpret_cast<const char*>(&r), sizeof(r));
    pipeline_cache_.write(static_cast<const char*>(vs.pShaderBytecode), std::streamsize(vs.BytecodeLength));
    pipeline_cache_.write(static_cast<const char*>(ps.pShaderBytecode), std::streamsize(ps.BytecodeLength));
    pipeline_cache_.write(static_cast<const char*>(blob->GetBufferPointer()), std::streamsize(blob->GetBufferSize()));
    pipeline_cache_.flush();
}

void D3D12Backend::Begin() {
    Rebind();
    Unbind();
}

// a command list just reset: its heaps, root signature and sampler table, and draw state set again from scratch
void D3D12Backend::Rebind() {
    ID3D12DescriptorHeap* heaps[] = {view_heap_.Get(), sampler_heap_.Get()};
    L().cl->SetDescriptorHeaps(2, heaps);
    L().cl->SetGraphicsRootSignature(root_.Get());
    L().cl->SetGraphicsRootDescriptorTable(kRootSamplerHeap, sampler_heap_->GetGPUDescriptorHandleForHeapStart());
    L().binds = {};
}

void D3D12Backend::Submit(bool wait) {
    L().cl->Close();
    ID3D12CommandList* lists[] = {L().cl.Get()};
    latency::Executed();
    queue_->ExecuteCommandLists(1, lists);
    BuffersDecayed();
    queue_->Signal(fence_.Get(), ++fence_value_);
    Frame& f = CurrentFrame();
    f.fence = fence_value_;
    if (!wait) return;
    WaitFence(fence_value_);
    f.alloc->Reset();
    f.garbage.clear();
    RecycleLanes();
    Recycle(f.texels);
    L().cl->Reset(f.alloc.Get(), nullptr);
    Begin();
}

void D3D12Backend::WaitFence(uint64_t value) {
    if (fence_->GetCompletedValue() >= value) return;
    fence_->SetEventOnCompletion(value, event_);
    WaitForSingleObject(event_, INFINITE);
}

// where size bytes fit in the ring; a new chunk gets new vertex views and kept uploads
uint64_t D3D12Backend::RingRoom(uint64_t size, uint64_t align) {
    UploadChunks& ring = LaneRing();
    size_t at = ring.at;
    // twice the size, or a run of big draws takes a chunk each
    uint64_t o = Room(dev_.Get(), ring, size, align, std::max(L().chunk_size, size * 2));
    if (ring.at == at) return o;
    L().upload_epoch++;
    Unbind();
    return o;
}

Alloc D3D12Backend::Upload(uint64_t size, uint64_t align) {
    uint64_t o = RingRoom(size, align);
    return Take(LaneRing(), o, size);
}

Alloc D3D12Backend::UploadTexels(uint64_t size) {
    constexpr uint64_t kAlign = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
    UploadChunks& texels = CurrentFrame().texels;
    uint64_t o = Room(dev_.Get(), texels, size, kAlign, kTexelChunk);
    return Take(texels, o, size);
}

D3D12_GPU_VIRTUAL_ADDRESS D3D12Backend::UploadConstants(const void* data, uint32_t size) {
    Alloc a = Upload(size, kCbAlign);
    std::memcpy(a.cpu, data, size);
    return a.gpu;
}

// host order constants for root: the last draw's upload again while the bytes are the same
D3D12_GPU_VIRTUAL_ADDRESS D3D12Backend::HeldConstants(uint32_t root, const void* data, uint32_t size) {
    Lane& lane = L();
    bool same = lane.const_gpu[root] && lane.const_size[root] == size;
    if (same && std::memcmp(lane.const_last[root], data, size) == 0) return lane.const_gpu[root];
    std::memcpy(lane.const_last[root], data, size);
    lane.const_size[root] = size;
    lane.const_gpu[root] = UploadConstants(data, size);
    return lane.const_gpu[root];
}

uint32_t D3D12Backend::AllocViews(uint32_t n) {
    uint32_t& used = L().views[frame_ % kFrames];
    if (used + n > L().view_count && OnRenderThread()) {
        static bool logged = false;
        if (!std::exchange(logged, true)) LOGR("D3D12: descriptor ring full within a frame, waiting for the GPU");
        Submit(true);
    } else if (used + n > L().view_count) {
        // a lane starts its slice over; tables it made early in the frame may still be read
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true)) LOGR("D3D12: a draw batch ran out of descriptors");
        used = 0;
    }
    uint32_t i = uint32_t(frame_ % kFrames) * kViewsPerFrame + L().view_base + used;
    used += n;
    return i;
}

D3D12_CPU_DESCRIPTOR_HANDLE D3D12Backend::ViewCpu(uint32_t i) const {
    return {view_heap_->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(i) * view_inc_};
}
D3D12_GPU_DESCRIPTOR_HANDLE D3D12Backend::ViewGuest(uint32_t i) const {
    return {view_heap_->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(i) * view_inc_};
}
D3D12_CPU_DESCRIPTOR_HANDLE D3D12Backend::Rtv(uint32_t i) const {
    return {rtv_heap_->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(i) * rtv_inc_};
}
D3D12_CPU_DESCRIPTOR_HANDLE D3D12Backend::CopyView(uint32_t i) const {
    return {copy_heap_->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(i) * view_inc_};
}
D3D12_CPU_DESCRIPTOR_HANDLE D3D12Backend::TextureView(uint32_t i) const {
    return {texture_view_heap_->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(i) * view_inc_};
}
D3D12_CPU_DESCRIPTOR_HANDLE D3D12Backend::Dsv(uint32_t i) const {
    return {dsv_heap_->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(i) * dsv_inc_};
}

void D3D12Backend::Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES& cur, D3D12_RESOURCE_STATES want) {
    if (cur == want) return;
    if (!OnRenderThread()) {
        // Prepare moved a batch's resources to their states before it
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true)) LOGR("D3D12: a draw batch met a resource in another state");
        return;
    }
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = cur;
    b.Transition.StateAfter = want;
    L().cl->ResourceBarrier(1, &b);
    cur = want;
}

// Targets

// the title never says how tall a target is: the scissor it draws with is its height
uint32_t D3D12Backend::TargetHeight(const State& s) const {
    uint32_t br = s.Reg(kPaScWindowScissorBr);
    return std::max<uint32_t>({Bits(br, 16, 15), s.tiled_height, 1});
}

uint64_t TargetMapKey(const Surface& sf, bool depth, uint32_t width, uint64_t key) {
    uint64_t k = uint64_t(sf.base) | uint64_t(sf.format) << 12 | uint64_t(depth) << 16 | uint64_t(sf.samples) << 17 |
                 uint64_t(width) << 24;
    return k ^ key * 0x9E3779B97F4A7C15ull;
}

uint64_t D3D12Backend::MapKey(const Target& t) const {
    return TargetMapKey(t.surface, t.depth, t.width, t.key) | SceneKey(t.width);
}

uint64_t D3D12Backend::SceneKey(uint32_t width) const {
    if (!SceneScaled(width)) return 0;
    return kSceneTarget | (Hdr() ? kHdrTarget : 0);
}

// a colour target's view format when the extension left the console's
DXGI_FORMAT ReadFormat(const Target& t) {
    return t.fmt == ColorFormat(t.surface.format) ? ColorReadFormat(t.surface.format) : t.fmt;
}

Target* D3D12Backend::EnsureTarget(const Surface& sf, bool depth, uint32_t width, uint32_t height) {
    if (width == 0) return nullptr;
    uint64_t key = SunMapTarget(depth, width) ? sun_level_ : 0;
    if (ext_ && !ext_->TargetKey(sf, depth, key)) return nullptr;
    bool scene = SceneScaled(width);
    uint64_t map_key = TargetMapKey(sf, depth, width, key) | SceneKey(width);
    if (!OnRenderThread()) {
        auto made = targets_.find(map_key);
        bool fits = made != targets_.end() && made->second.res && made->second.height >= height;
        return fits ? &made->second : nullptr;
    }
    Target& t = targets_[map_key];
    if (t.res && t.height >= height) return &t;
    Target old = std::move(t);
    t = {};
    t.depth = depth;
    t.surface = sf;
    t.samples = HostSamples(sf.samples);
    t.key = key;
    t.width = width;
    t.height = std::max(height, old.height);
    t.scale = TargetScale(depth, width, scene ? scene_scale_ : scale_, sun_level_);
    t.fmt = depth ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : ColorFormat(sf.format);
    // only the scene's 8 bit colour, which clamps
    if (!depth && sf.format == 0 && (map_key & kHdrTarget)) t.fmt = kBloomFormat;
    if (ext_) ext_->MakeTarget(sf, depth, t.width, t.height, t.scale, t.fmt);
    t.w = uint32_t(std::ceil(t.width * t.scale));
    t.h = uint32_t(std::ceil(t.height * t.scale));
    DXGI_FORMAT resource = t.fmt == ColorFormat(sf.format) ? ColorResourceFormat(sf.format) : t.fmt;
    D3D12_RESOURCE_DESC d = TextureDesc(depth ? DXGI_FORMAT_R32G8X24_TYPELESS : resource, t.w, t.h);
    d.SampleDesc.Count = t.samples;
    d.Flags = depth ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE cv{};
    cv.Format = t.fmt;
    t.state = depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, t.state, &cv, IID_PPV_ARGS(&t.res)))) {
        LOGE("D3D12: target %ux%u format %u failed", t.w, t.h, sf.format);
        if (old.res) (depth ? free_dsv_ : free_rtv_).push_back(old.view);
        span_clears_.erase(&t);
        targets_.erase(map_key);
        return nullptr;
    }
    std::vector<uint32_t>& pool = depth ? free_dsv_ : free_rtv_;
    if (old.res) {
        t.view = old.view;
        t.tag = old.tag;
        Release(old.res);
        Release(old.fb);
    } else if (!pool.empty()) {
        t.view = pool.back();
        pool.pop_back();
    }
    if (depth) {
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        dv.ViewDimension = t.samples > 1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
        dev_->CreateDepthStencilView(t.res.Get(), &dv, Dsv(t.view));
        L().cl->ClearDepthStencilView(Dsv(t.view), D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 0, 0, 0, nullptr);
    } else {
        D3D12_RENDER_TARGET_VIEW_DESC rv{};
        rv.Format = t.fmt;
        rv.ViewDimension = t.samples > 1 ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
        dev_->CreateRenderTargetView(t.res.Get(), &rv, Rtv(t.view));
        float black[4] = {};
        L().cl->ClearRenderTargetView(Rtv(t.view), black, 0, nullptr);
    }
    // a grown target keeps what was drawn
    if (old.res && t.samples == 1 && old.fmt == t.fmt && old.scale == t.scale) {
        Transition(old.res.Get(), old.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION dst{t.res.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION src{old.res.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        L().cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    return &t;
}

// want samples, fewer until the GPU has them for every target format; 0 is 1
uint32_t D3D12Backend::Samples(uint32_t want) {
    static constexpr DXGI_FORMAT kFormats[] = {
        DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R10G10B10A2_UNORM,
        DXGI_FORMAT_R16G16_FLOAT,   DXGI_FORMAT_R16G16B16A16_FLOAT,  DXGI_FORMAT_R32_FLOAT,
        DXGI_FORMAT_R32G32_FLOAT,   DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
    };
    uint32_t n = std::clamp(want, 1u, 8u);
    auto has = [&](DXGI_FORMAT f) {
        D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS q{f, n};
        HRESULT hr = dev_->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q, sizeof(q));
        return SUCCEEDED(hr) && q.NumQualityLevels;
    };
    while (n > 1 && !std::all_of(std::begin(kFormats), std::end(kFormats), has)) n /= 2;
    LOGR("D3D12: MSAA %ux (asked %u)", n, want);
    return n;
}

// every target dropped, their views back in the pools
void D3D12Backend::DropTargets() {
    for (auto& [key, t] : targets_) (t.depth ? free_dsv_ : free_rtv_).push_back(t.view);
    targets_.clear();
    span_clears_.clear();
    cap_rt_ = nullptr;
    Unbind();
}

// RB_SURFACE_INFO: pitch in pixels, samples 1, 2 or 4
uint32_t SurfacePitch(const State& s) { return Bits(s.Reg(kRbSurfaceInfo), 0, 14); }
uint32_t SurfaceSamples(const State& s) { return 1u << std::min<uint32_t>(Bits(s.Reg(kRbSurfaceInfo), 16, 2), 2); }
uint32_t TargetWidth(const State& s) { return std::max(SurfacePitch(s), s.tiled_width); }

uint32_t ColorInfo(const State& s, uint32_t i) { return s.Reg(i == 0 ? kRbColorInfo : kRbColor1Info + i - 1); }

// the _AS_ formats keep the same EDRAM bytes as their base format, so they are one target with it
uint32_t EdramColorFormat(uint32_t f) {
    constexpr uint32_t k2_10_10_10_As10_10_10_10 = 10;
    constexpr uint32_t k2_10_10_10_FloatAs16_16_16_16 = 12;
    if (f == k2_10_10_10_As10_10_10_10) return 2;
    if (f == k2_10_10_10_FloatAs16_16_16_16) return 3;
    return f;
}

Target* D3D12Backend::ColorTarget(const State& s, uint32_t i, uint32_t height) {
    uint32_t info = ColorInfo(s, i);
    Surface sf{Bits(info, 0, 12), EdramColorFormat(Bits(info, 16, 4)), SurfaceSamples(s), SurfacePitch(s)};
    return EnsureTarget(sf, false, TargetWidth(s), height);
}

Target* D3D12Backend::DepthTarget(const State& s, uint32_t height) {
    uint32_t info = s.Reg(kRbDepthInfo);
    Surface sf{Bits(info, 0, 12), Bits(info, 16, 1), SurfaceSamples(s), SurfacePitch(s)};
    return EnsureTarget(sf, true, TargetWidth(s), height);
}

// EDRAM tiles hold 80 x 16 samples of 32 bits, 40 x 16 of 64
uint32_t D3D12Backend::SpanTiles(const Target& t) const {
    const Surface& sf = t.surface;
    uint32_t tile_w = !t.depth && WideColor(sf.format) ? 40 : 80;
    uint32_t sx = sf.samples == 4 ? 2 : 1;
    uint32_t sy = sf.samples >= 2 ? 2 : 1;
    uint32_t cols = (sf.pitch * sx + tile_w - 1) / tile_w;
    uint32_t rows = (t.height * sy + kTileRows - 1) / kTileRows;
    return cols * rows;
}

void D3D12Backend::ClearTarget(Target& t, uint32_t flags, const float color[4], float z, uint8_t stencil,
                               const D3D12_RECT* rects, uint32_t count) {
    // a whole clear replaces the held span clear where it reaches, a rect clear lands on it
    if (auto held = span_clears_.find(&t); held != span_clears_.end()) {
        if (count) {
            ApplySpanClear(t);
        } else {
            uint32_t colors = flags & kClearColors ? kClearColors : 0;
            held->second.flags &= ~(t.depth ? flags & (kClearZ | kClearStencil) : colors);
            if (!held->second.flags) span_clears_.erase(held);
        }
    }
    if (t.depth) {
        D3D12_CLEAR_FLAGS f = D3D12_CLEAR_FLAGS(((flags & kClearZ) ? D3D12_CLEAR_FLAG_DEPTH : 0) |
                                                ((flags & kClearStencil) ? D3D12_CLEAR_FLAG_STENCIL : 0));
        if (!f) return;
        Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        // depth is held reversed
        L().cl->ClearDepthStencilView(Dsv(t.view), f, 1 - z, stencil, count, rects);
    } else if (flags & kClearColors) {
        Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        L().cl->ClearRenderTargetView(Rtv(t.view), color, count, rects);
    }
}

// the console clears EDRAM: every target the cleared range holds is cleared with it
void D3D12Backend::ClearSpan(const Target& cleared, uint32_t flags, const float color[4], float z, uint8_t stencil) {
    uint32_t first = cleared.surface.base;
    uint32_t last = std::min(first + SpanTiles(cleared), kEdramTiles);
    for (auto& [key, t] : targets_) {
        uint32_t base = t.surface.base;
        if (&t == &cleared || t.depth != cleared.depth || base < first || base >= last) continue;
        SpanClear& held = span_clears_[&t];
        held.flags |= flags;
        if (flags & kClearColors) std::copy_n(color, 4, held.color);
        if (flags & kClearZ) held.z = z;
        if (flags & kClearStencil) held.stencil = stencil;
    }
}

void D3D12Backend::ApplySpanClear(Target& t) {
    if (!OnRenderThread()) return;  // Prepare cleared a batch's targets
    auto held = span_clears_.find(&t);
    if (held == span_clears_.end()) return;
    SpanClear c = held->second;
    span_clears_.erase(held);
    ClearTarget(t, c.flags, c.color, c.z, c.stencil, nullptr, 0);
}

// Shaders and pipelines

// a shader drawn again after a renderer swap keeps the variants built before it
void D3D12Backend::Adopt(Shader& s, const std::string&) {
    auto& host = s.host[size_t(ShaderTarget::Dxil)];
    if (host) return;
    auto dxil = std::make_unique<DxilShader>();
    if (s.stage == ShaderStage::Pixel) dxil->first_fetch = FindFirstFetch(s.code.data(), s.code.size());
    host = std::move(dxil);
    QueueListed(s);
}

Variant* D3D12Backend::EnsureVariant(Shader* s, const ShaderOptions& opt) {
    Lane& lane = L();
    Lane::LastVariant& last = lane.variants[s->stage == ShaderStage::Vertex ? 0 : 1];
    if (last.shader != s || std::memcmp(&last.opt, &opt, sizeof(opt)) != 0) {
        uint64_t key = VariantKey(s->hash, opt);
        auto kept = lane.kept_variants.find(key);
        bool same = kept != lane.kept_variants.end() && kept->second->source == s &&
                    std::memcmp(&kept->second->opt, &opt, sizeof(opt)) == 0;
        last.variant = same ? kept->second : nullptr;
        if (!last.variant) {
            std::lock_guard lock(shared_lock_);
            last.variant = FindVariant(s, opt);
            lane.kept_variants[key] = last.variant;
        }
        last.shader = s;
        last.opt = opt;
    }
    if (last.variant->building.load(std::memory_order_acquire)) {
        Want(last.variant->wanted);
        return nullptr;
    }
    return last.variant->dxil.empty() ? nullptr : last.variant;
}

// on a build thread when async
void BuildVariant(Variant& v, const std::string& hlsl, const wchar_t* profile) {
    if (!CompileHlsl(hlsl, profile, v.dxil)) v.dxil.clear();
    v.key = Hash64(v.dxil.data(), v.dxil.size());
    v.building.store(false, std::memory_order_release);
}

Variant* D3D12Backend::FindVariant(Shader* s, const ShaderOptions& opt) {
    uint64_t key = VariantKey(s->hash, opt);
    auto& v = Host(s).variants[key];
    if (v) return v.get();
    v = std::make_unique<Variant>();
    v->source = s;
    v->opt = opt;
    if (FindTranslated(key, v->info, v->dxil)) {
        v->key = Hash64(v->dxil.data(), v->dxil.size());
        return v.get();
    }
    std::string hlsl = TranslateShader(s->stage, s->code.data(), s->code.size(), opt, v->info);
    const wchar_t* profile = Profile(s->stage);
    g_perf.shaders++;
    if (FindHlsl(hlsl, profile, v->dxil)) {
        v->key = Hash64(v->dxil.data(), v->dxil.size());
    } else if (Async()) {
        v->building = true;
        Want(v->wanted);
        // a draw shows without motion while its motion variants build, so those wait behind the rest
        auto build = [variant = v.get(), hlsl = std::move(hlsl), profile] { BuildVariant(*variant, hlsl, profile); };
        PostShader(std::move(build), v->wanted, opt.motion);
    } else {
        BuildVariant(*v, hlsl, profile);
    }
    return v.get();
}

void FillBlend(const PipelineKey& k, D3D12_BLEND_DESC& d) {
    d.AlphaToCoverageEnable = Bits(k.color_control, 4, 1);
    d.IndependentBlendEnable = TRUE;
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t b = k.blend[i];
        D3D12_RENDER_TARGET_BLEND_DESC& rt = d.RenderTarget[i];
        rt.SrcBlend = BlendFactor(Bits(b, 0, 5), false);
        rt.BlendOp = BlendOp(Bits(b, 5, 3));
        rt.DestBlend = BlendFactor(Bits(b, 8, 5), false);
        rt.SrcBlendAlpha = BlendFactor(Bits(b, 16, 5), true);
        rt.BlendOpAlpha = BlendOp(Bits(b, 21, 3));
        rt.DestBlendAlpha = BlendFactor(Bits(b, 24, 5), true);
        // one, zero, add on both is no blending
        rt.BlendEnable = (b & 0x1FFF1FFF) != 0x00010001;
        rt.LogicOp = D3D12_LOGIC_OP_NOOP;
        rt.RenderTargetWriteMask = UINT8(Bits(k.color_mask, 4 * i, 4));
    }
    if (!k.motion) return;
    D3D12_RENDER_TARGET_BLEND_DESC& m = d.RenderTarget[kMotionTarget];
    m.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    m.LogicOp = D3D12_LOGIC_OP_NOOP;
    // a blended draw's motion replaces what is behind only where its alpha covers (0 or 1 from the shader)
    if (!d.RenderTarget[0].BlendEnable) return;
    m.BlendEnable = TRUE;
    m.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    m.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    m.BlendOp = D3D12_BLEND_OP_ADD;
    m.SrcBlendAlpha = D3D12_BLEND_ONE;
    m.DestBlendAlpha = D3D12_BLEND_ZERO;
    m.BlendOpAlpha = D3D12_BLEND_OP_ADD;
}

// RB_DEPTHCONTROL: stencil 0, z 1, z write 2, z func 4, back stencil 7, stencil func, fail, pass, z fail from 8,
// the back face's from 20
void FillDepthStencil(const PipelineKey& k, D3D12_DEPTH_STENCIL_DESC& d) {
    uint32_t c = k.depth_control;
    d.DepthEnable = Bits(c, 1, 1);
    d.DepthWriteMask = Bits(c, 2, 1) ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    d.DepthFunc = ReversedCompare(Bits(c, 4, 3));
    d.StencilEnable = Bits(c, 0, 1);
    d.StencilReadMask = UINT8(Bits(k.stencil, 0, 8));
    d.StencilWriteMask = UINT8(Bits(k.stencil, 8, 8));
    auto face = [&](uint32_t at, D3D12_DEPTH_STENCILOP_DESC& f) {
        f.StencilFunc = Compare(Bits(c, at, 3));
        f.StencilFailOp = D3D12_STENCIL_OP(Bits(c, at + 3, 3) + 1);
        f.StencilPassOp = D3D12_STENCIL_OP(Bits(c, at + 6, 3) + 1);
        f.StencilDepthFailOp = D3D12_STENCIL_OP(Bits(c, at + 9, 3) + 1);
    };
    face(8, d.FrontFace);
    face(Bits(c, 7, 1) ? 20 : 8, d.BackFace);
}

// PA_SU_SC_MODE_CNTL: cull front 0, back 1, clockwise front 2, polygon mode 3, front type 5, offsets 11 and 12,
// multisample 15
void FillRasterizer(const PipelineKey& k, D3D12_RASTERIZER_DESC& d) {
    uint32_t m = k.su_mode;
    d.FillMode = Bits(m, 3, 2) && Bits(m, 5, 3) == 1 ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
    d.CullMode = Bits(m, 0, 1) ? D3D12_CULL_MODE_FRONT : (Bits(m, 1, 1) ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE);
    d.FrontCounterClockwise = !Bits(m, 2, 1);
    if (Bits(m, 11, 2)) {
        // the console's offset is in 24 bit depth units; negated for reversed depth
        d.DepthBias = -int32_t(k.poly_offset[1] * 16777216.0f);
        d.SlopeScaledDepthBias = -k.poly_offset[0];
    }
    d.DepthClipEnable = TRUE;
    d.MultisampleEnable = Bits(m, 15, 1);
}

void D3D12Backend::FillPipelineDesc(const PipelineKey& k, D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) const {
    d.pRootSignature = root_.Get();
    FillBlend(k, d.BlendState);
    d.SampleMask = UINT_MAX;
    FillRasterizer(k, d.RasterizerState);
    FillDepthStencil(k, d.DepthStencilState);
    d.IBStripCutValue = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE(k.strip_cut);
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE(k.topology);
    for (uint32_t i = 0; i < 4; i++) {
        d.RTVFormats[i] = DXGI_FORMAT(k.rt_formats[i]);
        if (k.rt_formats[i]) d.NumRenderTargets = i + 1;
    }
    if (k.motion) {
        for (uint32_t i = d.NumRenderTargets; i < kMotionTarget; i++) d.RTVFormats[i] = kNullRtvFormat;
        d.RTVFormats[kMotionTarget] = DXGI_FORMAT(k.motion);
        d.NumRenderTargets = kMotionTarget + 1;
    }
    d.DSVFormat = DXGI_FORMAT(k.ds_format);
    d.SampleDesc.Count = k.samples;
    if (k.stream_out) d.StreamOutput = RayOutput(k.stream_out);
}

// Recorded pipelines

// a pipeline as a draw asked for it: its shaders by code hash, and their options
struct ListedPipeline {
    uint64_t vs_shader = 0;
    uint64_t ps_shader = 0;  // 0 none
    ShaderOptions vs_opt;
    ShaderOptions ps_opt;
    PipelineKey key;  // vs and ps 0, the DXIL's hashes once built
};
static_assert(sizeof(ListedPipeline) == 16 + 2 * sizeof(ShaderOptions) + sizeof(PipelineKey), "written as bytes");

// pipeline_list.bin: the header, then whole entries
constexpr uint32_t kPipelineListHeader[2] = {0x344C5058, sizeof(ListedPipeline)};

// a cut off entry dropped
std::vector<ListedPipeline> ParsePipelineList(const char* bytes, size_t size) {
    std::vector<ListedPipeline> entries;
    constexpr size_t kHeader = sizeof(kPipelineListHeader);
    if (!bytes || size < kHeader || std::memcmp(bytes, kPipelineListHeader, kHeader) != 0) return entries;
    entries.resize((size - kHeader) / sizeof(ListedPipeline));
    std::memcpy(entries.data(), bytes + kHeader, entries.size() * sizeof(ListedPipeline));
    return entries;
}

// the recorded list every build makes as its shaders are created, version.rc's PIPELINE_LIST
const std::vector<ListedPipeline>& BuiltInPipelines() {
    static const std::vector<ListedPipeline> list = [] {
        HRSRC res = FindResourceW(nullptr, L"PIPELINE_LIST", MAKEINTRESOURCEW(10));
        HGLOBAL data = res ? LoadResource(nullptr, res) : nullptr;
        const char* bytes = data ? static_cast<const char*>(LockResource(data)) : nullptr;
        return ParsePipelineList(bytes, res ? SizeofResource(nullptr, res) : 0);
    }();
    return list;
}

std::filesystem::path PipelineListPath() { return app::ExeDir() / "pipeline_list.bin"; }

// the built in list and every pipeline the player's own runs recorded beside the exe, each once; read before the
// recorder rewrites that file
const std::vector<ListedPipeline>& ListedEntries() {
    static const std::vector<ListedPipeline> list = [] {
        std::vector<char> file = ReadWhole(PipelineListPath());
        std::vector<ListedPipeline> merged = BuiltInPipelines();
        std::vector<ListedPipeline> recorded = ParsePipelineList(file.data(), file.size());
        merged.insert(merged.end(), recorded.begin(), recorded.end());
        std::unordered_set<uint64_t> seen;
        std::erase_if(merged, [&](const ListedPipeline& e) { return !seen.insert(Hash64(&e, sizeof(e))).second; });
        return merged;
    }();
    return list;
}

// what pipeline_list.bin holds so far, started from the built in list
struct ListRecorder {
    std::ofstream out;
    std::unordered_set<uint64_t> recorded;
};

ListRecorder OpenRecorder() {
    const std::vector<ListedPipeline>& earlier = ListedEntries();
    ListRecorder r;
    r.out.open(PipelineListPath(), std::ios::binary | std::ios::trunc);
    r.out.write(reinterpret_cast<const char*>(kPipelineListHeader), sizeof(kPipelineListHeader));
    for (const ListedPipeline& e : earlier) {
        r.recorded.insert(Hash64(&e, sizeof(e)));
        r.out.write(reinterpret_cast<const char*>(&e), sizeof(e));
    }
    r.out.flush();
    return r;
}

// every pipeline a draw asks for, added to pipeline_list.bin beside the exe across runs; copied over
// src/d3d/pipeline_list.bin to ship it; once per entry
void WriteRecorded(const ListedPipeline& e) {
    static ListRecorder r = OpenRecorder();
    if (!r.recorded.insert(Hash64(&e, sizeof(e))).second) return;
    r.out.write(reinterpret_cast<const char*>(&e), sizeof(e));
    r.out.flush();
}

void RecordPipeline(const PipelineKey& k, const Variant& vs, const Variant* ps) {
    static std::unordered_set<uint64_t> seen;  // this run's keys, so a pipeline drawn again costs one lookup
    if (!seen.insert(Hash64(&k, sizeof(k))).second) return;
    ListedPipeline e;
    e.vs_shader = vs.source->hash;
    e.vs_opt = vs.opt;
    if (ps) {
        e.ps_shader = ps->source->hash;
        e.ps_opt = ps->opt;
    }
    e.key = k;
    e.key.vs = 0;
    e.key.ps = 0;
    e.key.samples = 0;  // made at the current MSAA
    WriteRecorded(e);
}

// a shader's microcode, the title's or the disc's
struct ListedCode {
    ShaderStage stage = ShaderStage::Vertex;
    const uint32_t* code = nullptr;
    size_t dwords = 0;
};

// Direct3D 11 and Vulkan draw motion only with TAA or MOTION BLUR, Vulkan also with FSR and frame generation
bool TargetMotion(ShaderTarget target) {
    bool spirv_motion = target == ShaderTarget::Spirv && (sr::Get().fsr || sr::Get().frame_generation);
    return sr::Get().taa || sr::Get().motion_blur || spirv_motion;
}

// a recorded variant's options as target's draws ask for it; only Direct3D 12 binds samplers from the heap
ShaderOptions TargetOptions(ShaderOptions opt, ShaderTarget target) {
    if (target == ShaderTarget::Dxil) return opt;
    opt.sampler_heap = false;
    opt.motion = opt.motion && TargetMotion(target);
    return opt;
}

const wchar_t* TargetProfile(ShaderTarget target, ShaderStage stage) {
    if (target == ShaderTarget::Dxbc) return DxbcProfile(stage);
    return target == ShaderTarget::Spirv ? SpirvProfile(stage) : Profile(stage);
}

uint64_t ListedVariantKey(uint64_t hash, const ShaderOptions& opt, ShaderTarget target) {
    return Hash64(&target, sizeof(target), VariantKey(hash, opt));
}

// a recorded variant, built once however many entries share it
struct ListedVariant {
    std::once_flag once;
    ShaderInfo info;
    std::vector<uint8_t> code;  // empty when it failed
};
std::mutex g_listed_variants_lock;
std::unordered_map<uint64_t, std::unique_ptr<ListedVariant>> g_listed_variants;

// translated and compiled as a draw does it, so its code and hash match the draw's; opt already TargetOptions'
const ListedVariant& BuildListedVariant(uint64_t hash, const ListedCode& c, const ShaderOptions& opt,
                                        ShaderTarget target) {
    ListedVariant* v = nullptr;
    {
        std::lock_guard lock(g_listed_variants_lock);
        auto& slot = g_listed_variants[ListedVariantKey(hash, opt, target)];
        if (!slot) slot = std::make_unique<ListedVariant>();
        v = slot.get();
    }
    std::call_once(v->once, [&] {
        const wchar_t* profile = TargetProfile(target, c.stage);
        std::string hlsl = TranslateShader(c.stage, c.code, c.dwords, opt, v->info, target);
        if (!CompileHlsl(hlsl, profile, v->code, target)) {
            v->code.clear();
            return;
        }
        if (target == ShaderTarget::Dxil) KeepTranslation(VariantKey(hash, opt), v->info, KeyHlsl(hlsl, profile));
    });
    return *v;
}

// Direct3D 12's: made with the live renderer, while it is this one
void MakeListedDxil(const ListedPipeline& e, const ListedCode& vs_code, const ListedCode* ps_code) {
    {
        std::shared_lock lock(g_d3d12_lock);
        if (!g_d3d12) return;
    }
    const ListedVariant& vs = BuildListedVariant(e.vs_shader, vs_code, e.vs_opt, ShaderTarget::Dxil);
    const ListedVariant* ps = nullptr;
    if (ps_code) ps = &BuildListedVariant(e.ps_shader, *ps_code, e.ps_opt, ShaderTarget::Dxil);
    if (vs.code.empty() || (ps && ps->code.empty())) return;
    PipelineKey k = e.key;
    k.vs = Hash64(vs.code.data(), vs.code.size());
    k.ps = ps ? Hash64(ps->code.data(), ps->code.size()) : 0;
    D3D12_SHADER_BYTECODE ps_bytes{};
    if (ps) ps_bytes = {ps->code.data(), ps->code.size()};
    std::shared_lock lock(g_d3d12_lock);
    if (g_d3d12) g_d3d12->MakeListed(k, {vs.code.data(), vs.code.size()}, ps_bytes);
}

// the entry's state as Vulkan's draws key it: a colour slot only where the pixel shader writes it
ListedState VulkanState(const PipelineKey& k, const ShaderInfo& ps, bool motion) {
    ListedState s;
    for (uint32_t i = 0; i < 4; i++) {
        bool written = (ps.exports >> i & 1) && Bits(k.color_mask, 4 * i, 4);
        s.rt_formats[i] = written ? k.rt_formats[i] : 0;
    }
    s.depth = k.ds_format != 0;
    s.motion = k.motion && motion;
    s.title_samples = k.title_samples;
    std::copy(std::begin(k.blend), std::end(k.blend), s.blend);
    s.color_mask = k.color_mask;
    s.color_control = k.color_control;
    s.su_mode = k.su_mode;
    s.topology = k.topology;
    return s;
}

// Direct3D 11's and Vulkan's: the entry's variants into target's shader cache as their draws ask for them; Direct3D
// 11's state objects left to a first draw as they cost the driver little, Vulkan's pipelines made into its pipeline
// cache as Direct3D 12's are. RTAO's streamed out draws wait for their first draw, and motion is drawn only with TAA
// or, on Vulkan, FSR and frame generation
void CompileListed(const ListedPipeline& e, const ListedCode& vs_code, const ListedCode* ps_code, ShaderTarget target) {
    if (e.key.stream_out) return;
    const ListedVariant& vs = BuildListedVariant(e.vs_shader, vs_code, TargetOptions(e.vs_opt, target), target);
    const ListedVariant* ps = nullptr;
    if (ps_code) ps = &BuildListedVariant(e.ps_shader, *ps_code, TargetOptions(e.ps_opt, target), target);
    if (vs.code.empty() || (ps && ps->code.empty()) || target != ShaderTarget::Spirv) return;
    ShaderInfo ps_info = ps ? ps->info : ShaderInfo{};
    MakeListedVulkan(VulkanState(e.key, ps_info, TargetMotion(target)), vs.code, ps ? &ps->code : nullptr);
}

void BuildListed(const ListedPipeline& e, const ListedCode& vs_code, const ListedCode* ps_code, ShaderTarget target) {
    if (target == ShaderTarget::Dxil) {
        MakeListedDxil(e, vs_code, ps_code);
    } else {
        CompileListed(e, vs_code, ps_code, target);
    }
}

// on a build thread; false when the cache made it at Init or another entry did
bool D3D12Backend::MakeListed(const PipelineKey& recorded, D3D12_SHADER_BYTECODE vs, D3D12_SHADER_BYTECODE ps) {
    PipelineKey k = recorded;
    k.samples = HostSamples(recorded.title_samples);
    uint64_t key = Hash64(&k, sizeof(k));
    if (cached_keys_.count(key)) return false;
    {
        std::lock_guard lock(listed_lock_);
        if (!listed_.insert(key).second) return false;
    }
    BuiltPipeline b{k, vs, ps};
    b.pso = MakePipeline(b);
    if (!b.pso) return false;
    StorePipeline(k, vs, ps, b.pso.Get());
    std::lock_guard lock(built_lock_);
    built_.push_back(std::move(b));
    built_ready_.store(true, std::memory_order_release);
    return true;
}

// the shaders known so far and which recorded pipelines use each; none are made before the first loading screen
struct ListedShaders {
    std::unordered_map<uint64_t, ListedCode> code;  // by Shader::hash
    std::unordered_map<uint64_t, std::vector<size_t>> uses;
    std::vector<bool> queued;
    std::unordered_set<uint64_t> variants_queued;  // by ListedVariantKey
    bool started = false;
    bool live = false;  // a renderer listed for
    ShaderTarget target = ShaderTarget::Dxil;  // its compiler
};
std::mutex g_listed_lock;
std::atomic<uint32_t> g_listed_queued{0};
std::atomic<uint32_t> g_listed_done{0};
std::atomic<uint32_t> g_listed_generation{0};  // a build queued for a renderer gone since is left out

ListedShaders& Listed() {
    static ListedShaders l = [] {
        ListedShaders made;
        const std::vector<ListedPipeline>& list = ListedEntries();
        made.queued.resize(list.size());
        for (size_t i = 0; i < list.size(); i++) {
            made.uses[list[i].vs_shader].push_back(i);
            if (list[i].ps_shader) made.uses[list[i].ps_shader].push_back(i);
        }
        return made;
    }();
    return l;
}

const ListedCode* FindCode(const ListedShaders& l, uint64_t hash) {
    auto it = l.code.find(hash);
    return it == l.code.end() ? nullptr : &it->second;
}

// on a build thread, so the entries sharing it find it built
void QueueVariant(ListedShaders& l, uint64_t hash, const ShaderOptions& recorded) {
    const ListedCode* c = FindCode(l, hash);
    ShaderOptions opt = TargetOptions(recorded, l.target);
    if (!l.variants_queued.insert(ListedVariantKey(hash, opt, l.target)).second) return;
    g_listed_queued++;
    Post([hash, c, opt, target = l.target, generation = g_listed_generation.load()] {
        if (generation == g_listed_generation) BuildListedVariant(hash, *c, opt, target);
        g_listed_done++;
    });
}

// an entry's variants not queued yet, once both its shaders are known; RTAO's streamed out draws wait for a draw
// outside Direct3D 12
void QueueVariants(ListedShaders& l, size_t i) {
    const ListedPipeline& e = ListedEntries()[i];
    bool known = FindCode(l, e.vs_shader) && (!e.ps_shader || FindCode(l, e.ps_shader));
    if (l.queued[i] || !known || (e.key.stream_out && l.target != ShaderTarget::Dxil)) return;
    QueueVariant(l, e.vs_shader, e.vs_opt);
    if (e.ps_shader) QueueVariant(l, e.ps_shader, e.ps_opt);
}

// on a build thread once both its shaders are known, behind its variants
void QueueEntry(ListedShaders& l, size_t i) {
    const ListedPipeline& e = ListedEntries()[i];
    const ListedCode* vs = FindCode(l, e.vs_shader);
    const ListedCode* ps = e.ps_shader ? FindCode(l, e.ps_shader) : nullptr;
    if (l.queued[i] || !vs || (e.ps_shader && !ps)) return;
    QueueVariants(l, i);
    l.queued[i] = true;
    g_listed_queued++;
    Post([&e, vs, ps, target = l.target, generation = g_listed_generation.load()] {
        if (generation == g_listed_generation) BuildListed(e, *vs, ps, target);
        g_listed_done++;
    });
}

// every variant ahead of every pipeline, so a pipeline seldom waits on another thread's compile
void QueueAll(ListedShaders& l) {
    for (size_t i = 0; i < l.queued.size(); i++) QueueVariants(l, i);
    for (size_t i = 0; i < l.queued.size(); i++) QueueEntry(l, i);
}

ID3D12PipelineState* D3D12Backend::EnsurePipeline(const PipelineKey& k, const Variant& vs, const Variant* ps) {
    Lane& lane = L();
    if (lane.last_pso && std::memcmp(&k, &lane.last_key, sizeof(k)) == 0) return lane.last_pso;
    lane.last_key = k;
    uint64_t key = Hash64(&k, sizeof(k));
    auto kept = lane.pipelines.find(key);
    if (kept != lane.pipelines.end()) {
        lane.last_pso = kept->second;
        return lane.last_pso;
    }
    std::lock_guard lock(shared_lock_);
    lane.last_pso = FindPipeline(k, vs, ps);
    // a pipeline still building comes back null, so it is looked for again
    if (lane.last_pso) lane.pipelines.emplace(key, lane.last_pso);
    return lane.last_pso;
}

ID3D12PipelineState* D3D12Backend::FindPipeline(const PipelineKey& k, const Variant& vs, const Variant* ps) {
    RecordPipeline(k, vs, ps);
    if (built_ready_.load(std::memory_order_acquire)) TakeBuilt();
    uint64_t key = Hash64(&k, sizeof(k));
    auto it = pipelines_.find(key);
    if (it != pipelines_.end()) return it->second.Get();
    BuiltPipeline b{k, {vs.dxil.data(), vs.dxil.size()}};
    if (ps) b.ps = {ps->dxil.data(), ps->dxil.size()};
    if (Async()) {
        if (building_.insert(key).second) BuildPipeline(b);
        return nullptr;
    }
    g_perf.pipelines++;
    b.pso = MakePipeline(b);
    if (b.pso) {
        Post([this, b] {
            // the cache file goes with the renderer
            std::shared_lock lock(g_d3d12_lock);
            if (g_d3d12 == this) StorePipeline(b.key, b.vs, b.ps, b.pso.Get());
        });
    }
    pipelines_[key] = b.pso;
    return b.pso.Get();
}

// any thread
ComPtr<ID3D12PipelineState> D3D12Backend::MakePipeline(const BuiltPipeline& b) const {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    FillPipelineDesc(b.key, d);
    d.VS = b.vs;
    d.PS = b.ps;
    ComPtr<ID3D12PipelineState> pso;
    if (FAILED(dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso)))) {
        LOGE("D3D12: pipeline %016llx failed", static_cast<unsigned long long>(Hash64(&b.key, sizeof(b.key))));
    }
    return pso;
}

// made and written to the cache on a build thread, its draws skipped until then; ahead of the queued shaders, as
// its own are built and it is all its draws still wait for
void D3D12Backend::BuildPipeline(BuiltPipeline b) {
    g_perf.pipelines++;
    Post([this, b]() mutable {
        // the cache file goes with the renderer
        std::shared_lock lock(g_d3d12_lock);
        if (g_d3d12 != this) return;
        b.pso = MakePipeline(b);
        if (b.pso) StorePipeline(b.key, b.vs, b.ps, b.pso.Get());
        std::lock_guard built(built_lock_);
        built_.push_back(std::move(b));
        built_ready_.store(true, std::memory_order_release);
    }, true);
}

// what the build threads made and wrote to the cache, kept on the render thread
void D3D12Backend::TakeBuilt() {
    std::lock_guard lock(built_lock_);
    built_ready_ = false;
    for (BuiltPipeline& b : built_) {
        uint64_t key = Hash64(&b.key, sizeof(b.key));
        building_.erase(key);
        // a recorded pipeline and a draw's may both be made; the first stays
        pipelines_.try_emplace(key, std::move(b.pso));
    }
    built_.clear();
}

ID3D12PipelineState* D3D12Backend::EnsureResolvePipeline(DXGI_FORMAT rtv, bool ms, bool filter) {
    uint64_t key = uint64_t(rtv) << 2 | uint64_t(filter) << 1 | ms;
    auto& pso = resolve_pipelines_[key];
    if (pso) return pso.Get();
    std::string src = std::string("#define MS ") + (ms ? "1" : "0") + "\n#define FILTER " + (filter ? "1" : "0") + "\n" +
                      kResolveHlsl;
    std::vector<uint8_t> vs;
    std::vector<uint8_t> ps;
    if (!CompileHlsl("#define vs main\n" + src, L"vs_6_0", vs)) return nullptr;
    if (!CompileHlsl("#define ps main\n" + src, L"ps_6_0", ps)) return nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_.Get();
    d.VS = {vs.data(), vs.size()};
    d.PS = {ps.data(), ps.size()};
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = rtv;
    d.SampleDesc.Count = 1;
    dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso));
    return pso.Get();
}

// Textures

// change detection over large spans: four lanes run side by side instead of one multiply chain
uint64_t SpanHash(const void* data, size_t n, uint64_t seed) {
    constexpr uint64_t kMul = 0x9E3779B97F4A7C15ull;
    constexpr size_t kLanes = 4;
    auto* p = static_cast<const uint8_t*>(data);
    uint64_t h[kLanes] = {seed, seed + 1, seed + 2, seed + 3};
    size_t i = 0;
    for (; i + kLanes * 8 <= n; i += kLanes * 8) {
        for (size_t k = 0; k < kLanes; k++) {
            uint64_t v;
            std::memcpy(&v, p + i + k * 8, 8);
            h[k] = (h[k] ^ v) * kMul;
            h[k] ^= h[k] >> 29;
        }
    }
    return Hash64(h, sizeof(h), Hash64(p + i, n - i, n));
}

// the guest bytes a texture covers, levels and faces included, as address and size
template <class F>
void EachSpan(const xenos::TextureFetch& t, const std::vector<xenos::Level>& levels, F f) {
    const xenos::FormatInfo& fi = xenos::Info(t.format);
    uint32_t last = 0;
    for (const xenos::Level& l : levels) {
        if (std::exchange(last, l.address) == l.address) continue;  // the packed tail is one tile
        uint64_t bytes = uint64_t(l.pitch_blocks) * l.rows_blocks * fi.bytes;
        uint64_t total = l.face_stride ? uint64_t(l.face_stride) * (t.depth - 1) + bytes : bytes;
        f(l.address, uint32_t(std::min<uint64_t>(total, UINT32_MAX - l.address)));
    }
}

uint64_t GuestHash(const xenos::TextureFetch& t, const std::vector<xenos::Level>& levels) {
    uint64_t h = 0;
    EachSpan(t, levels, [&](uint32_t address, uint32_t size) { h = SpanHash(Guest(address), size, h); });
    return h;
}

// checks a texture's bytes hold before its pages are watched for writes: well past a 15 fps video even at 2000 fps
constexpr uint32_t kWatchAfter = 240;

uint32_t PhysicalOf(uint32_t address) { return address & (mem::kPhysicalSize - 1); }

uint64_t PageWrites(const Texture& tex) {
    uint64_t sum = 0;
    EachSpan(tex.guest, tex.guest_levels, [&](uint32_t address, uint32_t size) {
        sum += mem::WriteSum(PhysicalOf(address), size);
    });
    return sum;
}

// nothing wrote a watched texture's pages since it was watched; a write ends the watch
bool Unwritten(Texture& tex) {
    if (!tex.watched) return false;
    uint64_t writes = mem::Writes();
    if (writes == tex.writes_seen) return true;
    if (PageWrites(tex) != tex.write_sum) {
        tex.watched = false;
        tex.stable = 0;
        return false;
    }
    tex.writes_seen = writes;
    return true;
}

// counts before protection: a write that lands after the hash that follows still moves them
bool WatchPages(Texture& tex) {
    tex.writes_seen = mem::Writes();
    tex.write_sum = PageWrites(tex);
    bool ok = true;
    EachSpan(tex.guest, tex.guest_levels, [&](uint32_t address, uint32_t size) {
        ok = ok && mem::Watch(PhysicalOf(address), size);
    });
    tex.watched = ok;
    return ok;
}

DXGI_FORMAT HostTextureFormat(const xenos::TextureFetch& t) {
    const xenos::FormatInfo& fi = xenos::Info(t.format);
    bool is_signed = std::any_of(std::begin(t.sign), std::end(t.sign), [](xenos::Sign s) {
        return s == xenos::Sign::Signed;
    });
    return is_signed && fi.host_signed != DXGI_FORMAT_UNKNOWN ? fi.host_signed : fi.host;
}

// a committed resource per texture cost ~0.25 ms on the render thread, hundreds a frame while the title streams
constexpr uint64_t kTextureHeapSize = 128ull << 20;

ComPtr<ID3D12Resource> D3D12Backend::PlaceTexture(const D3D12_RESOURCE_DESC& d, D3D12_RESOURCE_STATES state) {
    ComPtr<ID3D12Resource> res;
    D3D12_RESOURCE_ALLOCATION_INFO info = dev_->GetResourceAllocationInfo(0, 1, &d);
    if (info.SizeInBytes > kTextureHeapSize) {
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&res));
        return res;
    }
    uint64_t at = (texture_heap_used_ + info.Alignment - 1) & ~(info.Alignment - 1);
    if (texture_heaps_.empty() || at + info.SizeInBytes > kTextureHeapSize) {
        D3D12_HEAP_DESC hd{kTextureHeapSize, {D3D12_HEAP_TYPE_DEFAULT}, 0, D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES};
        ComPtr<ID3D12Heap> heap;
        if (FAILED(dev_->CreateHeap(&hd, IID_PPV_ARGS(&heap)))) return res;
        texture_heaps_.push_back(heap);
        at = 0;
    }
    if (FAILED(dev_->CreatePlacedResource(texture_heaps_.back().Get(), at, &d, state, nullptr, IID_PPV_ARGS(&res)))) {
        return res;
    }
    texture_heap_used_ = at + info.SizeInBytes;
    return res;
}

Texture* D3D12Backend::EnsureTexture(const xenos::TextureFetch& t) {
    if (!t.base || xenos::Info(t.format).convert == xenos::Convert::Unsupported) return nullptr;
    std::vector<xenos::Level> levels = xenos::Levels(t);
    if (levels.empty()) return nullptr;
    uint64_t key = Hash64(&levels[0], levels.size() * sizeof(xenos::Level),
                          uint64_t(t.format) | uint64_t(t.dimension) << 8 | uint64_t(t.depth) << 16 |
                              uint64_t(HostTextureFormat(t)) << 32);
    Texture& tex = textures_[key];
    if (!tex.res) {
        bool volume = t.dimension == xenos::Dimension::D3;
        tex.format = HostTextureFormat(t);
        tex.levels = uint32_t(levels.size());
        // block compressed textures are whole blocks on the host
        uint32_t block = xenos::Info(t.format).host_block;
        uint32_t w = (t.width + block - 1) / block * block;
        uint32_t h = (t.height + block - 1) / block * block;
        D3D12_RESOURCE_DESC d = TextureDesc(tex.format, w, h, t.depth, tex.levels, volume);
        tex.state = D3D12_RESOURCE_STATE_COPY_DEST;
        tex.res = PlaceTexture(d, tex.state);
        if (!tex.res) {
            textures_.erase(key);
            return nullptr;
        }
        tex.checked = ~0ull;
        tex.guest = t;
        tex.guest_levels = levels;
    }
    if (tex.checked != presents_) {
        tex.checked = presents_;
        if (!Unwritten(tex)) CheckBytes(tex, t, levels);
    }
    if (tex.pack_gen != texturedumper::Generation()) LatchPackKey(tex, t);
    if (tex.pack_key) LatchPackImage(tex);
    return &tex;
}

// after new bytes or a texture setting change: the name the pack and the dumps know the bytes by
void D3D12Backend::LatchPackKey(Texture& tex, const xenos::TextureFetch& t) {
    tex.pack_gen = texturedumper::Generation();
    tex.swap = nullptr;
    tex.pack_key = 0;
    if (!texturedumper::Covers(t, tex.format)) return;
    std::vector<xenos::Level> levels = xenos::Levels(t);
    texturedumper::Image img{tex.format, t.width, t.height, std::vector<texturedumper::Level>(1)};
    xenos::LoadLevel(Guest(0), t, levels[0], 0, img.levels[0].px, img.levels[0].pitch);
    uint64_t key = texturedumper::Key(t, img.levels[0]);
    if (texturedumper::WantsDump(key)) {
        img.levels.resize(levels.size());
        for (size_t l = 1; l < levels.size(); l++) {
            xenos::LoadLevel(Guest(0), t, levels[l], 0, img.levels[l].px, img.levels[l].pitch);
        }
        texturedumper::Dump(key, std::move(img));
    }
    // dumping alone keys the bytes too: the pack image is not drawn then
    if (texturedumper::Replacing()) tex.pack_key = key;
}

// the pack image for the texture's bytes once it has loaded; textures with the same bytes share its GPU copy
void D3D12Backend::LatchPackImage(Texture& tex) {
    auto it = pack_textures_.find(tex.pack_key);
    if (it == pack_textures_.end()) {
        texturedumper::Image img;
        texturedumper::Lookup got = texturedumper::Take(tex.pack_key, img);
        if (got == texturedumper::Lookup::Loading) return;
        if (got == texturedumper::Lookup::None) {
            tex.pack_key = 0;
            return;
        }
        it = pack_textures_.try_emplace(tex.pack_key).first;
        CreatePackTexture(it->second, img);
    }
    if (it->second.res) tex.swap = &it->second;
    tex.pack_key = 0;
}

void D3D12Backend::CreatePackTexture(Texture& r, const texturedumper::Image& img) {
    r.format = img.format;
    r.levels = uint32_t(img.levels.size());
    D3D12_RESOURCE_DESC d = TextureDesc(r.format, img.width, img.height, 1, r.levels);
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    r.state = D3D12_RESOURCE_STATE_COPY_DEST;
    if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, r.state, nullptr, IID_PPV_ARGS(&r.res)))) {
        LOGE("texture pack: a %ux%u image could not be made", img.width, img.height);
        return;
    }
    for (uint32_t l = 0; l < r.levels; l++) UploadRows(r.res.Get(), l, img.levels[l].px, img.levels[l].pitch);
}

// the pack's files changed: each image is made again when next drawn; Generation moved on, so every texture lets go
// of its old copy before it draws
void D3D12Backend::ReleasePackTextures() {
    for (auto& [key, pack] : pack_textures_) CurrentFrame().garbage.push_back(pack.res);
    pack_textures_.clear();
    texture_views_.clear();
    texture_view_resets_++;
}

// the bytes hashed again and uploaded when they changed; bytes that held long enough get their pages watched first, so
// the hash after it sees every write before it
void D3D12Backend::CheckBytes(Texture& tex, const xenos::TextureFetch& t, const std::vector<xenos::Level>& levels) {
    bool watching = false;
    if (tex.stable >= kWatchAfter) {
        watching = WatchPages(tex);
        if (!watching) tex.stable = 0;
    }
    uint64_t h = !watching && tex.hashed_for == presents_ ? NextHash(tex) : GuestHash(t, levels);
    if (h == tex.hash) {
        tex.stable++;
        return;
    }
    tex.hash = h;
    tex.stable = 0;
    UploadTexture(tex, t);
    tex.pack_gen = 0;
}

// a texture's hash ahead, unless another thread took it
void TakeHash(Texture& tex) {
    uint32_t waiting = kHashWaiting;
    if (!tex.next_state.compare_exchange_strong(waiting, kHashTaken)) return;
    tex.next_hash = GuestHash(tex.guest, tex.guest_levels);
    tex.next_state.store(kHashDone, std::memory_order_release);
}

// the hash ahead of a texture the render thread wants now: hashed here, or waited for if a pool thread is on it
uint64_t D3D12Backend::NextHash(Texture& tex) {
    TakeHash(tex);
    while (tex.next_state.load(std::memory_order_acquire) != kHashDone) std::this_thread::yield();
    return tex.next_hash;
}

// the textures this frame bound are hashed for the next on the pool threads while the render thread goes on, as
// most are bound again
void D3D12Backend::HashAhead() {
    pool_.Wait();
    hash_ahead_.clear();
    for (auto& [fetch, tex] : frame_textures_) {
        if (!tex || tex->hashed_for == presents_ || Unwritten(*tex)) continue;
        tex->hashed_for = presents_;
        tex->next_state.store(kHashWaiting, std::memory_order_relaxed);
        hash_ahead_.push_back(tex);
    }
    pool_.Start(hash_ahead_.size(), hash_job_);
}

// EnsureTexture once per fetch constant and frame
Texture* D3D12Backend::FrameTexture(const uint32_t fetch[6], const xenos::TextureFetch& t) {
    std::array<uint32_t, 6> key;
    std::copy(fetch, fetch + 6, key.begin());
    if (!OnRenderThread()) {
        auto made = frame_textures_.find(key);
        return made != frame_textures_.end() ? made->second : nullptr;
    }
    auto [it, added] = frame_textures_.try_emplace(key, nullptr);
    if (added) it->second = EnsureTexture(t);
    return it->second;
}

// a level's slice into plane z of an upload footprint
void CopyRows(const std::vector<uint8_t>& rows, uint32_t pitch, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& fp,
              UINT row_count, UINT64 row_size, uint32_t z, uint8_t* out) {
    for (UINT r = 0; r < row_count; r++) {
        size_t src = size_t(r) * pitch;
        if (src + row_size > rows.size()) break;
        std::memcpy(out + (size_t(z) * row_count + r) * fp.Footprint.RowPitch, rows.data() + src, size_t(row_size));
    }
}

// each level of each face or array slice is a subresource; a volume's slices are planes of one
void D3D12Backend::UploadTexture(Texture& tex, const xenos::TextureFetch& t) {
    std::vector<xenos::Level> levels = xenos::Levels(t);
    bool volume = t.dimension == xenos::Dimension::D3;
    uint32_t faces = volume ? 1 : t.depth;
    Transition(tex.res.Get(), tex.state, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_RESOURCE_DESC desc = tex.res->GetDesc();
    std::vector<uint8_t> rows;
    tex.flags = 0;
    g_perf.tex_uploads++;
    for (uint32_t face = 0; face < faces; face++) {
        for (uint32_t l = 0; l < levels.size(); l++) {
            uint32_t sub = l + face * tex.levels;
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
            UINT row_count;
            UINT64 row_size;
            UINT64 total;
            dev_->GetCopyableFootprints(&desc, sub, 1, 0, &fp, &row_count, &row_size, &total);
            Alloc a = UploadTexels(total);
            g_perf.tex_bytes += total;
            uint32_t planes = volume ? fp.Footprint.Depth : 1;
            const uint8_t* memory = Guest(0);
            for (uint32_t z = 0; z < planes; z++) {
                uint32_t pitch = 0;
                xenos::LoadLevel(memory, t, levels[l], volume ? z : face, rows, pitch);
                if (ext_) ext_->Decoded(t, volume ? z : face, l, rows, pitch, tex.flags);
                CopyRows(rows, pitch, fp, row_count, row_size, z, a.cpu);
            }
            fp.Offset = a.offset;
            D3D12_TEXTURE_COPY_LOCATION dst{tex.res.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
            dst.SubresourceIndex = sub;
            D3D12_TEXTURE_COPY_LOCATION src{a.res, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
            src.PlacedFootprint = fp;
            L().cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }
    }
}

// one 2D subresource from host rows
void D3D12Backend::UploadRows(ID3D12Resource* res, uint32_t sub, const std::vector<uint8_t>& rows, uint32_t pitch) {
    D3D12_RESOURCE_DESC desc = res->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT row_count;
    UINT64 row_size;
    UINT64 total;
    dev_->GetCopyableFootprints(&desc, sub, 1, 0, &fp, &row_count, &row_size, &total);
    Alloc a = UploadTexels(total);
    CopyRows(rows, pitch, fp, row_count, row_size, 0, a.cpu);
    fp.Offset = a.offset;
    D3D12_TEXTURE_COPY_LOCATION dst{res, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    dst.SubresourceIndex = sub;
    D3D12_TEXTURE_COPY_LOCATION src{a.res, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    src.PlacedFootprint = fp;
    L().cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
}

// the fetch constant's swizzle numbers components as D3D12's component mapping does: 0 to 3, 4 zero, 5 one
UINT ComponentMapping(const xenos::TextureFetch& t) {
    return D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(t.swizzle[0], t.swizzle[1], t.swizzle[2], t.swizzle[3]);
}

// a 3D or stacked fetch whose fetch constant holds a 2D texture: one layer, sampled as 2D
bool FlatFetch(const TextureBinding& b, const xenos::TextureFetch& t) {
    return b.dimension == uint8_t(xenos::Dimension::D3) && t.dimension == xenos::Dimension::D2;
}

// the resolve a fetch reads in place of guest memory, null for none
Resolved* D3D12Backend::FindResolved(const xenos::TextureFetch& t, const TextureBinding& b, ShaderStage stage,
                                     uint32_t slot) {
    uint64_t key = 0;
    if (ext_) ext_->Sample(t.base, stage, slot, key);
    auto resolved = resolved_.find(ResolvedKey(t.base, key));
    if (resolved == resolved_.end()) return nullptr;
    // a block compressed fetch never reads a resolve: the address was reused since
    bool blocks = xenos::Info(t.format).block > 1 && resolved->second.copied != int32_t(t.format);
    bool cube = b.dimension == uint8_t(xenos::Dimension::Cube);
    bool fits = resolved->second.faces > 1 ? cube : b.dimension <= 1 || FlatFetch(b, t);
    return fits && !blocks ? &resolved->second : nullptr;
}

void ReadFetch(const State& s, uint32_t index, uint32_t out[6]) {
    for (uint32_t k = 0; k < 6; k++) out[k] = Be32(s.fetch + (index * 6 + k) * 4);
}

// which of the stage's fetches are flat (FlatFetch)
void FlatFetches(const State& s, const ShaderInfo& info, bool flat[32]) {
    for (uint32_t i = 0; i < info.textures.size() && i < 32; i++) {
        if (info.textures[i].dimension != uint8_t(xenos::Dimension::D3)) continue;
        uint32_t fetch[6];
        ReadFetch(s, info.textures[i].fetch, fetch);
        flat[i] = FlatFetch(info.textures[i], xenos::DecodeTextureFetch(fetch));
    }
}

// what the extension's Sampled makes of each texture the stage binds
void D3D12Backend::TexFlags(const State& s, const ShaderInfo& info, ShaderStage stage, uint8_t flags[32]) {
    for (uint32_t i = 0; i < info.textures.size() && i < 32; i++) {
        uint32_t fetch[6];
        ReadFetch(s, info.textures[i].fetch, fetch);
        xenos::TextureFetch t = xenos::DecodeTextureFetch(fetch);
        bool resolve = FindResolved(t, info.textures[i], stage, i) != nullptr;
        Texture* tex = resolve ? nullptr : EnsureTexture(t);
        ext_->Sampled(t, resolve, tex ? tex->flags : 0, flags[i]);
    }
}

// SHADOW FILTERING's and the cascades' flags on each depth resolve the pixel shader samples
void D3D12Backend::ShadowFlags(const State& s, const ShaderInfo& info, uint8_t flags[32]) {
    uint32_t filter = sr::Get().shadow_filter;
    uint8_t mode = filter == sr::kFilterPcss ? kShadowPcss : filter == sr::kFilterSoft ? kShadowSoft : 0;
    if (cascade_count_ && info.textures.size() <= kCascadeSlot) mode |= kShadowCascades;
    if (!mode) return;
    for (uint32_t i = 0; i < info.textures.size() && i < 32; i++) {
        uint32_t fetch[6];
        ReadFetch(s, info.textures[i].fetch, fetch);
        xenos::TextureFetch t = xenos::DecodeTextureFetch(fetch);
        bool depth = t.format == xenos::TexFormat::k_24_8 || t.format == xenos::TexFormat::k_24_8_FLOAT;
        if (depth && FindResolved(t, info.textures[i], ShaderStage::Pixel, i)) flags[i] |= mode;
    }
}

// the cascades the marker names, from the receivers' next draw on: their maps resolved before it, their rows in this
// frame's buffer
void D3D12Backend::TakeCascades(const SunCascades& c) {
    cascade_count_ = 0;
    float rows[kCascadeRows][4] = {};
    if (!c.count || !CascadeRows(c, rows)) return;
    uint32_t count = 0;
    for (; count < std::min(c.count, kSunCascades); count++) {
        auto map = resolved_.find(ResolvedKey(c.bases[count], 0));
        if (map == resolved_.end() || !map->second.res) break;
        Resolved& r = map->second;
        Transition(r.res.Get(), r.state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
        cascade_bases_[count] = c.bases[count];
    }
    rows[kCascadeRows - 1][0] = std::bit_cast<float>(count);
    uint32_t f = uint32_t(frame_ % kFrames);
    if (!cascade_rows_[f]) {
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC d = BufferDesc(sizeof(rows));
        HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                   nullptr, IID_PPV_ARGS(&cascade_rows_[f]));
        D3D12_RANGE none{0, 0};
        if (FAILED(hr) || FAILED(cascade_rows_[f]->Map(0, &none, reinterpret_cast<void**>(&cascade_mapped_[f])))) {
            cascade_rows_[f].Reset();
            return;
        }
    }
    std::memcpy(cascade_mapped_[f], rows, sizeof(rows));
    cascade_count_ = count;
    Unbind();
}

// a pixel table's cascade rows and maps, null views past the cascades drawn
void D3D12Backend::CascadeViews(uint32_t table) {
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = DXGI_FORMAT_UNKNOWN;
    v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Buffer.NumElements = kCascadeRows;
    v.Buffer.StructureByteStride = 16;
    dev_->CreateShaderResourceView(cascade_rows_[frame_ % kFrames].Get(), &v, ViewCpu(table + kCascadeSlot));
    for (uint32_t i = 0; i < kSunCascades; i++) {
        auto map = i < cascade_count_ ? resolved_.find(ResolvedKey(cascade_bases_[i], 0)) : resolved_.end();
        Resolved* r = map != resolved_.end() ? &map->second : nullptr;
        ShaderView(r ? r->res.Get() : nullptr, r ? r->format : DXGI_FORMAT_UNKNOWN, table + kCascadeSlot + 1 + i);
    }
}

// a texture view's slot in texture_view_heap_, made the first time any lane wants it
uint32_t D3D12Backend::MakeTextureView(const ViewKey& key, const D3D12_SHADER_RESOURCE_VIEW_DESC& v) {
    std::lock_guard lock(shared_lock_);
    if (texture_views_.size() >= kTextureViews) {
        static bool logged = false;
        if (!std::exchange(logged, true)) LOGR("D3D12: %u texture views made, starting over", kTextureViews);
        texture_views_.clear();
        texture_view_resets_++;
    }
    Lane& lane = L();
    if (lane.view_resets != texture_view_resets_) {
        lane.texture_views.clear();
        lane.view_resets = texture_view_resets_;
    }
    auto [view, added] = texture_views_.try_emplace(key, uint32_t(texture_views_.size()));
    if (added) {
        ID3D12Resource* res = key.fits ? key.tex->res.Get() : nullptr;
        dev_->CreateShaderResourceView(res, &v, TextureView(view->second));
    }
    lane.texture_views.emplace(key, view->second);
    return view->second;
}

Shown D3D12Backend::FillTextureView(const TextureBinding& b, const uint32_t fetch[6], D3D12_CPU_DESCRIPTOR_HANDLE at,
                                    ShaderStage stage, uint32_t slot) {
    xenos::TextureFetch t = xenos::DecodeTextureFetch(fetch);
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Shader4ComponentMapping = ComponentMapping(t);
    if (Resolved* found = FindResolved(t, b, stage, slot)) {
        Resolved& r = *found;
        Transition(r.res.Get(), r.state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
        v.Format = r.format;
        v.ViewDimension = r.faces > 1 ? D3D12_SRV_DIMENSION_TEXTURECUBE : D3D12_SRV_DIMENSION_TEXTURE2D;
        if (r.faces > 1) {
            v.TextureCube.MipLevels = 1;
        } else {
            v.Texture2D.MipLevels = 1;
        }
        dev_->CreateShaderResourceView(r.res.Get(), &v, at);
        return {r.res.Get(), &r.state};
    }
    Texture* tex = FrameTexture(fetch, t);
    if (tex && tex->swap) tex = tex->swap;
    v.Format = tex ? tex->format : DXGI_FORMAT_R8G8B8A8_UNORM;
    bool flat = FlatFetch(b, t);
    switch (flat ? uint8_t(xenos::Dimension::D2) : b.dimension) {
        case 2:
            v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
            v.Texture3D.MipLevels = tex ? tex->levels : 1;
            break;
        case 3:
            v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
            v.TextureCube.MipLevels = tex ? tex->levels : 1;
            break;
        default:
            v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            v.Texture2D.MipLevels = tex ? tex->levels : 1;
            break;
    }
    // a fetch whose texture the host cannot hold reads zero, as does a dimension the texture lacks
    bool fits = tex && (b.dimension != 3 || t.dimension == xenos::Dimension::Cube) &&
                (b.dimension != 2 || t.dimension == xenos::Dimension::D3 || flat);
    if (fits) Transition(tex->res.Get(), tex->state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    // made once, copied after
    ViewKey key{tex, uint32_t(b.dimension), v.Shader4ComponentMapping, fits};
    Lane& lane = L();
    if (lane.view_resets != texture_view_resets_) {
        lane.texture_views.clear();
        lane.view_resets = texture_view_resets_;
    }
    auto kept = lane.texture_views.find(key);
    uint32_t view = kept != lane.texture_views.end() ? kept->second : MakeTextureView(key, v);
    dev_->CopyDescriptorsSimple(1, at, TextureView(view), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    if (!fits) return {};
    return {tex->res.Get(), &tex->state};
}

// the fetch constant's filters, overridden by the instruction's where it sets them
D3D12_SAMPLER_DESC D3D12Backend::SamplerDesc(const TextureBinding& b, const uint32_t fetch[6]) const {
    xenos::TextureFetch t = xenos::DecodeTextureFetch(fetch);
    uint32_t mag = b.mag != kFilterFromFetch ? b.mag : t.mag_filter;
    uint32_t min = b.min != kFilterFromFetch ? b.min : t.min_filter;
    uint32_t mip = b.mip != kFilterFromFetch ? b.mip : t.mip_filter;
    // the setting, on linear mipped textures only: depth maps and resolves keep their own filter
    bool mipped = t.mip_base && t.mip_max && mip != 2;
    // 0 off, else 2 to 16 as a level of 2 to 5
    uint32_t level = std::min<uint32_t>(std::bit_width(std::max(app::Get().aniso, 1u)), 5);
    uint32_t aniso = (min & 1) && mipped ? level : 0;
    D3D12_SAMPLER_DESC d{};
    if (aniso > 1) {
        d.Filter = D3D12_FILTER_ANISOTROPIC;
        d.MaxAnisotropy = 1u << (aniso - 1);
    } else {
        d.Filter = D3D12_ENCODE_BASIC_FILTER(min & 1 ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
                                             mag & 1 ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
                                             mip == 1 ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
                                             D3D12_FILTER_REDUCTION_TYPE_STANDARD);
    }
    d.AddressU = AddressMode(t.clamp[0]);
    d.AddressV = AddressMode(t.clamp[1]);
    d.AddressW = AddressMode(t.clamp[2]);
    // fetch dword 5 bits 0 and 1: black, white, then the two YCbCr blacks
    static constexpr float kBorders[4][4] = {{0, 0, 0, 0}, {1, 1, 1, 1}, {0.5f, 0, 0.5f, 0}, {0, 0.5f, 0.5f, 0}};
    const float(&border)[4] = kBorders[fetch[5] & 3];
    std::copy(std::begin(border), std::end(border), d.BorderColor);
    d.MipLODBias = t.lod_bias / 32.0f;
    d.MinLOD = float(t.mip_min);
    // the base map filter samples level mip_min alone
    d.MaxLOD = mip == 2 ? float(t.mip_min) + 0.25f : float(t.mip_max);
    return d;
}

// a full sampler heap waits for the GPU only while the next one is still in use
void D3D12Backend::NextSamplerHeap() {
    sampler_fences_[sampler_at_] = fence_value_ + 1;  // the next Submit's fence
    sampler_at_ = (sampler_at_ + 1) % kSamplerHeaps;
    if (sampler_fences_[sampler_at_] > fence_value_) {
        Submit(true);
    } else {
        WaitFence(sampler_fences_[sampler_at_]);
    }
    sampler_heap_ = sampler_heaps_[sampler_at_];
    sampler_sets_.clear();
    samplers_used_ = 0;
    sampler_switches_++;
    Begin();  // binds the new heap, dropping tables made with the old one
}

// the first of n samplers made for descs in a row, found again for the same descs
uint32_t D3D12Backend::SamplerRun(const D3D12_SAMPLER_DESC* descs, uint32_t n) {
    uint64_t key = Hash64(descs, n * sizeof(D3D12_SAMPLER_DESC), n);
    Lane& lane = L();
    if (lane.sampler_switches != sampler_switches_) {
        lane.sampler_sets.clear();
        lane.sampler_switches = sampler_switches_;
    }
    auto kept = lane.sampler_sets.find(key);
    if (kept != lane.sampler_sets.end()) return kept->second;
    std::lock_guard lock(shared_lock_);
    auto it = sampler_sets_.find(key);
    if (it == sampler_sets_.end()) {
        if (samplers_used_ + n > kSamplerCount) {
            // a batch draws with the heap bound before it, which Prepare filled
            if (!OnRenderThread()) return 0;
            NextSamplerHeap();
            lane.sampler_sets.clear();
            lane.sampler_switches = sampler_switches_;
        }
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = sampler_heap_->GetCPUDescriptorHandleForHeapStart();
        for (uint32_t i = 0; i < n; i++) {
            dev_->CreateSampler(&descs[i], {cpu.ptr + SIZE_T(samplers_used_ + i) * sampler_inc_});
        }
        it = sampler_sets_.emplace(key, samplers_used_).first;
        samplers_used_ += n;
    }
    lane.sampler_sets.emplace(key, it->second);
    return it->second;
}

D3D12_GPU_DESCRIPTOR_HANDLE D3D12Backend::SamplerTable(uint32_t first) const {
    return {sampler_heap_->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(first) * sampler_inc_};
}

// copied from the ready made ones, count at most kPsTextures
void D3D12Backend::NullViews(uint32_t first, uint32_t count) {
    if (count) dev_->CopyDescriptorsSimple(count, ViewCpu(first), CopyView(0), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

// a table with texture views from slot first on and their samplers; slots past the shader's hold null views
uint32_t D3D12Backend::BindTextures(const State& s, const ShaderInfo& info, ShaderStage stage, uint32_t first,
                                    uint32_t slots, uint32_t* samplers, bool& made) {
    uint32_t used = std::min<uint32_t>(uint32_t(info.textures.size()), slots);
    Table t;
    t.info = &info;
    t.aniso = app::Get().aniso;
    for (uint32_t i = 0; i < used; i++) ReadFetch(s, info.textures[i].fetch, t.fetch[i]);
    size_t fetch_bytes = used * sizeof(t.fetch[0]);
    made = false;
    // the shader and fetch constants of the stage's last draw: its tables again. An extension may pick by pass.
    uint32_t side = stage == ShaderStage::Vertex ? 0 : 1;
    Binds::Stage& kept = L().binds.stages[side];
    bool same = !ext_ && kept.info == &info && kept.aniso == t.aniso;
    if (same && std::memcmp(kept.fetch, t.fetch, fetch_bytes) == 0) {
        std::copy_n(kept.samplers, used, samplers);
        return kept.table;
    }
    // or the tables an earlier draw made for them
    uint64_t key = Hash64(t.fetch, fetch_bytes, uint64_t(uintptr_t(&info)) + t.aniso);
    auto found = L().tables[side].find(key);
    bool hit = !ext_ && found != L().tables[side].end() && found->second.info == &info &&
               found->second.aniso == t.aniso && std::memcmp(found->second.fetch, t.fetch, fetch_bytes) == 0;
    if (hit) {
        for (uint32_t i = 0; i < used; i++) {
            const Shown& shown = found->second.shown[i];
            if (shown.res) Transition(shown.res, *shown.state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
        }
        t.table = found->second.table;
        std::copy_n(found->second.samplers, used, t.samplers);
    } else {
        made = true;
        t.table = AllocViews(first + slots);
        for (uint32_t i = 0; i < used; i++) {
            const TextureBinding& b = info.textures[i];
            t.shown[i] = FillTextureView(b, t.fetch[i], ViewCpu(t.table + first + i), stage, i);
            D3D12_SAMPLER_DESC d = SamplerDesc(b, t.fetch[i]);
            t.samplers[i] = SamplerRun(&d, 1);
        }
        NullViews(t.table + first + used, slots - used);
        if (stage == ShaderStage::Pixel && cascade_count_ && used <= kCascadeSlot) CascadeViews(t.table + first);
        if (!ext_) L().tables[side][key] = t;
    }
    kept.info = &info;
    kept.aniso = t.aniso;
    std::memcpy(kept.fetch, t.fetch, fetch_bytes);
    kept.table = t.table;
    std::copy_n(t.samplers, used, kept.samplers);
    std::copy_n(t.samplers, used, samplers);
    return t.table;
}

// Draws

// RB_DEPTHCONTROL bits the pipeline reads; the unread ones made a pipeline per value
uint32_t PipelineDepthControl(uint32_t c) {
    uint32_t used = 0;
    if (Bits(c, 1, 1)) used |= 0x76;
    if (Bits(c, 0, 1)) used |= Bits(c, 7, 1) ? 0xFFFFFF81 : 0x000FFF01;
    return c & used;
}

void D3D12Backend::FillKeyStates(const State& s, float scale, PipelineKey& k) const {
    for (uint32_t i = 0; i < 4; i++) k.blend[i] = s.Reg(i == 0 ? kRbBlendControl0 : kRbBlendControl1 + i - 1);
    k.color_mask = s.Reg(kRbColorMask);
    k.color_control = AlphaDither(s, HostSamples(SurfaceSamples(s))) ? 0 : s.Reg(kRbColorControl) & 0x10;
    k.depth_control = PipelineDepthControl(s.Reg(kRbDepthControl));
    uint32_t sr = s.Reg(kRbStencilRefMask);
    if (Bits(k.depth_control, 0, 1)) k.stencil = Bits(sr, 8, 8) | Bits(sr, 16, 8) << 8;
    k.su_mode = s.Reg(kPaSuScModeCntl) & 0x9FFF;
    if (Bits(k.su_mode, 11, 2)) {
        // the console's slope is per sixteenth of a guest pixel, the host's per host pixel
        k.poly_offset[0] = s.RegF(kPaSuPolyOffsetFrontScale) / 16 * scale;
        k.poly_offset[1] = s.RegF(kPaSuPolyOffsetFrontScale + 1);
    }
}

// the colour targets the pixel shader writes and the mask lets through, and the depth target when tested
bool D3D12Backend::BindTargets(const State& s, const ShaderInfo& ps, PipelineKey& k, Bound& b, bool motion) {
    uint32_t height = TargetHeight(s);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv[kMotionTarget + 1];
    uint32_t count = 0;
    b = {TargetWidth(s), height, scale_};
    k.title_samples = SurfaceSamples(s);
    k.samples = HostSamples(k.title_samples);
    for (uint32_t i = 0; i < 4; i++) {
        if (!(ps.exports >> i & 1) || !Bits(s.Reg(kRbColorMask), 4 * i, 4)) continue;
        Target* t = ColorTarget(s, i, height);
        if (!t) continue;
        ApplySpanClear(*t);
        Transition(t->res.Get(), t->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (!b.rt) b.rt = t;
        k.rt_formats[i] = t->fmt;
        while (count < i) {
            k.rt_formats[count] = kNullRtvFormat;
            rtv[count++] = Rtv(kNullRtv);
        }
        rtv[count++] = Rtv(t->view);
    }
    Target* ds = nullptr;
    if (Bits(s.Reg(kRbDepthControl), 0, 3)) {
        ds = DepthTarget(s, height);
        if (ds) {
            ApplySpanClear(*ds);
            Transition(ds->res.Get(), ds->state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            k.ds_format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        }
    }
    if (!count && !ds) return false;
    b.ds = ds;
    b.scale = b.rt ? b.rt->scale : ds->scale;
    if (motion && ds && b.rt && MapKey(*b.rt) == motion_.rt_key && b.rt->samples == motion_.samples) {
        while (count < kMotionTarget) {
            k.rt_formats[count] = kNullRtvFormat;
            rtv[count++] = Rtv(kNullRtv);
        }
        Transition(motion_.drawn.Get(), motion_.drawn_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        rtv[count++] = Rtv(kMotionRtv);
        k.motion = kMotionFormat;
        b.motion = true;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = ds ? Dsv(ds->view) : D3D12_CPU_DESCRIPTOR_HANDLE{};
    TargetViews views;
    for (uint32_t i = 0; i < count; i++) views.rtv[i] = rtv[i].ptr;
    views.dsv = dsv.ptr;
    if (Latch(L().binds.targets, views)) {
        L().cl->OMSetRenderTargets(count, count ? rtv : nullptr, FALSE, ds ? &dsv : nullptr);
    }
    return true;
}

// the title's viewport over a w x h target: window = ndc * scale + offset, mapped to the host's ndc
void D3D12Backend::FillDrawConstants(const State& s, const Bound& b, DrawConstants& c) const {
    float w = float(b.w);
    float h = float(b.h);
    uint32_t vte = s.Reg(kPaClVteCntl);
    auto vp = [&](uint32_t i, float fallback) { return Bits(vte, i, 1) ? s.RegF(kPaClVportXScale + i) : fallback; };
    float xs = vp(0, 1);
    float xo = vp(1, 0);
    float ys = vp(2, 1);
    float yo = vp(3, 0);
    float zs = vp(4, 1);
    float zo = vp(5, 0);
    if (Bits(s.Reg(kPaSuScModeCntl), 16, 1)) {
        uint32_t wo = s.Reg(kPaScWindowOffset);
        xo += float(SignedBits(wo, 0, 15));
        yo += float(SignedBits(wo, 16, 15));
    }
    // Direct3D 9 pixel centres sit on whole coordinates: positions move half a host pixel, so an edge through a title
    // pixel centre covers that whole title pixel
    bool whole_centres = !Bits(s.Reg(kPaSuVtxCntl), 0, 1);
    if (whole_centres) {
        xo += 0.5f / b.scale;
        yo += 0.5f / b.scale;
    }
    c = {};
    c.input_shift = InputShift(s, b.scale);
    c.ndc_scale[0] = xs * 2 / w;
    c.ndc_scale[1] = -ys * 2 / h;
    c.ndc_scale[2] = zs;
    c.ndc_offset[0] = xo * 2 / w - 1;
    c.ndc_offset[1] = 1 - yo * 2 / h;
    c.ndc_offset[2] = zo;
    uint32_t cc = s.Reg(kRbColorControl);
    c.alpha_func = Bits(cc, 3, 1) ? Bits(cc, 0, 3) : 7;
    c.alpha_func |= AlphaDither(s, HostSamples(SurfaceSamples(s)));
    if (b.rt && b.rt->fmt == kBloomFormat && b.rt->surface.format == 0) c.alpha_func |= kAlphaFuncClamp;
    c.alpha_ref = s.RegF(kRbAlphaRef);
    c.vpos_scale = 1 / b.scale;
    c.vtx_fmt = Bits(vte, 8, 3);
    // TAA's jitter over the scene's draws; a draw without depth copies or filters the screen and stays put
    bool screen = b.rt && !b.ds;
    if (motion_.open && b.w == motion_.width && !screen) {
        c.ndc_offset[0] += 2 * jitter_[0] / (b.w * b.scale);
        c.ndc_offset[1] -= 2 * jitter_[1] / (b.h * b.scale);
        if (jittered_ || sr::SmoothDither()) c.alpha_func = MarkAlphaDither(c.alpha_func);
    } else if (b.ds && b.w == motion_.width && Bits(s.Reg(kRbDepthControl), 1, 1)) {
        // the glow's redraw of the buildings ties with their depth, so it lands where they did
        c.ndc_offset[0] += after_jitter_[0];
        c.ndc_offset[1] -= after_jitter_[1];
    }
    // bits 0 to 5 enable the user planes, 16 turns clipping off
    uint32_t clip = s.Reg(kPaClClipCntl);
    for (uint32_t i = 0; i < 6; i++) {
        bool on = Bits(clip, i, 1) && !Bits(clip, 16, 1);
        if (on) std::memcpy(c.clip[i], s.clip_planes[i], sizeof(c.clip[i]));
    }
}

// the window scissor in the target's pixels, within w x h
Rect D3D12Backend::GuestScissor(const State& s, uint32_t w, uint32_t h) const {
    uint32_t tl = s.Reg(kPaScWindowScissorTl);
    uint32_t br = s.Reg(kPaScWindowScissorBr);
    int32_t x1 = Bits(tl, 0, 15);
    int32_t y1 = Bits(tl, 16, 15);
    int32_t x2 = Bits(br, 0, 15);
    int32_t y2 = Bits(br, 16, 15);
    if (!Bits(tl, 31, 1)) {
        uint32_t wo = s.Reg(kPaScWindowOffset);
        x1 += SignedBits(wo, 0, 15);
        x2 += SignedBits(wo, 0, 15);
        y1 += SignedBits(wo, 16, 15);
        y2 += SignedBits(wo, 16, 15);
    }
    // a draw predicated to some tiles covers only them
    const Rect& p = s.predicated;
    if (p.x2 > p.x1) {
        x1 = std::max(x1, p.x1);
        y1 = std::max(y1, p.y1);
        x2 = std::max(std::min(x2, p.x2), x1);
        y2 = std::max(std::min(y2, p.y2), y1);
    }
    auto clamp = [](int32_t v, uint32_t limit) { return std::clamp(v, 0, int32_t(limit)); };
    return {clamp(x1, w), clamp(y1, h), clamp(x2, w), clamp(y2, h)};
}

// a pixel is in the rect when its centre is, as the scaled geometry rasterizes, so tiles meet without a gap
D3D12_RECT D3D12Backend::HostRect(const Rect& r, float scale) const {
    auto edge = [scale](int32_t v) { return LONG(std::ceil(v * scale - 0.5f)); };
    return {edge(r.x1), edge(r.y1), edge(r.x2), edge(r.y2)};
}

// the topology of a primitive type the host draws as the title gives it; false for the ones made lists
bool DirectTopology(uint32_t prim, D3D12_PRIMITIVE_TOPOLOGY& topo) {
    switch (prim) {
        case kPrimPointList: topo = D3D_PRIMITIVE_TOPOLOGY_POINTLIST; return true;
        case kPrimLineList: topo = D3D_PRIMITIVE_TOPOLOGY_LINELIST; return true;
        case kPrimLineStrip: topo = D3D_PRIMITIVE_TOPOLOGY_LINESTRIP; return true;
        case kPrimTriangleList: topo = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST; return true;
        case kPrimTriangleStrip: topo = D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP; return true;
        default: return false;
    }
}

struct IndexRange {
    uint32_t min;
    uint32_t max;
};

// 16 bit indices widened, a strip cut as the host's 32 bit one; their range without cuts, in one branch free pass
IndexRange CopyIndices16(const uint8_t* in, uint32_t count, bool swap, uint32_t* out) {
    uint16_t lo = 0xFFFF;
    uint16_t hi = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint16_t v;
        std::memcpy(&v, in + i * 2, 2);
        v = swap ? __builtin_bswap16(v) : v;
        bool cut = v == 0xFFFF;
        lo = std::min(lo, v);
        hi = std::max(hi, uint16_t(cut ? 0 : v));
        out[i] = cut ? 0xFFFFFFFFu : v;
    }
    return {lo, hi};
}

template <class Swap>
IndexRange CopyIndices32(const uint8_t* in, uint32_t count, Swap swap, uint32_t* out) {
    uint32_t lo = UINT32_MAX;
    uint32_t hi = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t v;
        std::memcpy(&v, in + i * 4, 4);
        v = swap(v);
        bool cut = v == 0xFFFF || v == 0xFFFFFFFF;
        lo = std::min(lo, cut ? UINT32_MAX : v);
        hi = std::max(hi, cut ? 0u : v);
        out[i] = v;
    }
    return {lo, hi};
}

IndexRange CopyIndices32(const uint8_t* in, uint32_t count, xenos::Endian e, uint32_t* out) {
    auto swap8in16 = [](uint32_t v) { return (v & 0xFF00FF00u) >> 8 | (v & 0x00FF00FFu) << 8; };
    auto swap8in32 = [](uint32_t v) { return __builtin_bswap32(v); };
    auto swap16in32 = [](uint32_t v) { return v >> 16 | v << 16; };
    auto none = [](uint32_t v) { return v; };
    switch (e) {
        case xenos::Endian::Swap8In16: return CopyIndices32(in, count, swap8in16, out);
        case xenos::Endian::Swap8In32: return CopyIndices32(in, count, swap8in32, out);
        case xenos::Endian::Swap16In32: return CopyIndices32(in, count, swap16in32, out);
        default: return CopyIndices32(in, count, none, out);
    }
}

// the title's indices straight into the upload ring, byte order fixed
bool D3D12Backend::UploadDirectIndices(const DrawArgs& a, uint32_t& min, uint32_t& max) {
    uint32_t format = uint32_t(a.index32) | a.index_endian << 1;
    KeptIndices& kept = L().kept_indices[KeptSlot(a.indices, a.count, format)];
    bool same = kept.epoch == L().upload_epoch && kept.data == a.indices && kept.count == a.count &&
                kept.format == format;
    if (a.fenced && same) {
        min = kept.min;
        max = kept.max;
        D3D12_INDEX_BUFFER_VIEW v{kept.gpu, UINT(a.count) * 4, DXGI_FORMAT_R32_UINT};
        L().cl->IASetIndexBuffer(&v);
        return true;
    }
    Alloc ib = Upload(size_t(a.count) * 4, 4);
    auto* out = reinterpret_cast<uint32_t*>(ib.cpu);
    xenos::Endian e = xenos::Endian(a.index_endian);
    bool swap16 = e == xenos::Endian::Swap8In16;  // of the swaps only 8 in 16 stays within a 16 bit index
    IndexRange r = a.index32 ? CopyIndices32(a.indices, a.count, e, out)
                             : CopyIndices16(a.indices, a.count, swap16, out);
    if (r.min > r.max) return false;
    min = r.min;
    max = r.max;
    if (a.fenced) kept = {a.indices, a.count, format, L().upload_epoch, ib.gpu, min, max};
    D3D12_INDEX_BUFFER_VIEW v{ib.gpu, UINT(a.count) * 4, DXGI_FORMAT_R32_UINT};
    L().cl->IASetIndexBuffer(&v);
    return true;
}

// indices into the upload ring as the host draws them: byte order fixed, fans, quads and loops made lists
bool D3D12Backend::UploadIndices(const DrawArgs& a, D3D12_PRIMITIVE_TOPOLOGY& topo, uint32_t& count, uint32_t& min,
                                 uint32_t& max) {
    count = a.count;
    if (a.indices && DirectTopology(a.prim, topo)) return count && UploadDirectIndices(a, min, max);
    std::vector<uint32_t>& src = L().index_src;
    src.resize(a.count);
    if (a.indices && a.index32) {
        std::memcpy(src.data(), a.indices, size_t(a.count) * 4);
        xenos::SwapEndian(reinterpret_cast<uint8_t*>(src.data()), size_t(a.count) * 4, xenos::Endian(a.index_endian));
    } else if (a.indices) {
        // of the swaps only 8 in 16 stays within a 16 bit index
        bool swap = xenos::Endian(a.index_endian) == xenos::Endian::Swap8In16;
        for (uint32_t i = 0; i < a.count; i++) {
            uint16_t v;
            std::memcpy(&v, a.indices + i * 2, 2);
            if (swap) v = __builtin_bswap16(v);
            src[i] = v == 0xFFFF ? 0xFFFFFFFF : v;  // strip cut as the host's 32 bit cut value
        }
    } else {
        for (uint32_t i = 0; i < a.count; i++) src[i] = a.start + i;
    }
    std::vector<uint32_t>& out = L().index_out;
    out.clear();
    switch (a.prim) {
        case kPrimPointList: topo = D3D_PRIMITIVE_TOPOLOGY_POINTLIST; break;
        case kPrimLineList: topo = D3D_PRIMITIVE_TOPOLOGY_LINELIST; break;
        case kPrimLineStrip: topo = D3D_PRIMITIVE_TOPOLOGY_LINESTRIP; break;
        case kPrimTriangleStrip: topo = D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP; break;
        case kPrimLineLoop:
            topo = D3D_PRIMITIVE_TOPOLOGY_LINESTRIP;
            if (!src.empty()) src.push_back(src[0]);
            break;
        case kPrimTriangleFan:
            topo = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
            for (uint32_t i = 1; i + 1 < src.size(); i++) out.insert(out.end(), {src[0], src[i], src[i + 1]});
            break;
        case kPrimQuadList:
            topo = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
            for (uint32_t i = 0; i + 3 < src.size(); i += 4) {
                out.insert(out.end(), {src[i], src[i + 1], src[i + 2], src[i], src[i + 2], src[i + 3]});
            }
            break;
        case kPrimTriangleList: topo = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
        default:
            static bool logged = false;
            if (!std::exchange(logged, true)) LOGR("D3D12: primitive type %u left out", a.prim);
            return false;
    }
    const std::vector<uint32_t>& list = out.empty() ? src : out;
    count = uint32_t(list.size());
    if (!count) return false;
    min = UINT32_MAX;
    max = 0;
    for (uint32_t v : list) {
        if (v == 0xFFFF || v == 0xFFFFFFFF) continue;  // strip cuts
        min = std::min(min, v);
        max = std::max(max, v);
    }
    if (min > max) return false;
    Alloc ib = Upload(list.size() * 4, 4);
    std::memcpy(ib.cpu, list.data(), list.size() * 4);
    D3D12_INDEX_BUFFER_VIEW v{ib.gpu, UINT(list.size() * 4), DXGI_FORMAT_R32_UINT};
    L().cl->IASetIndexBuffer(&v);
    return true;
}

// the shader computes an index into the stream at data, so any vertex may be read
bool ReadsAnywhere(const DrawArgs& a, const ShaderInfo& vs, const uint8_t* data) {
    if (!vs.fetch_anywhere) return false;
    for (size_t k = 0; k < vs.fetches.size(); k++) {
        if (vs.fetches[k].anywhere && a.streams[k].data == data) return true;
    }
    return false;
}

// the most of the upload ring a draw can take, known before its indices are read
uint64_t DrawRoom(const DrawArgs& a, const ShaderInfo& vs) {
    constexpr uint64_t kListIndices = 3 * 4;  // bytes a fan's vertex takes as a list, the most of any primitive's
    D3D12_PRIMITIVE_TOPOLOGY topo;
    uint64_t room = kDrawConsts + a.count * (DirectTopology(a.prim, topo) ? 4 : kListIndices);
    uint64_t reach = a.count;  // vertices between the first and the last it reads
    if (a.indices) reach = a.index32 ? UINT32_MAX : 0x10000;
    for (size_t k = 0; k < vs.fetches.size(); k++) {
        const StreamFetch& sf = a.streams[k];
        auto same = [&](const StreamFetch& o) { return o.data == sf.data && o.fetch.stride == sf.fetch.stride; };
        if (std::any_of(a.streams, a.streams + k, same)) continue;  // copied once
        uint64_t whole = sf.size > sf.first ? sf.size - sf.first : 0;
        uint64_t read = reach * std::max(sf.fetch.stride, 4u);
        room += ReadsAnywhere(a, vs, sf.data) ? whole : std::min(whole, read);
    }
    return std::min(room, kDrawUploads);
}

// the vertices the draw reads, copied raw into the upload ring; the vertex shader decodes them
D3D12_GPU_VIRTUAL_ADDRESS D3D12Backend::UploadStreams(const DrawArgs& a, const ShaderInfo& vs, uint32_t min,
                                                      uint32_t max) {
    std::vector<VertexFetchConstant>& fetch = L().stream_consts;
    fetch.assign(std::max<size_t>(vs.fetches.size(), 1), {});
    auto& copied = L().stream_copies;  // stream and stride to ring offset of vertex 0
    copied.clear();
    for (size_t k = 0; k < vs.fetches.size(); k++) {
        const StreamFetch& sf = a.streams[k];
        VertexFetchConstant c = sf.fetch;
        c.format |= sf.endian << 8;
        uint32_t stride = std::max(c.stride, 4u);
        auto key = std::make_pair(sf.data, stride);
        auto it = std::find_if(copied.begin(), copied.end(), [&](const auto& c) { return c.first == key; });
        if (it == copied.end()) {
            bool anywhere = ReadsAnywhere(a, vs, sf.data);
            int64_t low = anywhere ? 0 : std::max<int64_t>(int64_t(min) + a.base_vertex, 0);
            int64_t high = anywhere ? UINT32_MAX : std::max<int64_t>(int64_t(max) + a.base_vertex + 1, 0);
            uint64_t first = std::max<uint64_t>(uint64_t(low) * stride, sf.first);
            uint64_t end = std::min<uint64_t>(uint64_t(high) * stride, sf.size);
            uint64_t bytes = end > first ? end - first : 0;
            const uint8_t* from = sf.data + (first - sf.first);
            const uint8_t* tail = sf.data + (std::max(end, first) - sf.first);
            KeptVertices& kept = anywhere ? L().kept_vertices[KeptSlot(tail, 0, 0)]
                                          : L().kept_vertices[KeptSlot(sf.data, first, end)];
            bool range = anywhere ? kept.tail == tail && kept.data <= from
                                  : !kept.tail && kept.data == sf.data && kept.first == first && kept.end == end;
            bool same = range && kept.epoch == L().upload_epoch;
            bool held = range && kept.chunk == L().vertex_chunk && kept.frame == frame_ && Unwritten(kept);
            if (a.fenced && (same || held)) {
                if (held) kept.rewrites = 0;
                // ring offset of this draw's first byte, less first
                uint64_t at = kept.offset + uint64_t(from - (anywhere ? kept.data : from));
                copied.emplace_back(key, uint32_t(at - first));
            } else {
                Alloc v = Upload(std::max<uint64_t>(bytes, 16), 16);
                if (v.res != L().vertex_chunk) {
                    static bool logged = false;
                    if (!std::exchange(logged, true)) LOGR("D3D12: vertex data past its upload chunk reads as zero");
                } else if (a.fenced) {
                    uint32_t rewrites = range ? kept.rewrites : 0;
                    kept = {anywhere ? from : sf.data, first, end, L().upload_epoch, v.offset, anywhere ? tail : nullptr,
                            v.res, frame_};
                    kept.rewrites = rewrites;
                    if (anywhere && bytes >= kWatchedStream && rewrites < kRewritesWatched) WatchKept(kept, from, bytes);
                }
                if (bytes) std::memcpy(v.cpu, from, size_t(bytes));
                copied.emplace_back(key, uint32_t(v.offset - first));
            }
            it = copied.end() - 1;
        }
        c.address += it->second;
        fetch[k] = c;
    }
    return HeldConstants(kRootFetch, fetch.data(), uint32_t(fetch.size() * sizeof(VertexFetchConstant)));
}

// float constants come big endian from the title's banks: swapped as they go up, skipped when unchanged
void D3D12Backend::BindConstants(const State& s, D3D12_GPU_VIRTUAL_ADDRESS fetch, DrawConstants& c, const Target* rt,
                                 uint32_t src_blend) {
    auto bind = [&](uint32_t root, const uint8_t* be, uint32_t bytes) {
        if (!L().const_gpu[root] || std::memcmp(L().const_last[root], be, bytes) != 0) {
            Alloc a = Upload(bytes, kCbAlign);
            for (uint32_t i = 0; i < bytes; i += 4) {
                uint32_t v = Be32(be + i);
                std::memcpy(a.cpu + i, &v, 4);
            }
            std::memcpy(L().const_last[root], be, bytes);
            L().const_gpu[root] = a.gpu;
            L().const_held[root][0] = L().const_held[root][1] = ~0ull;
        }
        D3D12_GPU_VIRTUAL_ADDRESS gpu = L().const_gpu[root];
        if (Latch(L().binds.roots[root], gpu)) L().cl->SetGraphicsRootConstantBufferView(root, gpu);
    };
    if (ext_) {
        float vsc[256][4];
        for (uint32_t i = 0; i < kConstBytes; i += 4) {
            uint32_t v = Be32(s.consts + i);
            std::memcpy(reinterpret_cast<uint8_t*>(vsc) + i, &v, 4);
        }
        ext_->Constants(vsc, c.ext, rt, src_blend);
        // back to the title's byte order, so one upload path serves both
        uint8_t be[kConstBytes];
        for (uint32_t i = 0; i < kConstBytes; i += 4) {
            uint32_t v;
            std::memcpy(&v, reinterpret_cast<uint8_t*>(vsc) + i, 4);
            v = __builtin_bswap32(v);
            std::memcpy(be + i, &v, 4);
        }
        bind(kRootVsConsts, be, kConstBytes);
        bind(kRootPsConsts, s.consts + kConstBytes, kConstBytes);
    } else {
        static const uint64_t kNone[2] = {};
        BindFloats(kRootVsConsts, s.consts, s.vs->info.constants);
        BindFloats(kRootPsConsts, s.consts + kConstBytes, s.ps ? s.ps->info.constants : kNone);
    }
    uint8_t flow[sizeof(FlowConstants)];
    std::memcpy(flow, s.bools, 32);
    std::memcpy(flow + 32, s.loops, 128);
    bind(kRootFlow, flow, sizeof(flow));
    D3D12_GPU_VIRTUAL_ADDRESS draw = HeldConstants(kRootDraw, &c, sizeof(c));
    if (Latch(L().binds.roots[kRootDraw], draw)) L().cl->SetGraphicsRootConstantBufferView(kRootDraw, draw);
    if (Latch(L().binds.roots[kRootFetch], fetch)) L().cl->SetGraphicsRootConstantBufferView(kRootFetch, fetch);
}

// a stage's float constants: only the blocks its shader reads are compared and swapped into the ring; an upload is
// kept while it holds every block a draw reads
void D3D12Backend::BindFloats(uint32_t root, const uint8_t* be, const uint64_t (&read)[2]) {
    constexpr uint32_t kBlock = 32;  // two constants, a bit of read
    uint64_t(&held)[2] = L().const_held[root];
    bool same = L().const_gpu[root] && !(read[0] & ~held[0]) && !(read[1] & ~held[1]);
    for (uint32_t w = 0; w < 2 && same; w++) {
        for (uint64_t m = read[w]; m && same; m &= m - 1) {
            uint32_t at = (w * 64 + uint32_t(std::countr_zero(m))) * kBlock;
            same = std::memcmp(L().const_last[root] + at, be + at, kBlock) == 0;
        }
    }
    if (!same) {
        // only the span the shaders read goes up; the view's base sits where constant 0 would be
        uint32_t lo = 0;
        uint32_t hi = 0;
        if (read[0] | read[1]) {
            lo = read[0] ? std::countr_zero(read[0]) : 64 + std::countr_zero(read[1]);
            hi = read[1] ? 128 - std::countl_zero(read[1]) : 64 - std::countl_zero(read[0]);
        }
        uint32_t start = lo * kBlock / kCbAlign * kCbAlign;
        uint32_t end = std::max(hi * kBlock, start + kBlock);
        Alloc a = Upload(end - start, kCbAlign);
        for (uint32_t w = 0; w < 2; w++) {
            for (uint64_t m = read[w]; m; m &= m - 1) {
                uint32_t at = (w * 64 + uint32_t(std::countr_zero(m))) * kBlock;
                for (uint32_t i = 0; i < kBlock; i += 4) {
                    uint32_t v = Be32(be + at + i);
                    std::memcpy(a.cpu + at - start + i, &v, 4);
                }
                std::memcpy(L().const_last[root] + at, be + at, kBlock);
            }
        }
        held[0] = read[0];
        held[1] = read[1];
        L().const_gpu[root] = a.gpu - start;
    }
    D3D12_GPU_VIRTUAL_ADDRESS gpu = L().const_gpu[root];
    if (Latch(L().binds.roots[root], gpu)) L().cl->SetGraphicsRootConstantBufferView(root, gpu);
}

// the texture tables of both stages and the vertex bytes; first, as running out of descriptors submits the list
void D3D12Backend::BindViews(const State& s, const ShaderInfo& vs, const ShaderInfo& ps) {
    uint32_t* vs_samplers = L().draw_samplers[0];
    uint32_t* ps_samplers = L().draw_samplers[1];
    bool fresh = false;
    bool ps_made = false;
    uint32_t heap = sampler_switches_;
    uint32_t vs_views = BindTextures(s, vs, ShaderStage::Vertex, 1, kVsTextures, vs_samplers, fresh);
    uint32_t ps_views = BindTextures(s, ps, ShaderStage::Pixel, 0, kPsTextures, ps_samplers, ps_made);
    // the pixel samplers went to a new heap: the vertex ones follow
    if (sampler_switches_ != heap) {
        vs_views = BindTextures(s, vs, ShaderStage::Vertex, 1, kVsTextures, vs_samplers, fresh);
    }
    const UploadChunks& ring = LaneRing();
    const UploadChunk& chunk = ring.list[ring.at];
    L().vertex_chunk = chunk.res.Get();
    // a vertex table made before holds the view: a new chunk unbinds
    if (fresh && ring.at == 0 && OnRenderThread()) {
        uint32_t raw = kPsTextures + uint32_t(frame_ % kFrames);
        dev_->CopyDescriptorsSimple(1, ViewCpu(vs_views), CopyView(raw), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    } else if (fresh) {
        D3D12_SHADER_RESOURCE_VIEW_DESC raw = RawView(chunk);
        dev_->CreateShaderResourceView(L().vertex_chunk, &raw, ViewCpu(vs_views));
    }
    if (Latch(L().binds.roots[kRootVsViews], ViewGuest(vs_views).ptr)) {
        L().cl->SetGraphicsRootDescriptorTable(kRootVsViews, ViewGuest(vs_views));
    }
    if (Latch(L().binds.roots[kRootPsViews], ViewGuest(ps_views).ptr)) {
        L().cl->SetGraphicsRootDescriptorTable(kRootPsViews, ViewGuest(ps_views));
    }
}

D3D12_PRIMITIVE_TOPOLOGY_TYPE TopologyType(D3D12_PRIMITIVE_TOPOLOGY topo) {
    if (topo == D3D_PRIMITIVE_TOPOLOGY_POINTLIST) return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
    if (topo == D3D_PRIMITIVE_TOPOLOGY_LINELIST || topo == D3D_PRIMITIVE_TOPOLOGY_LINESTRIP) {
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
    }
    return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
}

// Batches: the draws of a run of recorded commands split over the lanes, each recording its share into its own
// command list. Prepare first does on the render thread's list everything they would change in what they share

std::vector<std::unique_ptr<D3D12Backend::Lane>> D3D12Backend::MakeLanes() {
    std::vector<std::unique_ptr<Lane>> lanes;
    for (uint32_t i = 0; i < kLanes; i++) {
        lanes.push_back(std::make_unique<Lane>());
        if (i) {
            lanes.back()->view_base = kRenderLaneViews + (i - 1) * kBatchLaneViews;
            lanes.back()->view_count = kBatchLaneViews;
            lanes.back()->chunk_size = kLaneChunk;
        }
    }
    return lanes;
}

thread_local D3D12Backend::Lane* D3D12Backend::t_lane_ = nullptr;

// a frame's lane rings, descriptors and allocators, once the GPU is past them
void D3D12Backend::RecycleLanes() {
    uint32_t f = uint32_t(frame_ % kFrames);
    for (auto& lane : lanes_) {
        Recycle(lane->rings[f]);
        lane->views[f] = 0;
        lane->upload_epoch++;
        if (lane->allocs[f]) lane->allocs[f]->Reset();
    }
}

// a batch draw's targets made, cleared and drawable, its textures uploaded and readable, its samplers made
void D3D12Backend::Prepare(const State& s) {
    if (!s.vs || !s.consts || !s.fetch) return;
    static const ShaderInfo kNoPixelShader;
    // surface, colour and depth infos, then what else picks and sizes the targets
    constexpr uint32_t kTargetInfos = 6;
    std::array<uint32_t, 11> regs;
    for (uint32_t i = 0; i < kTargetInfos; i++) regs[i] = s.Reg(kRbSurfaceInfo + i);
    regs[6] = s.Reg(kPaScWindowScissorBr);
    regs[7] = s.Reg(kRbColorMask);
    regs[8] = s.Reg(kRbDepthControl);
    regs[9] = s.ps ? s.ps->info.exports : 0;
    regs[10] = std::bit_cast<uint32_t>(scale_);
    // the draw before readied the same targets
    if (!targets_prepared_ || regs != prepared_targets_) {
        PipelineKey k;
        Bound b;
        BindTargets(s, s.ps ? s.ps->info : kNoPixelShader, k, b);
        prepared_targets_ = regs;
        targets_prepared_ = true;
    }
    PrepareTextures(s, s.vs->info, ShaderStage::Vertex, kVsTextures);
    if (s.ps) PrepareTextures(s, s.ps->info, ShaderStage::Pixel, kPsTextures);
}

void D3D12Backend::PrepareTextures(const State& s, const ShaderInfo& info, ShaderStage stage, uint32_t slots) {
    uint32_t used = std::min<uint32_t>(uint32_t(info.textures.size()), slots);
    for (uint32_t i = 0; i < used; i++) {
        const TextureBinding& b = info.textures[i];
        uint32_t fetch[6];
        ReadFetch(s, b.fetch, fetch);
        PreparedSlot& p = prepared_[stage == ShaderStage::Vertex ? 0 : 1][i];
        bool same_fetch = std::memcmp(p.fetch, fetch, sizeof(fetch)) == 0;
        if (p.binding == &b && p.heap == sampler_switches_ && same_fetch) {
            if (p.res) Transition(p.res, *p.state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
            continue;
        }
        PreparedKey key;
        std::copy(fetch, fetch + 6, key.fetch);
        key.binding = &b;
        key.slot = (stage == ShaderStage::Vertex ? 0 : kPsTextures) + i;
        bool added = false;
        PreparedEntry* seen = FindPrepared(key, added);
        if (seen && !added && seen->slot.heap == sampler_switches_) {
            p = seen->slot;
            if (p.res) Transition(p.res, *p.state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
            continue;
        }
        xenos::TextureFetch t = xenos::DecodeTextureFetch(fetch);
        ID3D12Resource* res = nullptr;
        D3D12_RESOURCE_STATES* state = nullptr;
        if (Resolved* r = FindResolved(t, b, stage, i)) {
            res = r->res.Get();
            state = &r->state;
        } else if (Texture* tex = FrameTexture(fetch, t)) {
            if (tex->swap) tex = tex->swap;
            res = tex->res.Get();
            state = &tex->state;
        }
        if (res) Transition(res, *state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
        D3D12_SAMPLER_DESC d = SamplerDesc(b, fetch);
        SamplerRun(&d, 1);
        p.binding = &b;
        std::copy(fetch, fetch + 6, p.fetch);
        p.heap = sampler_switches_;
        p.res = res;
        p.state = state;
        if (seen) seen->slot = p;
    }
}

// the batch's entry for k, emptied for it when new; null once the table is full
D3D12Backend::PreparedEntry* D3D12Backend::FindPrepared(const PreparedKey& k, bool& added) {
    constexpr size_t kMask = kPreparedEntries - 1;
    uint64_t h = reinterpret_cast<uintptr_t>(k.binding) ^ k.slot;
    for (uint32_t f : k.fetch) h = (h ^ f) * 0x9E3779B97F4A7C15ull;
    size_t at = size_t(h ^ (h >> 29)) & kMask;
    for (size_t probe = 0; probe < kPreparedEntries; probe++, at = (at + 1) & kMask) {
        PreparedEntry& e = prepared_batch_[at];
        if (e.generation != prepared_generation_) {
            e = {k, {}, prepared_generation_};
            added = true;
            return &e;
        }
        if (e.key == k) {
            added = false;
            return &e;
        }
    }
    return nullptr;
}

void D3D12Backend::ClearPrepared() {
    if (++prepared_generation_ != 0) return;
    for (PreparedEntry& e : prepared_batch_) e.generation = 0;
    prepared_generation_ = 1;
}

// on a pool thread: draws first to end of batch_ into the lane's own list
void D3D12Backend::RecordLane(Lane& lane, size_t first, size_t end, const DrawFinish& finish) {
    t_lane_ = &lane;
    lane.cl->Reset(lane.allocs[frame_ % kFrames].Get(), nullptr);
    Rebind();
    if (lane.unbinds != unbinds_) Unbind();
    lane.unbinds = unbinds_;
    for (size_t i = first; i < end; i++) {
        if (finish) finish(i);
        Draw(*batch_[i].first, *batch_[i].second);
    }
    lane.cl->Close();
    t_lane_ = nullptr;
}

void D3D12Backend::DrawBatch(size_t count, const DrawSource& get, const DrawFinish& finish) {
    size_t lanes = std::min<size_t>(kLanes - 1, count / kLaneDraws);
    if (lanes < 2 || !BatchesDraws()) {
        Backend::DrawBatch(count, get, finish);
        return;
    }
    batch_.resize(count);
    // textures and resolves may have changed since the last batch
    for (auto& stage : prepared_) std::fill(std::begin(stage), std::end(stage), PreparedSlot{});
    targets_prepared_ = false;
    ClearPrepared();
    for (size_t i = 0; i < count; i++) {
        get(i, batch_[i].first, batch_[i].second);
        Prepare(*batch_[i].first);
    }
    lane_pool_.Run(lanes, [&](size_t i) {
        RecordLane(*lanes_[i + 1], i * count / lanes, (i + 1) * count / lanes, finish);
    });
    for (size_t i = 0; i < lanes; i++) FillMotion(*lanes_[i + 1]);
    // the render thread's list so far runs first, then each lane's share in draw order
    ID3D12CommandList* lists[kLanes] = {};
    L().cl->Close();
    lists[0] = L().cl.Get();
    for (size_t i = 0; i < lanes; i++) lists[i + 1] = lanes_[i + 1]->cl.Get();
    latency::Executed();
    queue_->ExecuteCommandLists(UINT(lanes + 1), lists);
    BuffersDecayed();
    L().cl->Reset(CurrentFrame().alloc.Get(), nullptr);
    Rebind();
}

void D3D12Backend::Draw(const State& s, const DrawArgs& a) {
    if (!s.vs || !s.consts || !s.fetch || !a.count) return;
    if (SkyDraw(s)) sky_drawn_ = true;
    // a cull of both faces draws nothing
    if (Bits(s.Reg(kPaSuScModeCntl), 0, 2) == 3) return;
    // EndDraw on every way out
    struct DrawScope {
        Extension* ext;
        ~DrawScope() {
            if (ext) ext->EndDraw();
        }
    } scope{ext_};
    if (ext_) ext_->BeginDraw(s);
    ShaderOptions vs_opt;
    std::copy(std::begin(s.link.export_map), std::end(s.link.export_map), vs_opt.export_map);
    vs_opt.sampler_heap = true;
    ShaderOptions ps_opt;
    ps_opt.sampler_heap = true;
    ps_opt.vpos_reg = s.link.vpos_reg;
    bool alpha_tested = Bits(s.Reg(kRbColorControl), 3, 1) && Bits(s.Reg(kRbColorControl), 0, 3) != 7;
    ps_opt.alpha_test = alpha_tested || AlphaDither(s, HostSamples(SurfaceSamples(s)));
    FlatFetches(s, s.vs->info, vs_opt.flat);
    if (s.ps) FlatFetches(s, s.ps->info, ps_opt.flat);
    if (ext_) {
        TexFlags(s, s.vs->info, ShaderStage::Vertex, vs_opt.tex_flags);
        if (s.ps) TexFlags(s, s.ps->info, ShaderStage::Pixel, ps_opt.tex_flags);
    }
    if (s.ps && (sr::Get().shadow_filter != sr::kFilterSharp || cascade_count_)) {
        ShadowFlags(s, s.ps->info, ps_opt.tex_flags);
    }
    Variant* vs = EnsureVariant(s.vs, vs_opt);
    // no pixel shader: a depth only draw
    Variant* ps = s.ps ? EnsureVariant(s.ps, ps_opt) : nullptr;
    if (!vs || (s.ps && !ps) || (!vs->info.fetches.empty() && !a.streams)) return;
    static const ShaderInfo kNoPixelShader;
    const ShaderInfo& ps_info = ps ? ps->info : kNoPixelShader;
    // the draw's vertices land in the chunk its vertex view covers
    RingRoom(DrawRoom(a, vs->info), 16);
    BindViews(s, vs->info, ps_info);

    PipelineKey k;
    Bound bound;
    PipelineKey unbound = k;
    bool motion = MotionWanted(s, ps_info);
    if (!BindTargets(s, ps_info, k, bound, motion)) return;
    if (ext_ && ext_->Bound(*this, s, bound.rt, bound.ds)) {
        k = unbound;
        if (!BindTargets(s, ps_info, k, bound, motion)) return;
    }
    // while its motion variants build the draw goes without, its motion left to the depth's reprojection
    if (bound.motion && !MotionVariants(s, vs_opt, ps_opt, vs, ps)) {
        k = unbound;
        if (!BindTargets(s, ps_info, k, bound)) return;
    }
    k.vs = vs->key;
    k.ps = ps ? ps->key : 0;
    if (cap_ && bound.rt) CapStep(bound.rt);
    FillKeyStates(s, bound.scale, k);
    if (!k.ds_format) k.depth_control = 0;
    if (open_queries_) {
        uint32_t title_samples = SurfaceSamples(s);
        query_scale_ = bound.scale * bound.scale * HostSamples(title_samples) / title_samples;
    }
    D3D12_PRIMITIVE_TOPOLOGY topo;
    uint32_t count = 0;
    uint32_t min = 0;
    uint32_t max = 0;
    if (a.fences != L().draw_fences) {
        L().draw_fences = a.fences;
        L().upload_epoch++;
    }
    if (!UploadIndices(a, topo, count, min, max)) return;
    k.topology = TopologyType(topo);
    bool strip = topo == D3D_PRIMITIVE_TOPOLOGY_LINESTRIP || topo == D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    // PA_SU_SC_MODE_CNTL multi_prim_ib_ena: strips restart at an all ones index
    if (strip && Bits(s.Reg(kPaSuScModeCntl), 21, 1)) k.strip_cut = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF;
    RayDraw ray;
    uint32_t ray_vertices = RayVertices(s, a, k, topo, count, ps_opt.alpha_test, ray);
    k.stream_out = ray.stream;
    ID3D12PipelineState* pso = EnsurePipeline(k, *vs, ps);
    if (!pso) return;
    g_perf.draws++;

    DrawConstants c{};
    FillDrawConstants(s, bound, c);
    c.base_vertex = a.base_vertex;
    std::copy(std::begin(L().draw_samplers[0]), std::end(L().draw_samplers[0]), c.vs_samplers);
    std::copy(std::begin(L().draw_samplers[1]), std::end(L().draw_samplers[1]), c.ps_samplers);
    // the source factor of colour 0, 1 without blending
    uint32_t b0 = k.blend[0];
    uint32_t src_blend = (b0 & 0x1FFF1FFF) != 0x00010001 ? Bits(b0, 0, 5) : 1;
    BindConstants(s, UploadStreams(a, vs->info, min, max), c, bound.rt, src_blend);
    if (bound.motion) BindMotion(s, a, vs->info);
    D3D12_VIEWPORT vp{0, 0, std::ceil(bound.w * bound.scale), std::ceil(bound.h * bound.scale), 0, 1};
    D3D12_RECT sc = HostRect(GuestScissor(s, bound.w, bound.h), bound.scale);
    if (Latch(L().binds.viewport, vp)) L().cl->RSSetViewports(1, &vp);
    if (Latch(L().binds.scissor, sc)) L().cl->RSSetScissorRects(1, &sc);
    float blend[4];
    for (uint32_t i = 0; i < 4; i++) blend[i] = s.RegF(kRbBlendRed + i);
    if (Latch(L().binds.blend, blend)) L().cl->OMSetBlendFactor(blend);
    uint32_t stencil_ref = Bits(s.Reg(kRbStencilRefMask), 0, 8);
    if (Latch(L().binds.stencil_ref, stencil_ref)) L().cl->OMSetStencilRef(stencil_ref);
    if (Latch(L().binds.pso, pso)) L().cl->SetPipelineState(pso);
    if (Latch(L().binds.topology, topo)) L().cl->IASetPrimitiveTopology(topo);
    if (ray_vertices) StreamOut(c, ray);
    L().cl->DrawIndexedInstanced(count, 1, 0, 0, 0);
    if (ray_vertices) L().cl->SOSetTargets(0, 1, nullptr);
    L().binds.valid = true;
    if (cap_) {
        uint32_t rt = bound.rt ? bound.rt->surface.base : 0;
        uint32_t ds = bound.ds ? bound.ds->surface.base : 0;
        std::fprintf(cap_, "%04u draw prim %u count %u into %ux%u rt %u ds %u vs %016llx ps %016llx\n", cap_i_++,
                     a.prim, count, bound.w, bound.h, rt, ds, static_cast<unsigned long long>(k.vs),
                     static_cast<unsigned long long>(k.ps));
        CapState(s);
        // the variants drawn with, motion's included
        ShaderOptions cap_vs = vs_opt;
        ShaderOptions cap_ps = ps_opt;
        cap_vs.motion = bound.motion;
        cap_ps.motion = bound.motion;
        CapShader(s.vs, cap_vs, k.vs);
        if (s.ps) CapShader(s.ps, cap_ps, k.ps);
        CapConstants("vs", s.consts, vs->info);
        CapConstants("ps", s.consts + kConstBytes, ps_info);
        CapStreams(a, vs->info, min, max);
        // what each pixel shader fetch reads: a resolve, or guest memory
        for (uint32_t i = 0; i < ps_info.textures.size(); i++) {
            uint32_t fetch[6];
            ReadFetch(s, ps_info.textures[i].fetch, fetch);
            xenos::TextureFetch t = xenos::DecodeTextureFetch(fetch);
            bool resolve = FindResolved(t, ps_info.textures[i], ShaderStage::Pixel, i) != nullptr;
            std::fprintf(cap_, "     tex %u at %08X format %u %ux%u%s\n", i, t.base, uint32_t(t.format), t.width,
                         t.height, resolve ? " resolve" : "");
            CapFetch(fetch, t);
        }
    }
}

// D3D Clear, within the scissor: a whole target clear also clears the targets its EDRAM range holds
void D3D12Backend::Clear(const State& s, uint32_t flags, const float color[4], float z, uint32_t stencil,
                         const Rect* rect) {
    if (flags & kClearMotionBegin) {
        if (rect) BeginMotion(s, MotionCameraAt(UnpackOcclusion(color, z, stencil, *rect).method));
        return;
    }
    if (flags & kClearSceneBegin) {
        BeginScene();
        return;
    }
    if (flags & kClearHudBegin) {
        KeepHudless(s);
        return;
    }
    if (flags & kClearSceneEnd) {
        if (!rect) {
            EndScene(s, {}, {});
            return;
        }
        OcclusionArgs a = UnpackOcclusion(color, z, stencil, *rect);
        EndScene(s, {a.proj[0], a.proj[1]}, {a.proj[2], a.proj[3], a.fog_scale, a.fog_bias, a.fog_colour});
        return;
    }
    if (flags & kClearOcclusion) {
        if (rect) Occlusion(s, UnpackOcclusion(color, z, stencil, *rect));
        return;
    }
    if (flags & kClearOcclusionScene) {
        BeginRayScene();
        return;
    }
    if (flags & kClearShadowMask) {
        if (rect) ShadowMask(s, UnpackOcclusion(color, z, stencil, *rect));
        return;
    }
    if (flags & kClearSunMapRun) {
        if (rect) sun_level_ = UnpackOcclusion(color, z, stencil, *rect).method;
        return;
    }
    if (flags & kClearSunCascades) {
        if (rect) TakeCascades(SunCascadesAt(UnpackOcclusion(color, z, stencil, *rect).method));
        return;
    }
    // the sky draws after the clouds' marker: they go in before the scene's next resolve
    if (flags & kClearClouds) {
        clouds_pending_ = rect != nullptr;
        if (rect) clouds_args_ = UnpackOcclusion(color, z, stencil, *rect);
        return;
    }
    g_perf.clears++;
    uint32_t height = TargetHeight(s);
    uint32_t width = TargetWidth(s);
    Rect r = GuestScissor(s, width, height);
    if (rect) {
        r = {std::max(r.x1, rect->x1), std::max(r.y1, rect->y1), std::min(r.x2, rect->x2), std::min(r.y2, rect->y2)};
    }
    if (r.x1 >= r.x2 || r.y1 >= r.y2) return;
    bool whole = r.x1 == 0 && r.y1 == 0 && r.x2 == int32_t(width) && r.y2 == int32_t(height);
    if (cap_) {
        std::fprintf(cap_, "%04u clear flags %X colour %g %g %g %g z %g stencil %u rect %d %d %d %d\n", cap_i_++, flags,
                     color[0], color[1], color[2], color[3], z, stencil, r.x1, r.y1, r.x2, r.y2);
        CapState(s);
    }
    auto clear = [&](Target* t, uint32_t which) {
        if (!t) return;
        D3D12_RECT host = HostRect(r, t->scale);
        ClearTarget(*t, which, color, z, uint8_t(stencil), whole ? nullptr : &host, whole ? 0 : 1);
        if (whole) ClearSpan(*t, which, color, z, uint8_t(stencil));
    };
    // interiors clear the stencil for their lights after the sky, which leaves no sky mask
    if (flags & (kClearColors | kClearStencil)) sky_drawn_ = false;
    if (flags & kClearColors) clouds_pending_ = false;
    for (uint32_t i = 0; i < 4; i++) {
        if (flags >> i & 1) clear(ColorTarget(s, i, height), 1u << i);
    }
    if (flags & (kClearZ | kClearStencil)) clear(DepthTarget(s, height), flags & (kClearZ | kClearStencil));
}

// Ambient occlusion

// multiplies occlusion from the bound depth into the bound colour target
void D3D12Backend::Occlusion(const State& s, const OcclusionArgs& a) {
    bool traced = std::exchange(ray_capture_, false);
    if (cap_ && traced) {
        std::fprintf(cap_, "%04u occlusion method %u, RTAO scene of %zu draws, %llu vertices\n", cap_i_++, a.method,
                     ray_draws_.size(), static_cast<unsigned long long>(ray_used_));
    }
    if (cap_ && !traced) std::fprintf(cap_, "%04u occlusion method %u, no RTAO scene\n", cap_i_++, a.method);
    uint32_t height = TargetHeight(s);
    Target* rt = ColorTarget(s, 0, height);
    Target* ds = DepthTarget(s, height);
    if (!rt || !ds || rt->w != ds->w || rt->h != ds->h || rt->samples != ds->samples) return;
    if (!EnsureOcclusionTargets(rt->w, rt->h)) return;
    ApplySpanClear(*rt);
    ApplySpanClear(*ds);
    Bound b{TargetWidth(s), height, rt->scale};
    DrawConstants d;
    FillDrawConstants(s, b, d);
    D3D12_RECT rect = HostRect(GuestScissor(s, b.w, b.h), b.scale);
    if (rect.right <= rect.left || rect.bottom <= rect.top) return;
    if (cap_ && traced && !ray_draws_.empty()) {
        const RayDraw& last = ray_draws_.back();
        std::fprintf(cap_, "     ndc here %g %g %g %g, last scene draw %g %g %g %g\n", d.ndc_scale[0], d.ndc_scale[1],
                     d.ndc_offset[0], d.ndc_offset[1], last.ndc_scale[0], last.ndc_scale[1], last.ndc_offset[0],
                     last.ndc_offset[1]);
    }
    float c[kAoConstants];
    OcclusionConstants(a, d, rect, rt->w, rt->h, c);
    // RTAO without inline ray tracing is GTAO
    D3D12_GPU_VIRTUAL_ADDRESS scene = traced ? BuildRayScene(a) : 0;
    const char* entry = a.method == kAoSsao ? "occlusion" : "gtao";
    if (scene) entry = "rtao";
    AoPass raw{.entry = entry, .rtv = Rtv(kAoRtv), .scene = scene};
    AoPass across{.entry = "occlusion_blur", .rtv = Rtv(kAoRtv + 1), .src = ao_[0].Get(), .step_x = 1};
    AoPass down{.entry = "occlusion_apply", .out = rt->fmt, .samples = rt->samples, .blend = true, .rtv = Rtv(rt->view),
                .src = ao_[1].Get(), .step_y = 1};
    Transition(ds->res.Get(), ds->state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(ao_[0].Get(), ao_state_[0], D3D12_RESOURCE_STATE_RENDER_TARGET);
    bool ok = OcclusionPass(raw, *ds, c, rect);
    Transition(ao_[0].Get(), ao_state_[0], D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(ao_[1].Get(), ao_state_[1], D3D12_RESOURCE_STATE_RENDER_TARGET);
    ok = ok && OcclusionPass(across, *ds, c, rect);
    Transition(ao_[1].Get(), ao_state_[1], D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(rt->res.Get(), rt->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (ok) OcclusionPass(down, *ds, c, rect);
    Unbind();
}

bool D3D12Backend::EnsureOcclusionTargets(uint32_t w, uint32_t h) {
    if (ao_[kAoTargets - 1] && ao_w_ == w && ao_h_ == h) return true;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = TextureDesc(kAoFormat, w, h);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ao_w_ = ao_h_ = 0;
    for (int i = 0; i < kAoTargets; i++) {
        if (ao_[i]) Release(std::move(ao_[i]));
        ao_state_[i] = D3D12_RESOURCE_STATE_RENDER_TARGET;
        HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, ao_state_[i], nullptr,
                                                   IID_PPV_ARGS(&ao_[i]));
        if (FAILED(hr)) {
            LOGE("D3D12: no %ux%u ambient occlusion target", w, h);
            return false;
        }
        dev_->CreateRenderTargetView(ao_[i].Get(), nullptr, Rtv(kAoRtv + i));
    }
    ao_w_ = w;
    ao_h_ = h;
    return true;
}

// Volumetric clouds

// the sky's pixels masked by its stencil test, the clouds marched at half size there, then blended into them
void D3D12Backend::VolumetricClouds(const State& s, const OcclusionArgs& a) {
    if (cap_) std::fprintf(cap_, "%04u volumetric clouds%s\n", cap_i_++, sky_drawn_ ? "" : ", no sky drawn");
    if (!sky_drawn_) return;
    uint32_t height = TargetHeight(s);
    Target* rt = ColorTarget(s, 0, height);
    Target* ds = DepthTarget(s, height);
    if (!rt || !ds || rt->w != ds->w || rt->h != ds->h || rt->samples != ds->samples) return;
    uint32_t w = (rt->w + 1) / 2;
    uint32_t h = (rt->h + 1) / 2;
    if (!EnsureCloudTarget(w, h) || !EnsureSkyMask(rt->w, rt->h, rt->samples)) return;
    ApplySpanClear(*rt);
    ApplySpanClear(*ds);
    Bound b{TargetWidth(s), height, rt->scale};
    DrawConstants d;
    FillDrawConstants(s, b, d);
    // the whole target: s is the scene's first resolve, its scissor only the first tile
    D3D12_RECT rect{0, 0, LONG(rt->w), LONG(rt->h)};
    float c[kAoConstants];
    OcclusionConstants(a, d, rect, rt->w, rt->h, c);
    // opt.xy: the march's size
    c[16] = float(w);
    c[17] = float(h);
    CloudView view = CloudViewAt(a.method);
    std::memcpy(c + kCloudConstantsAt, &view, sizeof(view));
    AoPass mask{.entry = "sky_mask", .out = kSkyMaskFormat, .samples = rt->samples, .rtv = Rtv(kCloudRtv + 1),
                .stencil = true};
    AoPass march{.entry = "cloud_march", .out = kCloudFormat, .rtv = Rtv(kCloudRtv), .clouds = true, .half = true};
    AoPass apply{.entry = "cloud_apply", .out = rt->fmt, .samples = rt->samples, .blend = true, .rtv = Rtv(rt->view),
                 .src = clouds_.Get(), .src_format = kCloudFormat, .clouds = true};
    // the depth read as its stencil and as a texture at once
    D3D12_RESOURCE_STATES depth_read = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
    Transition(ds->res.Get(), ds->state, depth_read);
    Transition(sky_mask_.Get(), sky_mask_state_, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const float none[4] = {};
    L().cl->ClearRenderTargetView(Rtv(kCloudRtv + 1), none, 0, nullptr);
    bool ok = OcclusionPass(mask, *ds, c, rect);
    Transition(sky_mask_.Get(), sky_mask_state_, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(clouds_.Get(), clouds_state_, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ok = ok && OcclusionPass(march, *ds, c, rect);
    Transition(clouds_.Get(), clouds_state_, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(rt->res.Get(), rt->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (ok) OcclusionPass(apply, *ds, c, rect);
    Unbind();
}

// Shadow filtering

// the bound target holds the stencil volumes' mask, the depth the pass that drew it: filtered in place before the
// game resolves it
void D3D12Backend::ShadowMask(const State& s, const OcclusionArgs& a) {
    uint32_t filter = sr::Get().shadow_filter;
    if (cap_) std::fprintf(cap_, "%04u shadow mask filter %u\n", cap_i_++, filter);
    if (filter == sr::kFilterSharp) return;
    uint32_t height = TargetHeight(s);
    Target* rt = ColorTarget(s, 0, height);
    Target* ds = DepthTarget(s, height);
    if (!rt || !ds || rt->w != ds->w || rt->h != ds->h || rt->samples != ds->samples) return;
    if (!EnsureShadowMaskTarget(rt->w, rt->h)) return;
    bool ms = rt->samples > 1;
    ApplySpanClear(*rt);
    ApplySpanClear(*ds);
    Bound b{TargetWidth(s), height, rt->scale};
    DrawConstants d;
    FillDrawConstants(s, b, d);
    D3D12_RECT rect{0, 0, LONG(rt->w), LONG(rt->h)};
    float c[kAoConstants];
    OcclusionConstants(a, d, rect, rt->w, rt->h, c);
    // opt.xy
    c[16] = kMaskSoftRadius;
    c[17] = filter == sr::kFilterPcss ? 1.0f : 0.0f;
    CloudView view = CloudViewAt(a.method);
    std::memcpy(c + kCloudConstantsAt, &view, sizeof(view));
    AoPass caster{.entry = "mask_caster", .rtv = Rtv(kShadowMaskRtv), .src = ms ? nullptr : rt->res.Get(),
                  .src_format = ReadFormat(*rt), .shadow = true, .src_ms = ms ? rt->res.Get() : nullptr};
    AoPass soft{.entry = "mask_soft", .out = rt->fmt, .samples = rt->samples, .rtv = Rtv(rt->view),
                .src = shadow_mask_.Get(), .shadow = true};
    Transition(ds->res.Get(), ds->state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(rt->res.Get(), rt->state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(shadow_mask_.Get(), shadow_mask_state_, D3D12_RESOURCE_STATE_RENDER_TARGET);
    bool ok = OcclusionPass(caster, *ds, c, rect);
    Transition(shadow_mask_.Get(), shadow_mask_state_, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(rt->res.Get(), rt->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (ok) OcclusionPass(soft, *ds, c, rect);
    Unbind();
}

// never shrinks
bool D3D12Backend::EnsureShadowMaskTarget(uint32_t w, uint32_t h) {
    if (shadow_mask_ && shadow_mask_w_ >= w && shadow_mask_h_ >= h) return true;
    w = std::max(w, shadow_mask_w_);
    h = std::max(h, shadow_mask_h_);
    if (shadow_mask_) Release(std::move(shadow_mask_));
    shadow_mask_w_ = shadow_mask_h_ = 0;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = TextureDesc(kAoFormat, w, h);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    shadow_mask_state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
    HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, shadow_mask_state_, nullptr,
                                               IID_PPV_ARGS(&shadow_mask_));
    if (FAILED(hr)) {
        LOGE("D3D12: no %ux%u shadow mask target", w, h);
        return false;
    }
    dev_->CreateRenderTargetView(shadow_mask_.Get(), nullptr, Rtv(kShadowMaskRtv));
    shadow_mask_w_ = w;
    shadow_mask_h_ = h;
    return true;
}

// the sky's draws: stencil EQUAL 0 with no depth test (RB_DEPTHCONTROL 1C700261, ref 0)
bool D3D12Backend::SkyDraw(const State& s) {
    uint32_t dc = s.Reg(kRbDepthControl);
    bool stencil = Bits(dc, 0, 1) && !Bits(dc, 1, 1);
    constexpr uint32_t kEqual = 2;
    return stencil && Bits(dc, 8, 3) == kEqual && Bits(s.Reg(kRbStencilRefMask), 0, 8) == 0;
}

bool D3D12Backend::EnsureSkyMask(uint32_t w, uint32_t h, uint32_t samples) {
    if (sky_mask_ && sky_mask_w_ == w && sky_mask_h_ == h && sky_mask_samples_ == samples) return true;
    if (sky_mask_) Release(std::move(sky_mask_));
    sky_mask_w_ = sky_mask_h_ = sky_mask_samples_ = 0;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = TextureDesc(kSkyMaskFormat, w, h);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    d.SampleDesc.Count = samples;
    sky_mask_state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
    HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, sky_mask_state_, nullptr,
                                               IID_PPV_ARGS(&sky_mask_));
    if (FAILED(hr)) {
        LOGE("D3D12: no %ux%u sky mask", w, h);
        return false;
    }
    dev_->CreateRenderTargetView(sky_mask_.Get(), nullptr, Rtv(kCloudRtv + 1));
    sky_mask_w_ = w;
    sky_mask_h_ = h;
    sky_mask_samples_ = samples;
    return true;
}

// never shrinks
bool D3D12Backend::EnsureCloudTarget(uint32_t w, uint32_t h) {
    if (clouds_ && clouds_w_ >= w && clouds_h_ >= h) return true;
    w = std::max(w, clouds_w_);
    h = std::max(h, clouds_h_);
    if (clouds_) Release(std::move(clouds_));
    clouds_w_ = clouds_h_ = 0;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = TextureDesc(kCloudFormat, w, h);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    clouds_state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
    HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, clouds_state_, nullptr,
                                               IID_PPV_ARGS(&clouds_));
    if (FAILED(hr)) {
        LOGE("D3D12: no %ux%u volumetric clouds target", w, h);
        return false;
    }
    dev_->CreateRenderTargetView(clouds_.Get(), nullptr, Rtv(kCloudRtv));
    clouds_w_ = w;
    clouds_h_ = h;
    return true;
}

ID3D12PipelineState* D3D12Backend::EnsureOcclusionPipeline(const AoPass& p, bool ms_depth) {
    uint64_t seed = uint64_t(p.out) | uint64_t(p.samples) << 8 | uint64_t(p.blend) << 16 | uint64_t(ms_depth) << 17 |
                    uint64_t(p.clouds) << 18 | uint64_t(p.stencil) << 19 | uint64_t(p.shadow) << 20;
    auto& pso = ao_pipelines_[Hash64(p.entry, std::strlen(p.entry), seed)];
    if (pso) return pso.Get();
    const char* pass = p.clouds || p.stencil ? kCloudHlsl : kAoHlsl;
    if (p.shadow) pass = kShadowMaskHlsl;
    bool rt = p.scene != 0;
    std::string src = std::string(ms_depth ? "#define MS 1\n" : "") + (rt ? "#define RT 1\n" : "") + kViewHlsl + pass;
    std::vector<uint8_t> vs;
    std::vector<uint8_t> ps;
    std::string entry = std::string("#define ") + p.entry + " main\n";
    if (!CompileHlsl("#define vs main\n" + src, L"vs_6_0", vs)) return nullptr;
    if (!CompileHlsl(entry + src, rt ? L"ps_6_5" : L"ps_6_0", ps)) return nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_.Get();
    d.VS = {vs.data(), vs.size()};
    d.PS = {ps.data(), ps.size()};
    D3D12_RENDER_TARGET_BLEND_DESC& b = d.BlendState.RenderTarget[0];
    b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    if (p.blend) OcclusionBlend(b);
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = p.out;
    d.SampleDesc.Count = p.samples;
    if (p.stencil) {
        D3D12_DEPTH_STENCIL_DESC& ds = d.DepthStencilState;
        ds.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        ds.StencilEnable = TRUE;
        ds.StencilReadMask = 0xFF;
        ds.FrontFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                        D3D12_COMPARISON_FUNC_EQUAL};
        ds.BackFace = ds.FrontFace;
        d.DSVFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    }
    if (FAILED(dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso)))) return nullptr;
    return pso.Get();
}

// one full screen pass, t0 the depth, t1 src
bool D3D12Backend::OcclusionPass(const AoPass& p, Target& depth, float c[kAoConstants], const D3D12_RECT& rect) {
    ID3D12PipelineState* pso = EnsureOcclusionPipeline(p, depth.samples > 1);
    if (!pso) return false;
    c[18] = p.step_x;
    c[19] = p.step_y;
    uint32_t views = AllocViews(kPsTextures);
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    v.ViewDimension = depth.samples > 1 ? D3D12_SRV_DIMENSION_TEXTURE2DMS : D3D12_SRV_DIMENSION_TEXTURE2D;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Texture2D.MipLevels = 1;
    dev_->CreateShaderResourceView(depth.res.Get(), &v, ViewCpu(views));
    ShaderView(p.src, p.src_format, views + 1);
    uint32_t used = 2;
    if (p.src_ms) TargetView(p.src_ms, p.src_format, depth.samples, views + used++);
    if (p.clouds) {
        v.Format = kSkyMaskFormat;
        dev_->CreateShaderResourceView(sky_mask_.Get(), &v, ViewCpu(views + used++));
    }
    if (p.scene) {
        D3D12_SHADER_RESOURCE_VIEW_DESC r{};
        r.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
        r.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        r.RaytracingAccelerationStructure.Location = p.scene;
        dev_->CreateShaderResourceView(nullptr, &r, ViewCpu(views + used++));
        D3D12_SHADER_RESOURCE_VIEW_DESC casters = RawBufferView(ray_casters_.offset, ray_draws_.size() * kCasterBytes);
        dev_->CreateShaderResourceView(ray_casters_.res, &casters, ViewCpu(views + used++));
        D3D12_SHADER_RESOURCE_VIEW_DESC records = RawBufferView(0, ray_used_ * kRayStride);
        dev_->CreateShaderResourceView(ray_vertices_.Get(), &records, ViewCpu(views + used++));
    }
    NullViews(views + used, kPsTextures - used);
    ID3D12GraphicsCommandList* cl = L().cl.Get();
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = Dsv(kStencilDsv);
    if (p.stencil) {
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        dv.ViewDimension = depth.samples > 1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
        dv.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH | D3D12_DSV_FLAG_READ_ONLY_STENCIL;
        dev_->CreateDepthStencilView(depth.res.Get(), &dv, dsv);
        cl->OMSetStencilRef(0);
    }
    cl->OMSetRenderTargets(1, &p.rtv, FALSE, p.stencil ? &dsv : nullptr);
    LONG shift = p.half ? 1 : 0;
    D3D12_VIEWPORT vp{0, 0, float((depth.w + shift) >> shift), float((depth.h + shift) >> shift), 0, 1};
    D3D12_RECT scissor{rect.left >> shift, rect.top >> shift, (rect.right + shift) >> shift,
                       (rect.bottom + shift) >> shift};
    cl->RSSetViewports(1, &vp);
    cl->RSSetScissorRects(1, &scissor);
    cl->SetPipelineState(pso);
    cl->SetGraphicsRootConstantBufferView(kRootFlow, UploadConstants(c, kAoConstants * sizeof(float)));
    cl->SetGraphicsRootDescriptorTable(kRootPsViews, ViewGuest(views));
    // the alpha tests' textures, wherever their draws' tables are
    if (p.scene) cl->SetGraphicsRootDescriptorTable(kRootHeap, ViewGuest(0));
    cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cl->DrawInstanced(3, 1, 0, 0);
    return true;
}

// RTAO

// the world's opaque draws from here to Occlusion stream out their triangles, each draw from a zeroed counter
void D3D12Backend::BeginRayScene() {
    ray_capture_ = false;
    if (!divide_pso_) return;
    if (!ray_vertices_ && !MakeBuffer(ray_vertices_, kRayVertices * kRayStride, D3D12_RESOURCE_STATE_COMMON)) return;
    if (!ray_counters_ && !MakeBuffer(ray_counters_, kRayDraws * kRayCounter, D3D12_RESOURCE_STATE_COMMON)) return;
    uint64_t bytes = kRayDraws * kRayCounter;
    Alloc zeros = Upload(bytes, kRayCounter);
    std::memset(zeros.cpu, 0, bytes);
    Transition(ray_counters_.Get(), ray_counters_state_, D3D12_RESOURCE_STATE_COPY_DEST);
    L().cl->CopyBufferRegion(ray_counters_.Get(), 0, zeros.res, zeros.offset, bytes);
    ray_draws_.clear();
    ray_used_ = 0;
    ray_capture_ = true;
}

// vertices the draw streams out: triangles writing depth without alpha to mask, none past the scene's room. An alpha
// tested one is traced through its first fetch, the texture its shader opens with, else as solid. The base pass's
// opaque list keeps alpha blending on (07060706) while it writes depth, so blending doesn't rule a draw out
uint32_t D3D12Backend::RayVertices(const State& s, const DrawArgs& a, const PipelineKey& k,
                                   D3D12_PRIMITIVE_TOPOLOGY topo, uint32_t count, bool alpha_test, RayDraw& d) {
    if (!ray_capture_ || !Bits(k.depth_control, 2, 1) || (k.color_control & 0x10)) return 0;
    uint32_t triangles = 0;
    if (topo == D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST) triangles = count / 3;
    if (topo == D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) triangles = StripTriangles(a, count, k.strip_cut != 0);
    uint64_t vertices = uint64_t(triangles) * 3;
    if (!vertices) return 0;
    if (ray_draws_.size() >= kRayDraws || ray_used_ + vertices > kRayVertices) {
        static bool logged = false;
        if (!std::exchange(logged, true)) LOGR("D3D12: RTAO scene full, draws past it left out");
        return 0;
    }
    d.count = uint32_t(vertices);
    d.stream = kStreamPosition;
    FirstFetch f = s.ps ? Host(s.ps).first_fetch : FirstFetch{};
    if (alpha_test && f.reg >= 0) {
        d.alpha = true;
        d.stream = kStreamPosition + 1 + uint32_t(f.reg);
        // the first fetch's view leads the pixel shader's table
        d.caster[1] = L().binds.stages[1].table;
        d.caster[2] = std::bit_cast<uint32_t>(s.RegF(kRbAlphaRef));
        d.caster[3] = Bits(s.Reg(kRbColorControl), 0, 3) | uint32_t(f.x) << 4 | uint32_t(f.y) << 6;
    }
    return d.count;
}

// the draw's records after the last one's
void D3D12Backend::StreamOut(const DrawConstants& c, RayDraw d) {
    Transition(ray_vertices_.Get(), ray_vertices_state_, D3D12_RESOURCE_STATE_STREAM_OUT);
    Transition(ray_counters_.Get(), ray_counters_state_, D3D12_RESOURCE_STATE_STREAM_OUT);
    d.caster[0] = uint32_t(ray_used_);
    std::copy(c.ndc_scale, c.ndc_scale + 3, d.ndc_scale);
    std::copy(c.ndc_offset, c.ndc_offset + 3, d.ndc_offset);
    D3D12_STREAM_OUTPUT_BUFFER_VIEW v{};
    v.BufferLocation = ray_vertices_->GetGPUVirtualAddress() + ray_used_ * kRayStride;
    v.SizeInBytes = uint64_t(d.count) * kRayStride;
    v.BufferFilledSizeLocation = ray_counters_->GetGPUVirtualAddress() + ray_draws_.size() * kRayCounter;
    L().cl->SOSetTargets(0, 1, &v);
    ray_used_ += d.count;
    ray_draws_.push_back(d);
}

// one bottom level structure of the streamed out draws in view space, a geometry each in draw order, held once by the
// top level one the rays trace; their casters go up beside it
D3D12_GPU_VIRTUAL_ADDRESS D3D12Backend::BuildRayScene(const OcclusionArgs& a) {
    ComPtr<ID3D12GraphicsCommandList4> cl4;
    if (ray_draws_.empty() || FAILED(L().cl.As(&cl4))) return 0;
    DivideRecords(a);
    ray_casters_ = Upload(ray_draws_.size() * kCasterBytes, kCasterBytes);
    D3D12_GPU_VIRTUAL_ADDRESS vertices = ray_vertices_->GetGPUVirtualAddress();
    ray_geometry_.clear();
    for (size_t i = 0; i < ray_draws_.size(); i++) {
        const RayDraw& d = ray_draws_[i];
        std::memcpy(ray_casters_.cpu + i * kCasterBytes, d.caster, kCasterBytes);
        D3D12_RAYTRACING_GEOMETRY_DESC& g = ray_geometry_.emplace_back();
        g.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        g.Flags = d.alpha ? D3D12_RAYTRACING_GEOMETRY_FLAG_NONE : D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        g.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        g.Triangles.VertexCount = d.count;
        g.Triangles.VertexBuffer = {vertices + uint64_t(d.caster[0]) * kRayStride, kRayStride};
    }
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS bottom{};
    bottom.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    bottom.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    bottom.NumDescs = UINT(ray_geometry_.size());
    bottom.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    bottom.pGeometryDescs = ray_geometry_.data();
    // built from and read by the alpha tests
    Transition(ray_vertices_.Get(), ray_vertices_state_, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    if (!BuildStructure(cl4.Get(), bottom, ray_bottom_)) return 0;
    D3D12_RAYTRACING_INSTANCE_DESC instance{};
    instance.Transform[0][0] = 1;
    instance.Transform[1][1] = 1;
    instance.Transform[2][2] = 1;
    instance.InstanceMask = 0xFF;
    instance.AccelerationStructure = ray_bottom_->GetGPUVirtualAddress();
    Alloc held = Upload(sizeof(instance), D3D12_RAYTRACING_INSTANCE_DESCS_BYTE_ALIGNMENT);
    std::memcpy(held.cpu, &instance, sizeof(instance));
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS top{};
    top.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    top.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    top.NumDescs = 1;
    top.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    top.InstanceDescs = held.gpu;
    if (!BuildStructure(cl4.Get(), top, ray_top_)) return 0;
    return ray_top_->GetGPUVirtualAddress();
}

bool D3D12Backend::CreateDividePipeline() {
    D3D12_ROOT_PARAMETER p[2] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[1].Constants.Num32BitValues = kDivideConstants;
    p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.NumParameters = 2;
    rsd.pParameters = p;
    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> err;
    if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err))) return false;
    if (FAILED(dev_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                         IID_PPV_ARGS(&divide_root_)))) {
        return false;
    }
    std::vector<uint8_t> cs;
    if (!CompileHlsl(kDivideHlsl, L"cs_6_0", cs)) return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
    d.pRootSignature = divide_root_.Get();
    d.CS = {cs.data(), cs.size()};
    return SUCCEEDED(dev_->CreateComputePipelineState(&d, IID_PPV_ARGS(&divide_pso_)));
}

// each run of draws sharing a viewport divided into view space: a host clip position goes back through the draw's ndc
// mapping and the projection, linear in x, y and w
void D3D12Backend::DivideRecords(const OcclusionArgs& a) {
    Transition(ray_vertices_.Get(), ray_vertices_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12GraphicsCommandList* cl = L().cl.Get();
    cl->SetComputeRootSignature(divide_root_.Get());
    cl->SetPipelineState(divide_pso_.Get());
    cl->SetComputeRootUnorderedAccessView(0, ray_vertices_->GetGPUVirtualAddress());
    for (size_t i = 0; i < ray_draws_.size();) {
        const RayDraw& d = ray_draws_[i];
        uint32_t count = d.count;
        size_t end = i + 1;
        while (end < ray_draws_.size() && SameViewport(d, ray_draws_[end])) count += ray_draws_[end++].count;
        DivideConstants k{};
        k.scale[0] = a.proj[0] / d.ndc_scale[0];
        k.scale[1] = a.proj[1] / d.ndc_scale[1];
        k.offset[0] = -a.proj[0] * (d.ndc_offset[0] / d.ndc_scale[0] + a.proj[2]);
        k.offset[1] = -a.proj[1] * (d.ndc_offset[1] / d.ndc_scale[1] + a.proj[3]);
        for (uint32_t done = 0; done < count; done += kDivideChunk) {
            k.first = d.caster[0] + done;
            k.count = std::min(count - done, kDivideChunk);
            cl->SetComputeRoot32BitConstants(1, kDivideConstants, &k, 0);
            cl->Dispatch((k.count + 63) / 64, 1, 1);
        }
        i = end;
    }
    D3D12_RESOURCE_BARRIER uav{};
    uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    uav.UAV.pResource = ray_vertices_.Get();
    cl->ResourceBarrier(1, &uav);
    // the graphics pipeline is set again by the next draw
    Unbind();
}

// in built into dst; the barriers keep it after the last reads of dst and the scratch, and before the next
bool D3D12Backend::BuildStructure(ID3D12GraphicsCommandList4* cl4,
                                  const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& in,
                                  ComPtr<ID3D12Resource>& dst) {
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
    dev5_->GetRaytracingAccelerationStructurePrebuildInfo(&in, &info);
    if (!Grow(dst, info.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE)) return false;
    if (!Grow(ray_scratch_, info.ScratchDataSizeInBytes, D3D12_RESOURCE_STATE_COMMON)) return false;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC d{};
    d.Inputs = in;
    d.DestAccelerationStructureData = dst->GetGPUVirtualAddress();
    d.ScratchAccelerationStructureData = ray_scratch_->GetGPUVirtualAddress();
    D3D12_RESOURCE_BARRIER uav{};
    uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    cl4->ResourceBarrier(1, &uav);
    cl4->BuildRaytracingAccelerationStructure(&d, 0, nullptr);
    cl4->ResourceBarrier(1, &uav);
    return true;
}

// r holds at least bytes, made a quarter bigger so a growing scene seldom makes it again
bool D3D12Backend::Grow(ComPtr<ID3D12Resource>& r, uint64_t bytes, D3D12_RESOURCE_STATES state) {
    if (r && r->GetDesc().Width >= bytes) return true;
    if (r) Release(std::move(r));
    return MakeBuffer(r, bytes + bytes / 4, state);
}

bool D3D12Backend::MakeBuffer(ComPtr<ID3D12Resource>& r, uint64_t bytes, D3D12_RESOURCE_STATES state) {
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = BufferDesc(bytes);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r));
    if (SUCCEEDED(hr)) return true;
    LOGE("D3D12: no %llu byte RTAO buffer", static_cast<unsigned long long>(bytes));
    return false;
}

// Motion vectors

// the scene's colour target: its draws write motion beside it until the scene's end
void D3D12Backend::BeginMotion(const State& s, const MotionCamera& camera) {
    motion_.open = false;
    motion_.completed = false;
    Target* rt = ColorTarget(s, 0, TargetHeight(s));
    if (!rt || !EnsureMotionTargets(rt->w, rt->h, rt->samples)) {
        motion_.has_last = false;
        return;
    }
    float clip[16];
    ClipMatrix(camera, clip);
    if (!InvertMatrix(clip, motion_.inverse)) {
        motion_.has_last = false;
        return;
    }
    float* reproject = motion_.reproject;
    if (!motion_.has_last || !Reprojection(clip, motion_.last_clip, reproject)) {
        std::fill(reproject, reproject + 16, 0.0f);
        for (int i = 0; i < 4; i++) reproject[i * 5] = 1;
        taa_.reset = true;
    }
    if (cap_) {
        const float* p = camera.proj;
        const float* v = camera.view;
        const char* last = motion_.has_last ? "with" : "no";
        std::fprintf(cap_, "%04u motion begin: proj %g %g %g %g, view at %g %g %g, %s last\n", cap_i_++, p[0], p[5],
                     p[10], p[14], v[12], v[13], v[14], last);
    }
    std::memcpy(motion_.last_clip, clip, sizeof(clip));
    motion_.has_last = true;
    motion_camera_ = camera;
    MotionConstants c{};
    std::memcpy(c.reproject, reproject, sizeof(c.reproject));
    for (uint32_t prev = 0; prev < 2; prev++) {
        c.prev = prev;
        motion_.consts[prev] = UploadConstants(&c, sizeof(c));
    }
    motion_history_.Begin();
    Transition(motion_.drawn.Get(), motion_.drawn_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const float none[4] = {kNoMotion, kNoMotion, 0, 0};
    L().cl->ClearRenderTargetView(Rtv(kMotionRtv), none, 0, nullptr);
    motion_.rt_key = MapKey(*rt);
    motion_.width = rt->width;
    motion_.draws = 0;
    motion_.matched = 0;
    jitter_[0] = 0;
    jitter_[1] = 0;
    jittered_ = Taa() || (upscale_.scene && Fsr());
    if (jittered_) {
        float ratio = scale_ / rt->scale;
        uint32_t phases = uint32_t(std::ceil(kJitterPhases * ratio * ratio));
        uint32_t i = taa_.jitters++ % phases + 1;
        jitter_[0] = Halton(i, 2) - 0.5f;
        jitter_[1] = Halton(i, 3) - 0.5f;
    }
    after_jitter_[0] = 2 * jitter_[0] / rt->w;
    after_jitter_[1] = 2 * jitter_[1] / rt->h;
    motion_.open = true;
}

void D3D12Backend::EndMotion(const State& s) {
    if (!std::exchange(motion_.open, false)) return;
    uint32_t height = TargetHeight(s);
    Target* rt = ColorTarget(s, 0, height);
    Target* ds = DepthTarget(s, height);
    bool same = rt && ds && MapKey(*rt) == motion_.rt_key && ds->samples == motion_.samples;
    if (!same || ds->w != motion_.w || ds->h != motion_.h) {
        if (cap_) std::fprintf(cap_, "%04u motion: the scene's targets are no longer bound\n", cap_i_++);
        return;
    }
    Bound b{TargetWidth(s), height, rt->scale};
    DrawConstants d;
    FillDrawConstants(s, b, d);
    CompleteMotion(*ds, d);
    motion_.completed = true;
    if (cap_) {
        std::fprintf(cap_, "%04u motion: %u draws, %u matched to last frame\n", cap_i_++, motion_.draws,
                     motion_.matched);
        char name[32];
        std::snprintf(name, sizeof(name), "%04u_motion", cap_i_++);
        CapSave(motion_.done.Get(), motion_.done_state, kMotionFormat, 1, false, motion_.w, motion_.h, 50, name);
    }
}

// the scene's end: its motion completed, HDR RENDERING's glow and grade, then TAA over its colour target or FSR into
// the title's, then MOTION BLUR; once a frame
void D3D12Backend::EndScene(const State& s, const MotionBlur& blur, const HdrLook& look) {
    if (!motion_.open && !upscale_.scene) return;
    EndMotion(s);
    uint32_t height = TargetHeight(s);
    Target* rt = ColorTarget(s, 0, height);
    Target* ds = DepthTarget(s, height);
    bool own = upscale_.scene && rt;
    bool upscaled = own && Fsr();
    fsr::Frame f;
    // read before TAA's resolve, which sets the next reset
    bool inputs = generation_swap_ && !upscaled && rt && SceneInputs(*rt, ds, f);
    bool ours = motion_.completed && rt && MapKey(*rt) == motion_.rt_key;
    bool lit = own && rt->fmt == kBloomFormat && AddBloom(*rt, look);
    bool ms = rt && rt->samples > 1;
    // back into a single sampled scene for TAA and FSR; a multisampled one goes to the title's from bloom_
    if (lit && !ms) DrawStretched(bloom_.res[0].Get(), bloom_.state[0], kBloomFormat, *rt);
    Target* shown = rt;
    if (upscaled) {
        shown = Upscale(*rt, ds);
    } else {
        if (Taa() && ours) ResolveTemporal(*rt);
        else if (ours && sr::SmoothDither()) SmoothDither(*rt);
        bool from_bloom = lit && ms;
        if (own) {
            DXGI_FORMAT fmt = from_bloom ? kBloomFormat : ReadFormat(*rt);
            shown = SceneToTitle(*rt, ds, from_bloom ? bloom_.res[0].Get() : rt->res.Get(),
                                 from_bloom ? bloom_.state[0] : rt->state, fmt);
        }
    }
    if (inputs) PrepareGeneration(f);
    if (ours && shown && blur.scale > 0) BlurMotion(*shown, blur);
    upscale_.scene = false;
    jitter_[0] = 0;
    jitter_[1] = 0;
    jittered_ = false;
}

// FSR

// the render scale without FSR; with it the output's, as the scene alone is drawn at the render resolution
float D3D12Backend::BaseScale() const {
    float scale = app::RenderScale(guest_h_);
    if (!Fsr()) return scale;
    // the output's height in whole pixels, so the upscaled targets match the back buffer
    float out_h = std::round(scale * float(guest_h_) * 100.0f / float(app::Get().render_percent));
    return out_h / float(guest_h_);
}

float D3D12Backend::SceneScale() const {
    if (!Fsr()) return BaseScale();
    uint32_t percent = std::clamp(app::Get().render_percent, fsr::kMinPercent, fsr::kMaxPercent);
    // whole scene pixels in height, so a mode's own size lands exactly (a third of 2160 is 720)
    float out_h = BaseScale() * float(guest_h_);
    return std::round(out_h * fsr::SceneFraction(percent)) / float(guest_h_);
}

// the camera's pass begins: its full width targets at the scene's scale until its end
void D3D12Backend::BeginScene() { upscale_.scene = Fsr() || Hdr(); }

// the scene's colour upscaled into the title's target of its surface, which the rest of the frame draws on, and its
// depth over the title's, which the glow tests against
Target* D3D12Backend::Upscale(Target& scene, Target* depth) {
    fsr::Frame f;
    // while the scene's targets are still its own, which the motion's key names
    bool inputs = scene.samples == 1 && SceneInputs(scene, depth, f);
    upscale_.scene = false;
    Target* out = EnsureTarget(scene.surface, false, scene.width, scene.height);
    Target* out_depth = depth ? EnsureTarget(depth->surface, true, depth->width, depth->height) : nullptr;
    if (!out) return nullptr;
    ApplySpanClear(*out);
    bool ok = false;
    if (inputs && EnsureUpscaled(out->w, out->h)) {
        f.output = {upscale_.out.Get(), 0, upscale_.w, upscale_.h};
        Transition(upscale_.out.Get(), upscale_.out_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        ResolveDither(scene, f);
        ok = fsr::Upscale(L().cl.Get(), f);
        Begin();  // FSR's passes left their heaps and root signature bound
        if (ok) PrepareGeneration(f);
    }
    static int logged = -1;
    if (std::exchange(logged, int(ok)) != int(ok)) {
        if (ok) LOGR("FSR: upscaling %ux%u to %ux%u", scene.w, scene.h, out->w, out->h);
        else LOGR("FSR: not upscaling, %s", inputs ? "FSR failed" : "no motion vectors");
    }
    taa_.reset = !ok;
    const float shift[2] = {jitter_[0] / scene.w, jitter_[1] / scene.h};
    if (!ok) DrawStretched(scene.res.Get(), scene.state, ReadFormat(scene), *out);
    else if (!DrawSharpened(upscale_.out.Get(), upscale_.out_state, scene.res.Get(), ReadFormat(scene), shift, *out)) {
        DrawStretched(upscale_.out.Get(), upscale_.out_state, kUpscaledFormat, *out);
    }
    if (out_depth) CopyDepth(*depth, *out_depth);
    return out;
}

// HDR RENDERING without FSR: the scene's colour into the title's target of its surface, clamped there, and its depth
// over the title's
Target* D3D12Backend::SceneToTitle(Target& scene, Target* depth, ID3D12Resource* src, D3D12_RESOURCE_STATES& state,
                                   DXGI_FORMAT fmt) {
    upscale_.scene = false;
    Target* out = EnsureTarget(scene.surface, false, scene.width, scene.height);
    Target* out_depth = depth ? EnsureTarget(depth->surface, true, depth->width, depth->height) : nullptr;
    if (!out) return nullptr;
    ApplySpanClear(*out);
    // a multisampled scene the glow didn't resolve can't be read here
    if (src != scene.res.Get() || scene.samples == 1) DrawStretched(src, state, fmt, *out);
    if (out_depth) CopyDepth(*depth, *out_depth);
    return out;
}

// the scene's colour, depth and motion as FSR reads them, readable by shaders; false without this scene's motion
bool D3D12Backend::SceneInputs(Target& color, Target* depth, fsr::Frame& f) {
    if (!motion_.completed || !depth || MapKey(color) != motion_.rt_key) return false;
    // a multisampled scene's depth as one sample, which CompleteMotion wrote
    bool ms = motion_.samples > 1;
    ID3D12Resource* depth_res = ms ? motion_.depth.Get() : depth->res.Get();
    D3D12_RESOURCE_STATES& depth_state = ms ? motion_.depth_state : depth->state;
    DXGI_FORMAT depth_format = ms ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    f.color = {color.res.Get(), uint32_t(ReadFormat(color)), color.w, color.h};
    f.depth = {depth_res, uint32_t(depth_format), depth->w, depth->h};
    f.motion = {motion_.done.Get(), 0, motion_.w, motion_.h};
    f.camera = motion_camera_;
    f.jitter[0] = jitter_[0];
    f.jitter[1] = jitter_[1];
    f.reset = taa_.reset;
    f.index = presents_;
    Transition(color.res.Get(), color.state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(depth_res, depth_state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(motion_.done.Get(), motion_.done_state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    return true;
}

// Frame generation

// frames are generated from gameplay, never over the F10 panel
void D3D12Backend::PrepareGeneration(const fsr::Frame& f) {
    if (!generation_swap_) return;
    ConfigureGeneration(!sr::MenuOpen(), f.color.w, f.color.h);
    fsr::Prepare(L().cl.Get(), f);
    Begin();  // FSR's passes left their heaps and root signature bound
}

// once a frame before its present through frame generation's swap chain
void D3D12Backend::ConfigureGeneration(bool enabled, uint32_t render_w, uint32_t render_h) {
    upscale_.configured = presents_;
    fsr::Generation g;
    g.swap = swap_.Get();
    g.index = presents_;
    g.enabled = enabled;
    g.frames = sr::Get().frame_generation;
    g.render_w = render_w;
    g.render_h = render_h;
    g.rect[2] = swap_w_;
    g.rect[3] = swap_h_;
    g.w = swap_w_;
    g.h = swap_h_;
    g.format = hdr_out_ ? kHdr10Format : kSwapFormat;
    g.hdr = hdr_out_;
    if (enabled && EnsureHudless()) {
        g.hudless = hudless_.out[presents_ % 2].Get();
        hudless_.used = presents_;
    }
    fsr::Configure(g);
}

// the full screen target as the post effects leave it, before the HUD draws over it
void D3D12Backend::KeepHudless(const State& s) {
    if (!generation_swap_) return;
    Target* rt = ColorTarget(s, 0, TargetHeight(s));
    if (!rt || rt->width != guest_w_) return;
    D3D12_RESOURCE_DESC d = rt->res->GetDesc();
    // a multisampled frame is resolved into one sample
    bool resolve = d.SampleDesc.Count > 1;
    d.SampleDesc = {1, 0};
    d.Alignment = 0;
    D3D12_RESOURCE_DESC have{};
    if (hudless_.frame) have = hudless_.frame->GetDesc();
    if (have.Width != d.Width || have.Height != d.Height || have.Format != d.Format) {
        if (hudless_.frame) Release(std::move(hudless_.frame));
        d.Flags = D3D12_RESOURCE_FLAG_NONE;
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        hudless_.frame_state = D3D12_RESOURCE_STATE_COPY_DEST;
        HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, hudless_.frame_state, nullptr,
                                                   IID_PPV_ARGS(&hudless_.frame));
        if (FAILED(hr)) {
            LOGE("D3D12: no frame without the HUD");
            return;
        }
    }
    ApplySpanClear(*rt);
    if (resolve) {
        Transition(rt->res.Get(), rt->state, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
        Transition(hudless_.frame.Get(), hudless_.frame_state, D3D12_RESOURCE_STATE_RESOLVE_DEST);
        L().cl->ResolveSubresource(hudless_.frame.Get(), 0, rt->res.Get(), 0, ReadFormat(*rt));
    } else {
        Transition(rt->res.Get(), rt->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Transition(hudless_.frame.Get(), hudless_.frame_state, D3D12_RESOURCE_STATE_COPY_DEST);
        L().cl->CopyResource(hudless_.frame.Get(), rt->res.Get());
    }
    hudless_.frame_format = ReadFormat(*rt);
    hudless_.kept = presents_;
}

// the back buffer's size and format, made again when they change
bool D3D12Backend::EnsureHudless() {
    DXGI_FORMAT format = hdr_out_ ? kHdr10Format : kSwapFormat;
    if (hudless_.out[0] && hudless_.w == swap_w_ && hudless_.h == swap_h_ && hudless_.format == format) return true;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = TextureDesc(format, swap_w_, swap_h_);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    for (int i = 0; i < 2; i++) {
        if (hudless_.out[i]) Release(std::move(hudless_.out[i]));
        hudless_.out_state[i] = D3D12_RESOURCE_STATE_RENDER_TARGET;
        HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, hudless_.out_state[i], nullptr,
                                                   IID_PPV_ARGS(&hudless_.out[i]));
        if (FAILED(hr)) {
            LOGE("D3D12: no %ux%u back buffer without the HUD", swap_w_, swap_h_);
            hudless_.w = 0;
            return false;
        }
        dev_->CreateRenderTargetView(hudless_.out[i].Get(), nullptr, Rtv(kHudlessRtv + i));
    }
    hudless_.w = swap_w_;
    hudless_.h = swap_h_;
    hudless_.format = format;
    return true;
}

// the frame kept before the HUD as the back buffer shows the front buffer, else the front buffer itself
void D3D12Backend::DrawHudless(const xenos::TextureFetch& t) {
    Begin();  // RenderUi left ImGui's heap and root signature bound
    auto front = resolved_.find(ResolvedKey(t.base, 0));
    bool kept = hudless_.kept == presents_ && front != resolved_.end();
    uint32_t i = presents_ % 2;
    D3D12_CPU_DESCRIPTOR_HANDLE out = Rtv(kHudlessRtv + i);
    D3D12_CPU_DESCRIPTOR_HANDLE frame = out;
    DXGI_FORMAT frame_format = kSwapFormat;
    float black[4] = {0, 0, 0, 1};
    Transition(hudless_.out[i].Get(), hudless_.out_state[i], D3D12_RESOURCE_STATE_RENDER_TARGET);
    L().cl->ClearRenderTargetView(out, black, 0, nullptr);
    if (hdr_out_ && EnsureOutTargets()) {
        frame = Rtv(kOutRtv + kOutFrame);
        frame_format = kOutFrameFormat;
        Transition(out_[kOutFrame].Get(), out_state_[kOutFrame], D3D12_RESOURCE_STATE_RENDER_TARGET);
        L().cl->ClearRenderTargetView(frame, black, 0, nullptr);
    }
    L().cl->OMSetRenderTargets(1, &frame, FALSE, nullptr);
    if (kept) {
        // the title's shaders wrote the target in rgba order, which the front buffer's resolve and fetch undo
        const Resolved& r = front->second;
        uint32_t w = uint32_t(std::ceil(r.width * r.scale));
        uint32_t h = uint32_t(std::ceil(r.height * r.scale));
        BlitToSwap(hudless_.frame.Get(), hudless_.frame_state, hudless_.frame_format, frame_format, frame,
                   D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, w, h);
    } else {
        DrawFront(t, frame_format, frame);
    }
    if (frame.ptr != out.ptr) {
        Transition(out_[kOutFrame].Get(), out_state_[kOutFrame], D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
        ID3D12Resource* const src[3] = {out_[kOutFrame].Get(), nullptr, nullptr};
        const DXGI_FORMAT fmt[3] = {kOutFrameFormat, kSwapFormat, kSwapFormat};
        float p[8] = {paper_nits_, peak_nits_, 0, 0, 0, 0, 0, 0};
        Pass(kHdrHlsl, "hdr10", kHdr10Format, out, swap_w_, swap_h_, src, fmt, p, -1);
    }
    Transition(hudless_.out[i].Get(), hudless_.out_state[i], D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
}

// frame generation's swap chain made or dropped as the setting changes
void D3D12Backend::RecreateSwapChain() {
    Submit(true);
    for (auto& b : bb_) b.Reset();
    if (generation_swap_) fsr::DestroySwapChain(swap_.Get());
    swap_.Reset();
    if (!CreateSwapChain()) return;
    // ResizeSwap makes the back buffers' views and colour space again
    swap_w_ = 0;
    hdr_want_ = false;
    LOGR("FSR: frame generation's swap chain %s", generation_swap_ ? "in use" : "dropped");
}

bool D3D12Backend::EnsureUpscaled(uint32_t w, uint32_t h) {
    if (upscale_.out && upscale_.w == w && upscale_.h == h) return true;
    if (upscale_.out) Release(std::move(upscale_.out));
    upscale_.w = 0;
    upscale_.h = 0;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = TextureDesc(kUpscaledFormat, w, h);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    upscale_.out_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, upscale_.out_state, nullptr,
                                               IID_PPV_ARGS(&upscale_.out));
    if (FAILED(hr)) {
        LOGE("D3D12: no %ux%u FSR output", w, h);
        return false;
    }
    upscale_.w = w;
    upscale_.h = h;
    return true;
}

// src over the whole of out
void D3D12Backend::DrawStretched(ID3D12Resource* src, D3D12_RESOURCE_STATES& state, DXGI_FORMAT fmt, Target& out) {
    ID3D12PipelineState* pso = EnsurePassPipeline(kBlitHlsl, "blit", out.fmt, -1, "vs", out.samples);
    if (!pso) return;
    Transition(src, state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(out.res.Get(), out.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE rh = Rtv(out.view);
    L().cl->OMSetRenderTargets(1, &rh, FALSE, nullptr);
    D3D12_VIEWPORT vp{0, 0, float(out.w), float(out.h), 0, 1};
    D3D12_RECT sc{0, 0, LONG(out.w), LONG(out.h)};
    L().cl->RSSetViewports(1, &vp);
    L().cl->RSSetScissorRects(1, &sc);
    uint32_t views = AllocViews(kPsTextures);
    ShaderView(src, fmt, views);
    NullViews(views + 1, kPsTextures - 1);
    // the whole of src, its alpha kept, one tap, unscaled
    const float p[8] = {0, 0, 1, 1, 0, 1, 1, 1};
    FullScreen(pso, views, p);
}

// stencil is left: what draws on the title's targets after the scene clears it first
void D3D12Backend::CopyDepth(Target& from, Target& to) {
    ApplySpanClear(to);
    if (from.samples > 1 || to.samples > 1) {
        // multisampled, only from a scene target of the same size, as HDR RENDERING alone makes
        if (from.samples != to.samples || from.w != to.w || from.h != to.h) return;
        Transition(from.res.Get(), from.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Transition(to.res.Get(), to.state, D3D12_RESOURCE_STATE_COPY_DEST);
        L().cl->CopyResource(to.res.Get(), from.res.Get());
        return;
    }
    ID3D12PipelineState* pso = EnsurePassPipeline(kDepthCopyHlsl, "copy", DXGI_FORMAT_D32_FLOAT_S8X24_UINT, -1);
    if (!pso) return;
    Transition(from.res.Get(), from.state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(to.res.Get(), to.state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    uint32_t views = AllocViews(kPsTextures);
    TargetView(from.res.Get(), DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, 1, views);
    NullViews(views + 1, kPsTextures - 1);
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = Dsv(to.view);
    L().cl->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
    D3D12_VIEWPORT vp{0, 0, float(to.w), float(to.h), 0, 1};
    D3D12_RECT sc{0, 0, LONG(to.w), LONG(to.h)};
    L().cl->RSSetViewports(1, &vp);
    L().cl->RSSetScissorRects(1, &sc);
    const float p[8] = {float(from.w) / float(to.w), float(from.h) / float(to.h), 0, 0, 0, 0, 0, 0};
    FullScreen(pso, views, p);
}

bool D3D12Backend::EnsureMotionTargets(uint32_t w, uint32_t h, uint32_t samples) {
    if (motion_.done && motion_.w == w && motion_.h == h && motion_.samples == samples) return true;
    motion_.w = 0;
    motion_.h = 0;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = TextureDesc(kMotionFormat, w, h);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource>* res[2] = {&motion_.drawn, &motion_.done};
    D3D12_RESOURCE_STATES* state[2] = {&motion_.drawn_state, &motion_.done_state};
    for (int i = 0; i < 2; i++) {
        if (*res[i]) Release(std::move(*res[i]));
        *state[i] = D3D12_RESOURCE_STATE_RENDER_TARGET;
        d.SampleDesc.Count = i ? 1 : samples;
        HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, *state[i], nullptr,
                                                   IID_PPV_ARGS(&*res[i]));
        if (FAILED(hr)) {
            LOGE("D3D12: no %ux%u motion vector target", w, h);
            return false;
        }
        dev_->CreateRenderTargetView(res[i]->Get(), nullptr, Rtv(kMotionRtv + i));
    }
    if (motion_.depth) Release(std::move(motion_.depth));
    if (samples > 1) {
        D3D12_RESOURCE_DESC dd = TextureDesc(DXGI_FORMAT_R32_FLOAT, w, h);
        dd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        motion_.depth_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &dd, motion_.depth_state, nullptr,
                                                   IID_PPV_ARGS(&motion_.depth));
        if (FAILED(hr)) {
            LOGE("D3D12: no %ux%u depth for frame generation", w, h);
            return false;
        }
        dev_->CreateRenderTargetView(motion_.depth.Get(), nullptr, Rtv(kMotionDepthRtv));
    }
    motion_.w = w;
    motion_.h = h;
    motion_.samples = samples;
    return true;
}

// a draw that writes depth and its colour unblended, or a depth tested one blended by its alpha (foliage, glass)
bool D3D12Backend::MotionWanted(const State& s, const ShaderInfo& ps) const {
    constexpr uint32_t kOpaque = 0x00010001;
    constexpr uint32_t kAlphaBlend = 0x07060706;  // src alpha, one minus src alpha
    if (!motion_.open || !(ps.exports & 1) || !Bits(s.Reg(kRbColorMask), 0, 4)) return false;
    uint32_t depth = s.Reg(kRbDepthControl);
    bool tested = Bits(depth, 1, 1);
    bool writes_depth = tested && Bits(depth, 2, 1);
    uint32_t blend = s.Reg(kRbBlendControl0) & 0x1FFF1FFF;
    if (blend == kAlphaBlend) return tested;
    return writes_depth && blend == kOpaque;
}

// the draw's variants with motion, false when either failed to build
bool D3D12Backend::MotionVariants(const State& s, ShaderOptions vs_opt, ShaderOptions ps_opt, Variant*& vs,
                                  Variant*& ps) {
    vs_opt.motion = true;
    ps_opt.motion = true;
    Variant* moving_vs = EnsureVariant(s.vs, vs_opt);
    Variant* moving_ps = EnsureVariant(s.ps, ps_opt);
    if (!moving_vs || !moving_ps) return false;
    vs = moving_vs;
    ps = moving_ps;
    return true;
}

// a draw's signature, object position and the vertex constants its shader reads
D3D12Backend::MotionDraw D3D12Backend::FindMotionDraw(const State& s, const DrawArgs& a, const ShaderInfo& vs) const {
    // c4 to c7: the world view projection's rows, whose translation column is the object's origin in clip space
    constexpr uint32_t kWorldViewProj = 4;
    constexpr float kPlaceSteps = 16;  // a position's grid, so a still object's comes back the same each frame
    uint64_t stream = 0;
    uint64_t first = 0;
    if (!vs.fetches.empty() && a.streams) {
        stream = uint64_t(uintptr_t(a.streams[0].data));
        first = a.streams[0].first;
    }
    const uint64_t parts[6] = {uint64_t(uintptr_t(s.vs)), uint64_t(uintptr_t(a.indices)),
                               uint64_t(a.count) << 32 | a.start, uint64_t(uint32_t(a.base_vertex)), stream, first};
    MotionDraw m;
    m.signature = Hash64(parts, sizeof(parts));
    m.read[0] = vs.constants[0];
    m.read[1] = vs.constants[1];
    m.consts = s.consts;
    auto reads = [&](uint32_t constant) { return vs.constants[constant / 128] >> (constant / 2 % 64) & 1; };
    bool placed = reads(kWorldViewProj) && reads(kWorldViewProj + 2);
    double origin[4] = {};
    for (uint32_t r = 0; r < 4 && placed; r++) {
        float t = std::bit_cast<float>(Be32(s.consts + (kWorldViewProj + r) * 16 + 12));
        for (uint32_t c = 0; c < 4; c++) origin[c] += t * motion_.inverse[r][c];
    }
    placed = placed && std::isfinite(origin[3]) && origin[3] != 0;
    for (uint32_t i = 0; i < 3 && placed; i++) {
        m.pos[i] = float(std::round(origin[i] / origin[3] * kPlaceSteps) / kPlaceSteps);
        placed = std::isfinite(m.pos[i]);
    }
    m.placed = placed;
    return m;
}

// last frame's draw of the same signature and object, null when none; in draw order
const MotionHistory::Draw* D3D12Backend::MatchMotion(const MotionDraw& m) {
    MotionHistory::Draw& now = motion_history_.Record(m.signature, m.placed ? m.pos : nullptr, m.read, m.consts);
    const MotionHistory::Draw* last = motion_history_.Match(now);
    motion_.draws++;
    if (last) {
        motion_.matched++;
    } else if (cap_) {
        const char* kind = m.placed ? "placed" : "unplaced";
        std::fprintf(cap_, "     motion %s: no match, left to the depth's reprojection\n", kind);
    }
    return last;
}

// the draw's vertex constants last frame when one matches, else none. A lane binds slots FillMotion fills later
void D3D12Backend::BindMotion(const State& s, const DrawArgs& a, const ShaderInfo& vs) {
    MotionDraw m = FindMotionDraw(s, a, vs);
    D3D12_GPU_VIRTUAL_ADDRESS consts = L().const_gpu[kRootVsConsts];
    D3D12_GPU_VIRTUAL_ADDRESS mc = motion_.consts[0];
    if (OnRenderThread()) {
        const MotionHistory::Draw* last = MatchMotion(m);
        if (last) {
            Alloc up = Upload(kConstBytes, kCbAlign);
            motion_history_.Copy(*last, up.cpu);
            consts = up.gpu;
            mc = motion_.consts[1];
        }
    } else {
        Alloc prev = Upload(kConstBytes, kCbAlign);
        Alloc flags = Upload(sizeof(MotionConstants), kCbAlign);
        m.prev = prev.cpu;
        m.flags = flags.cpu;
        L().motion.push_back(m);
        consts = prev.gpu;
        mc = flags.gpu;
    }
    if (Latch(L().binds.roots[kRootPrevConsts], consts)) {
        L().cl->SetGraphicsRootConstantBufferView(kRootPrevConsts, consts);
    }
    if (Latch(L().binds.roots[kRootMotion], mc)) L().cl->SetGraphicsRootConstantBufferView(kRootMotion, mc);
}

// a lane's motion draws matched in draw order, their slots filled before its list runs
void D3D12Backend::FillMotion(Lane& lane) {
    MotionConstants c{};
    std::memcpy(c.reproject, motion_.reproject, sizeof(c.reproject));
    for (const MotionDraw& m : lane.motion) {
        const MotionHistory::Draw* last = MatchMotion(m);
        // unmatched, prev 0 leaves the previous constants unread
        if (last) motion_history_.Copy(*last, m.prev);
        c.prev = last ? 1 : 0;
        std::memcpy(m.flags, &c, sizeof(c));
    }
    lane.motion.clear();
}

void D3D12Backend::TargetView(ID3D12Resource* res, DXGI_FORMAT fmt, uint32_t samples, uint32_t slot) {
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = fmt;
    v.ViewDimension = samples > 1 ? D3D12_SRV_DIMENSION_TEXTURE2DMS : D3D12_SRV_DIMENSION_TEXTURE2D;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Texture2D.MipLevels = 1;
    dev_->CreateShaderResourceView(res, &v, ViewCpu(slot));
}

// kMotionHlsl into the completed target; d maps the title's ndc over the depth target as its draws did
void D3D12Backend::CompleteMotion(Target& depth, const DrawConstants& d) {
    bool ms = motion_.samples > 1;
    ID3D12PipelineState* pso = EnsurePassPipeline(kMotionHlsl, ms ? "motion_ms" : "motion", kMotionFormat, -1);
    ID3D12PipelineState* resolve = nullptr;
    if (ms) resolve = EnsurePassPipeline(kMotionHlsl, "depth_resolve", DXGI_FORMAT_R32_FLOAT, -1);
    if (!pso || (ms && !resolve)) return;
    Transition(depth.res.Get(), depth.state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(motion_.drawn.Get(), motion_.drawn_state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(motion_.done.Get(), motion_.done_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    uint32_t views = AllocViews(kPsTextures);
    uint32_t at = ms ? 2 : 0;
    NullViews(views, kPsTextures);
    TargetView(depth.res.Get(), DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, motion_.samples, views + at);
    TargetView(motion_.drawn.Get(), kMotionFormat, motion_.samples, views + at + 1);
    float c[24];
    std::memcpy(c, motion_.reproject, sizeof(motion_.reproject));
    // a pixel centre's host ndc back through the viewport to the title's; the host holds depth reversed,
    // 1 - (ndc depth * zs + zo)
    const float rest[8] = {2.0f / float(motion_.w) / d.ndc_scale[0], -2.0f / float(motion_.h) / d.ndc_scale[1],
                           (-1 - d.ndc_offset[0]) / d.ndc_scale[0], (1 - d.ndc_offset[1]) / d.ndc_scale[1],
                           -d.ndc_scale[2], 1 - d.ndc_offset[2], d.ndc_scale[0] * 0.5f, d.ndc_scale[1] * -0.5f};
    std::memcpy(c + 16, rest, sizeof(rest));
    ID3D12GraphicsCommandList* cl = L().cl.Get();
    D3D12_CPU_DESCRIPTOR_HANDLE rh = Rtv(kMotionRtv + 1);
    cl->OMSetRenderTargets(1, &rh, FALSE, nullptr);
    D3D12_VIEWPORT vp{0, 0, float(motion_.w), float(motion_.h), 0, 1};
    D3D12_RECT sc{0, 0, LONG(motion_.w), LONG(motion_.h)};
    cl->RSSetViewports(1, &vp);
    cl->RSSetScissorRects(1, &sc);
    cl->SetPipelineState(pso);
    cl->SetGraphicsRootConstantBufferView(kRootFlow, UploadConstants(c, sizeof(c)));
    cl->SetGraphicsRootDescriptorTable(kRootPsViews, ViewGuest(views));
    cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cl->DrawInstanced(3, 1, 0, 0);
    if (ms) {
        Transition(motion_.depth.Get(), motion_.depth_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        D3D12_CPU_DESCRIPTOR_HANDLE dh = Rtv(kMotionDepthRtv);
        cl->OMSetRenderTargets(1, &dh, FALSE, nullptr);
        cl->SetPipelineState(resolve);
        cl->DrawInstanced(3, 1, 0, 0);
    }
    Unbind();
}

// TAA

bool D3D12Backend::EnsureHistory(uint32_t w, uint32_t h) {
    if (taa_.history[0] && taa_.w == w && taa_.h == h) return true;
    taa_.w = 0;
    taa_.h = 0;
    taa_.reset = true;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = TextureDesc(kTaaFormat, w, h);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    for (int i = 0; i < 2; i++) {
        if (taa_.history[i]) Release(std::move(taa_.history[i]));
        taa_.state[i] = D3D12_RESOURCE_STATE_RENDER_TARGET;
        HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, taa_.state[i], nullptr,
                                                   IID_PPV_ARGS(&taa_.history[i]));
        if (FAILED(hr)) {
            LOGE("D3D12: no %ux%u TAA history", w, h);
            return false;
        }
        dev_->CreateRenderTargetView(taa_.history[i].Get(), nullptr, Rtv(kTaaRtv + i));
    }
    taa_.w = w;
    taa_.h = h;
    return true;
}

// the scene into this frame's history over last frame's, then sharpened back into the scene's target
void D3D12Backend::ResolveTemporal(Target& scene) {
    // multisampled with MSAA picked over TAA: the scene stays as drawn
    if (scene.samples > 1 || !EnsureHistory(scene.w, scene.h)) return;
    // a history older than the last present shows another view
    bool reset = taa_.reset || presents_ - taa_.last > 1;
    uint32_t prev = taa_.now;
    uint32_t now = prev ^ 1;
    Transition(scene.res.Get(), scene.state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(taa_.history[prev].Get(), taa_.state[prev], D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(motion_.done.Get(), motion_.done_state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(taa_.history[now].Get(), taa_.state[now], D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12Resource* const src[3] = {scene.res.Get(), taa_.history[prev].Get(), motion_.done.Get()};
    const DXGI_FORMAT fmt[3] = {ReadFormat(scene), kTaaFormat, kMotionFormat};
    const float p[8] = {jitter_[0] / scene.w, jitter_[1] / scene.h, reset ? 1.0f : 0.0f, 0, 0, 0, 0, 0};
    taa_.reset = !DrawPass(kTaaHlsl, "vs", "taa", kTaaFormat, Rtv(kTaaRtv + now), scene.w, scene.h, src, fmt, p, -1);
    if (taa_.reset) return;
    taa_.now = now;
    taa_.last = presents_;
    // the history keeps the scene's alpha, unjittered
    ID3D12Resource* history = taa_.history[now].Get();
    const float none[2] = {};
    bool sharpened = DrawSharpened(history, taa_.state[now], history, kTaaFormat, none, scene);
    if (!sharpened) DrawStretched(history, taa_.state[now], kTaaFormat, scene);
}

// MOTION BLUR

bool D3D12Backend::EnsureBlurred(uint32_t w, uint32_t h) {
    if (blurred_.res && blurred_.w == w && blurred_.h == h) return true;
    if (blurred_.res) Release(std::move(blurred_.res));
    blurred_ = {};
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = TextureDesc(kTaaFormat, w, h);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, blurred_.state, nullptr,
                                               IID_PPV_ARGS(&blurred_.res));
    if (FAILED(hr)) {
        LOGE("D3D12: no %ux%u motion blur target", w, h);
        return false;
    }
    dev_->CreateRenderTargetView(blurred_.res.Get(), nullptr, Rtv(kBlurRtv));
    blurred_.w = w;
    blurred_.h = h;
    return true;
}

// the scene smeared along this frame's motion, drawn aside and stretched back over itself
void D3D12Backend::BlurMotion(Target& out, const MotionBlur& blur) {
    if (out.samples > 1 || !EnsureBlurred(out.w, out.h)) return;
    Transition(out.res.Get(), out.state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(motion_.done.Get(), motion_.done_state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(blurred_.res.Get(), blurred_.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12Resource* const src[3] = {out.res.Get(), motion_.done.Get(), nullptr};
    const DXGI_FORMAT fmt[3] = {ReadFormat(out), kMotionFormat, kTaaFormat};
    const float p[8] = {blur.scale, blur.most, 0, 0, 0, 0, 0, 0};
    if (!DrawPass(kMotionBlurHlsl, "vs", "blur", kTaaFormat, Rtv(kBlurRtv), out.w, out.h, src, fmt, p, -1)) return;
    DrawStretched(blurred_.res.Get(), blurred_.state, kTaaFormat, out);
}

// HDR RENDERING

bool D3D12Backend::EnsureBloom(uint32_t w, uint32_t h) {
    if (bloom_.res[0] && bloom_.w == w && bloom_.h == h) return true;
    for (auto& r : bloom_.res) {
        if (r) Release(std::move(r));
    }
    bloom_ = {};
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    for (uint32_t i = 0; i < 3; i++) {
        uint32_t div = i ? 4 : 1;
        D3D12_RESOURCE_DESC d = TextureDesc(kBloomFormat, (w + div - 1) / div, (h + div - 1) / div);
        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, bloom_.state[i], nullptr,
                                                   IID_PPV_ARGS(&bloom_.res[i]));
        if (FAILED(hr)) {
            LOGE("D3D12: no %ux%u HDR glow target", w, h);
            return false;
        }
        dev_->CreateRenderTargetView(bloom_.res[i].Get(), nullptr, Rtv(kBloomRtv + i));
    }
    bloom_.w = w;
    bloom_.h = h;
    return true;
}

// the scene's glow spread at a quarter size and added over it, graded, into bloom_'s first texture
bool D3D12Backend::AddBloom(Target& scene, const HdrLook& look) {
    if (!EnsureBloom(scene.w, scene.h)) return false;
    ID3D12Resource* src = scene.res.Get();
    D3D12_RESOURCE_STATES* state = &scene.state;
    if (scene.samples > 1) {
        if (!EnsureBlurred(scene.w, scene.h)) return false;
        Transition(src, scene.state, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
        Transition(blurred_.res.Get(), blurred_.state, D3D12_RESOURCE_STATE_RESOLVE_DEST);
        L().cl->ResolveSubresource(blurred_.res.Get(), 0, src, 0, kBloomFormat);
        src = blurred_.res.Get();
        state = &blurred_.state;
    }
    Transition(src, *state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    auto to = [&](uint32_t i) {
        Transition(bloom_.res[i].Get(), bloom_.state[i], D3D12_RESOURCE_STATE_RENDER_TARGET);
        return Rtv(kBloomRtv + i);
    };
    auto from = [&](uint32_t i) {
        Transition(bloom_.res[i].Get(), bloom_.state[i], D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
        return bloom_.res[i].Get();
    };
    const DXGI_FORMAT fmt[3] = {kBloomFormat, kBloomFormat, kBloomFormat};
    uint32_t qw = (scene.w + 3) / 4;
    uint32_t qh = (scene.h + 3) / 4;
    ID3D12Resource* const in[3] = {src, nullptr, nullptr};
    const float none[8] = {};
    if (!DrawPass(kBloomHlsl, "vs", "bright", kBloomFormat, to(1), qw, qh, in, fmt, none, -1)) return false;
    // across then down, twice, ending in bloom_'s second texture
    for (uint32_t pass = 0; pass < 4; pass++) {
        bool down = pass & 1;
        ID3D12Resource* const spread_in[3] = {from(down ? 2 : 1), nullptr, nullptr};
        const float step[8] = {0, down ? 0 : look.spread * scene.h / scene.w, down ? look.spread : 0, 0, 0, 0, 0, 0};
        DrawPass(kBloomHlsl, "vs", "spread", kBloomFormat, to(down ? 1 : 2), qw, qh, spread_in, fmt, step, -1);
    }
    ID3D12Resource* const both[3] = {src, from(1), nullptr};
    const float p[8] = {look.saturation, look.contrast, look.brightness, look.spread > 0 ? 1.0f : 0.0f,
                        float(look.tint >> 16 & 0xFF) / 255, float(look.tint >> 8 & 0xFF) / 255,
                        float(look.tint & 0xFF) / 255, 0};
    return DrawPass(kBloomHlsl, "vs", "lit", kBloomFormat, to(0), scene.w, scene.h, both, fmt, p, -1);
}

// FSR's colour from the TAA history's first target, the scene with alpha to mask's dither averaged back
void D3D12Backend::ResolveDither(Target& scene, fsr::Frame& f, const char* entry) {
    if (!EnsureHistory(scene.w, scene.h)) return;
    Transition(taa_.history[0].Get(), taa_.state[0], D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12Resource* const src[3] = {scene.res.Get(), nullptr, motion_.done.Get()};
    const DXGI_FORMAT fmt[3] = {ReadFormat(scene), kTaaFormat, kMotionFormat};
    const float p[8] = {};
    if (!DrawPass(kTaaHlsl, "vs", entry, kTaaFormat, Rtv(kTaaRtv), scene.w, scene.h, src, fmt, p, -1)) return;
    Transition(taa_.history[0].Get(), taa_.state[0], D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    f.color = {taa_.history[0].Get(), uint32_t(kTaaFormat), scene.w, scene.h};
}

// no TAA or MSAA to average the dither: the scene with it averaged back, in place
void D3D12Backend::SmoothDither(Target& scene) {
    if (scene.samples > 1) return;
    Transition(scene.res.Get(), scene.state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(motion_.done.Get(), motion_.done_state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    fsr::Frame f;
    ResolveDither(scene, f, "undither");
    if (f.color.res) DrawStretched(taa_.history[0].Get(), taa_.state[0], kTaaFormat, scene);
}

// TAA's or FSR's frame into out through AMD CAS, alpha from alpha shift uv over, readable by shaders; false when its
// pipeline cannot be made
bool D3D12Backend::DrawSharpened(ID3D12Resource* src, D3D12_RESOURCE_STATES& state, ID3D12Resource* alpha,
                                 DXGI_FORMAT alpha_fmt, const float shift[2], Target& out) {
    static const std::string hlsl = std::string(kCasDefines) + kFfxA + kCasLoad + kFfxCas + kCasPass;
    // CasSetup (ffx_cas.h) without scaling, at sharpness 0, AMD's default with the least ringing
    constexpr float kSharpness = 0.0f;
    float sharp = -1.0f / std::lerp(8.0f, 5.0f, kSharpness);
    const float p[8] = {sharp, 0, 8, 0, shift[0], shift[1], 0, 0};
    Transition(src, state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(out.res.Get(), out.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12Resource* const views[3] = {src, alpha, nullptr};
    const DXGI_FORMAT fmt[3] = {kUpscaledFormat, alpha_fmt, kUpscaledFormat};
    return DrawPass(hlsl.c_str(), "vs", "cas", out.fmt, Rtv(out.view), out.w, out.h, views, fmt, p, -1);
}

// D3D Resolve: the target's rect to the texture at dst_base, held on the host and read in place of guest memory
void D3D12Backend::Resolve(const State& s, const ResolveArgs& r) {
    if (clouds_pending_ && sky_drawn_) {
        clouds_pending_ = false;
        VolumetricClouds(s, clouds_args_);
    }
    g_perf.resolves++;
    uint32_t height = std::max<uint32_t>(TargetHeight(s), uint32_t(r.rect.y2));
    Target* src = r.source < 4 ? ColorTarget(s, r.source, height) : DepthTarget(s, height);
    if (src) ApplySpanClear(*src);
    const xenos::FormatInfo& fi = xenos::Info(xenos::TexFormat(r.dst_format));
    if (src && src->range != 1 && ext_) ext_->Resolve(*this, *src);
    if (src && cap_) {
        std::fprintf(cap_, "%04u resolve %s %u to %08X format %u\n", cap_i_, src->depth ? "depth" : "colour",
                     src->surface.base, r.dst_base, r.dst_format);
        std::fprintf(cap_, "     rect %d %d %d %d at %d %d bias %d clear %X colour %g %g %g %g z %g\n", r.rect.x1,
                     r.rect.y1, r.rect.x2, r.rect.y2, r.dst_x, r.dst_y, r.exp_bias, r.clear, r.clear_color[0],
                     r.clear_color[1], r.clear_color[2], r.clear_color[3], r.clear_z);
        CapState(s);
        char name[48];
        std::snprintf(name, sizeof(name), "%04u_resolve_%08X", cap_i_++, r.dst_base);
        CapSave(*src, name, 1);
    }
    if (src && fi.block == 1 && fi.convert != xenos::Convert::Unsupported) {
        uint32_t w = std::max(r.dst_pitch, 1u);
        uint32_t h = std::max(r.dst_height, 1u);
        // a sun map level's resolve is read as the one sun map
        bool sun = SunMapTarget(src->depth, src->width);
        float scale = sun ? src->scale : scale_;
        uint64_t key = sun ? 0 : src->key;
        Resolved& dst = EnsureResolved(ResolvedKey(r.dst_base, key), fi.host, w, h, scale, r.dst_faces);
        dst.copied = -1;
        if (dst.res) CopyResolve(*src, dst, r);
        auto read = cpu_reads_.find(r.dst_base);
        if (read != cpu_reads_.end()) ReadBackResolve(read->second, dst);
    } else if (src) {
        static bool logged = false;
        if (!std::exchange(logged, true)) LOGR("D3D12: resolve to format %u left out", r.dst_format);
    }
    // the copy clears only the rect it copied, as a title resolving tile by tile needs
    if (src && r.clear) {
        const Rect& c = r.rect;
        bool whole = c.x1 <= 0 && c.y1 <= 0 && c.x2 >= int32_t(TargetWidth(s)) && c.y2 >= int32_t(height);
        D3D12_RECT host = HostRect(c, src->scale);
        uint8_t stencil = uint8_t(r.clear_stencil);
        ClearTarget(*src, r.clear, r.clear_color, r.clear_z, stencil, whole ? nullptr : &host, whole ? 0 : 1);
        if (whole) ClearSpan(*src, r.clear, r.clear_color, r.clear_z, stencil);
    }
}

bool Fits(const Resolved& r, DXGI_FORMAT format, uint32_t w, uint32_t h, uint32_t faces, float scale) {
    return r.res && r.format == format && r.width == w && r.height == h && r.faces == faces && r.scale == scale;
}

// the host texture read in place of guest memory; an address taking turns between formats or sizes (a depth and a
// colour resolve to one address each frame) keeps its other textures instead of making them every time
Resolved& D3D12Backend::EnsureResolved(uint64_t key, DXGI_FORMAT format, uint32_t w, uint32_t h, float scale,
                                       uint32_t faces) {
    constexpr size_t kSpares = 2;
    Resolved& dst = resolved_[key];
    if (Fits(dst, format, w, h, faces, scale)) return dst;
    for (auto it = spare_resolved_.find(key); it != spare_resolved_.end() && it->first == key;) {
        auto next = std::next(it);
        if (it->second.scale != scale) {
            DropSpare(it);
        } else if (Fits(it->second, format, w, h, faces, scale)) {
            std::swap(dst, it->second);
            return dst;
        }
        it = next;
    }
    if (dst.res) {
        if (spare_resolved_.count(key) == kSpares) DropSpare(spare_resolved_.find(key));
        spare_resolved_.emplace(key, std::move(dst));
        dst = {};
    }
    if (!free_rtv_.empty()) {
        dst.view = free_rtv_.back();
        free_rtv_.pop_back();
    }
    dst.format = format;
    dst.width = w;
    dst.height = h;
    dst.faces = faces;
    dst.scale = scale;
    uint32_t hw = uint32_t(std::ceil(w * scale));
    uint32_t hh = uint32_t(std::ceil(h * scale));
    D3D12_RESOURCE_DESC d = TextureDesc(format, hw, hh, faces);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    dst.state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, dst.state, nullptr, IID_PPV_ARGS(&dst.res));
    dev_->CreateRenderTargetView(dst.res.Get(), nullptr, Rtv(dst.view));
    return dst;
}

void D3D12Backend::DropSpare(std::unordered_multimap<uint64_t, Resolved>::iterator it) {
    Release(it->second.res);
    free_rtv_.push_back(it->second.view);
    spare_resolved_.erase(it);
}

// guest memory at base is read again
void D3D12Backend::DropResolved(uint32_t base) {
    std::erase_if(resolved_, [&](auto& entry) {
        Resolved& r = entry.second;
        if (uint32_t(entry.first) != base) return false;
        if (r.res) {
            Release(r.res);
            free_rtv_.push_back(r.view);
        }
        return true;
    });
    for (auto it = spare_resolved_.begin(); it != spare_resolved_.end();) {
        auto next = std::next(it);
        if (uint32_t(it->first) == base) DropSpare(it);
        it = next;
    }
    // a kept table may show the resolve
    Unbind();
}

// D3DX copies through guest memory: a resolve's copy is made here and kept like the resolve, any other copy leaves
// the destination to guest memory
void D3D12Backend::Copy(const CopyArgs& c) {
    xenos::TextureFetch src = xenos::DecodeTextureFetch(c.src);
    xenos::TextureFetch dst = xenos::DecodeTextureFetch(c.dst);
    if (!dst.base) {
        LatchCpuRead(c.src);
        return;
    }
    if (dst.mip_min || src.base == dst.base) return;
    std::vector<uint64_t> keys;  // the source's resolves, one per target key
    for (auto& [key, r] : resolved_) {
        if (uint32_t(key) == src.base && !src.mip_min && r.res) keys.push_back(key >> 32);
    }
    const xenos::FormatInfo& fi = xenos::Info(dst.format);
    if (keys.empty() || fi.convert == xenos::Convert::Unsupported) {
        DropResolved(dst.base);
        return;
    }
    // a block compressed destination is held uncompressed
    DXGI_FORMAT host = fi.block > 1 ? DXGI_FORMAT_R8G8B8A8_UNORM : fi.host;
    Rect from = c.src_rect;
    if (from.x2 <= from.x1 || from.y2 <= from.y1) from = {0, 0, int32_t(src.width), int32_t(src.height)};
    Rect to = c.dst_rect;
    if (to.x2 <= to.x1 || to.y2 <= to.y1) to = {0, 0, int32_t(dst.width), int32_t(dst.height)};
    for (uint64_t key : keys) {
        Resolved& out = EnsureResolved(ResolvedKey(dst.base, key), host, dst.width, dst.height, scale_);
        out.copied = int32_t(dst.format);
        if (out.res) CopyResolved(resolved_[ResolvedKey(src.base, key)], out, from, to);
    }
}

// from's rect over to's, filtered as D3DX's linear and box filters do
void D3D12Backend::CopyResolved(Resolved& from, Resolved& to, const Rect& src, const Rect& dst) {
    Transition(from.res.Get(), from.state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(to.res.Get(), to.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = Rtv(to.view);
    L().cl->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    float dw = (dst.x2 - dst.x1) * scale_;
    float dh = (dst.y2 - dst.y1) * scale_;
    D3D12_VIEWPORT vp{dst.x1 * scale_, dst.y1 * scale_, dw, dh, 0, 1};
    D3D12_RECT sc{0, 0, LONG(std::ceil(to.width * scale_)), LONG(std::ceil(to.height * scale_))};
    L().cl->RSSetViewports(1, &vp);
    L().cl->RSSetScissorRects(1, &sc);
    float w = float(from.width);
    float h = float(from.height);
    float uv[4] = {src.x1 / w, src.y1 / h, (src.x2 - src.x1) / w, (src.y2 - src.y1) / h};
    Blit(from.res.Get(), from.format, uv, false, true, 1, 1, to.format);
}

// a lock: resolves to the texture are read back from now on, when the host holds its texels as the guest's bytes
void D3D12Backend::LatchCpuRead(const uint32_t fetch[6]) {
    xenos::TextureFetch t = xenos::DecodeTextureFetch(fetch);
    const xenos::FormatInfo& fi = xenos::Info(t.format);
    bool same_bytes = fi.block == 1 && fi.convert == xenos::Convert::None && fi.host_bytes == fi.bytes;
    if (!t.base || t.mip_min || t.dimension != xenos::Dimension::D2 || !same_bytes) return;
    std::memcpy(cpu_reads_[t.base].fetch, fetch, sizeof(CpuRead::fetch));
}

// a resolve the CPU reads: its host texels into the next readback slot, unless the GPU is a whole ring behind
void D3D12Backend::ReadBackResolve(CpuRead& read, Resolved& from) {
    uint32_t slot = read.next;
    xenos::TextureFetch t = xenos::DecodeTextureFetch(read.fetch);
    // another texture took the address
    if (read.fence[slot] || !from.res || xenos::Info(t.format).host != from.format) return;
    D3D12_RESOURCE_DESC rd = from.res->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT64 bytes = 0;
    dev_->GetCopyableFootprints(&rd, 0, 1, 0, &fp, nullptr, nullptr, &bytes);
    ComPtr<ID3D12Resource>& buffer = read.buffer[slot];
    if (buffer && buffer->GetDesc().Width < bytes) Release(std::move(buffer));
    if (!buffer) {
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
        D3D12_RESOURCE_DESC bd = BufferDesc(bytes);
        HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                   nullptr, IID_PPV_ARGS(&buffer));
        if (FAILED(hr)) return;
    }
    Transition(from.res.Get(), from.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION to{buffer.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    to.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION texels{from.res.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    L().cl->CopyTextureRegion(&to, 0, 0, 0, &texels, nullptr);
    read.fence[slot] = fence_value_ + 1;
    read.row_pitch[slot] = fp.Footprint.RowPitch;
    read.scale[slot] = from.scale;
    read.next = (slot + 1) % kReadSlots;
}

// a host copy at scale into guest memory as the texture lays it out, each title texel the host texel at its centre
void WriteTexels(const uint8_t* p, uint32_t row_pitch, float scale, const xenos::TextureFetch& t) {
    uint32_t bytes = xenos::Info(t.format).bytes;
    uint32_t log2 = uint32_t(std::countr_zero(bytes));
    xenos::Level l = xenos::Levels(t)[0];
    uint8_t* memory = const_cast<uint8_t*>(Guest(l.address));
    uint32_t w = std::min(t.width, l.pitch_blocks);
    uint32_t h = std::min(t.height, l.rows_blocks);
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t* row = p + size_t((y + 0.5f) * scale) * row_pitch;
        for (uint32_t x = 0; x < w; x++) {
            uint8_t texel[16];
            std::memcpy(texel, row + size_t((x + 0.5f) * scale) * bytes, bytes);
            xenos::SwapEndian(texel, bytes, t.endian);
            uint32_t index = t.tiled ? xenos::TiledOffset2D(x, y, l.pitch_blocks, log2) : y * l.pitch_blocks + x;
            std::memcpy(memory + (size_t(index) << log2), texel, bytes);
        }
    }
}

// copies the GPU finished, oldest first per texture
void D3D12Backend::LandCpuReads() {
    uint64_t done = fence_->GetCompletedValue();
    for (auto& [base, read] : cpu_reads_) {
        xenos::TextureFetch t = xenos::DecodeTextureFetch(read.fetch);
        for (uint32_t i = 0; i < kReadSlots; i++) {
            uint32_t slot = (read.next + i) % kReadSlots;
            if (!read.fence[slot] || read.fence[slot] > done) continue;
            read.fence[slot] = 0;
            uint8_t* p = nullptr;
            if (FAILED(read.buffer[slot]->Map(0, nullptr, reinterpret_cast<void**>(&p)))) continue;
            WriteTexels(p, read.row_pitch[slot], read.scale[slot], t);
            D3D12_RANGE none{0, 0};
            read.buffer[slot]->Unmap(0, &none);
        }
    }
}

void D3D12Backend::CopyResolve(Target& src, Resolved& dst, const ResolveArgs& r) {
    bool ms = src.samples > 1;
    ID3D12PipelineState* pso = EnsureResolvePipeline(dst.format, ms);
    if (!pso) return;
    uint32_t views = AllocViews(kPsTextures);
    NullViews(views + 1, kPsTextures - 1);
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = src.depth ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : ReadFormat(src);
    v.ViewDimension = ms ? D3D12_SRV_DIMENSION_TEXTURE2DMS : D3D12_SRV_DIMENSION_TEXTURE2D;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    if (r.swap && !src.depth) v.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(2, 1, 0, 3);
    v.Texture2D.MipLevels = 1;
    Transition(src.res.Get(), src.state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    dev_->CreateShaderResourceView(src.res.Get(), &v, ViewCpu(views));
    Transition(dst.res.Get(), dst.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    // source in its own host pixels; destination in whole host pixels by HostRect's rule, so tiled resolves meet
    float ss = src.scale;
    float k = ss / dst.scale;
    Rect span{r.dst_x, r.dst_y, r.dst_x + r.rect.x2 - r.rect.x1, r.dst_y + r.rect.y2 - r.rect.y1};
    D3D12_RECT to = HostRect(span, dst.scale);
    float bias = src.depth ? 1.0f : std::exp2(float(r.exp_bias));
    float sx = r.rect.x1 * ss + (to.left - r.dst_x * dst.scale) * k;
    float sy = r.rect.y1 * ss + (to.top - r.dst_y * dst.scale) * k;
    float sw = (to.right - to.left) * k;
    float sh = (to.bottom - to.top) * k;
    float cb[kResolveConsts] = {sx, sy, sw, sh, float(src.samples), src.depth ? 1.0f : 0.0f, 0, bias};
    D3D12_GPU_VIRTUAL_ADDRESS addr = UploadConstants(cb, sizeof(cb));
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = Rtv(dst.view);
    if (dst.faces > 1) {
        D3D12_RENDER_TARGET_VIEW_DESC face{};
        face.Format = dst.format;
        face.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
        face.Texture2DArray.FirstArraySlice = r.dst_face;
        face.Texture2DArray.ArraySize = 1;
        dev_->CreateRenderTargetView(dst.res.Get(), &face, rtv);
    }
    L().cl->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    D3D12_VIEWPORT vp{float(to.left), float(to.top), float(to.right - to.left), float(to.bottom - to.top), 0, 1};
    D3D12_RECT sc{0, 0, LONG(std::ceil(dst.width * dst.scale)), LONG(std::ceil(dst.height * dst.scale))};
    L().cl->RSSetViewports(1, &vp);
    L().cl->RSSetScissorRects(1, &sc);
    L().cl->SetPipelineState(pso);
    L().cl->SetGraphicsRootConstantBufferView(kRootVsConsts, addr);
    L().cl->SetGraphicsRootConstantBufferView(kRootPsConsts, addr);
    L().cl->SetGraphicsRootDescriptorTable(kRootPsViews, ViewGuest(views));
    L().cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    L().cl->DrawInstanced(4, 1, 0, 0);
    Unbind();
}

// Present

void D3D12Backend::ResizeSwap() {
    HWND hwnd = static_cast<HWND>(app::Window());
    RECT rc;
    GetClientRect(hwnd, &rc);
    uint32_t w = std::max<LONG>(rc.right - rc.left, 1);
    uint32_t h = std::max<LONG>(rc.bottom - rc.top, 1);
    bool hdr = hdr_display_ && sr::Get().hdr_output;
    if (w == swap_w_ && h == swap_h_ && hdr == hdr_want_) return;
    Submit(true);
    for (auto& b : bb_) b.Reset();
    hdr_want_ = hdr;
    hdr_out_ = hdr && ResizeBackBuffers(w, h, kHdr10Format, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
    if (!hdr_out_) ResizeBackBuffers(w, h, kSwapFormat, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    if (hdr && !hdr_out_) LOGR("Display HDR: the swap chain can't show HDR10, SDR it is");
    for (int i = 0; i < kFrames; i++) {
        swap_->GetBuffer(i, IID_PPV_ARGS(&bb_[i]));
        dev_->CreateRenderTargetView(bb_[i].Get(), nullptr, Rtv(kRtvCount + i));
    }
    swap_w_ = w;
    swap_h_ = h;
}

// false when the swap chain can't present in that colour space
bool D3D12Backend::ResizeBackBuffers(uint32_t w, uint32_t h, DXGI_FORMAT fmt, DXGI_COLOR_SPACE_TYPE space) {
    UINT flags = tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    if (FAILED(swap_->ResizeBuffers(kFrames, w, h, fmt, flags))) return false;
    UINT support = 0;
    swap_->CheckColorSpaceSupport(space, &support);
    if (!(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)) return false;
    return SUCCEEDED(swap_->SetColorSpace1(space));
}

// the output the window's display has: a factory made before Windows HDR was switched no longer tells
void D3D12Backend::UpdateHdrDisplay() {
    HMONITOR mon = MonitorFromWindow(static_cast<HWND>(app::Window()), MONITOR_DEFAULTTONEAREST);
    if (mon == hdr_mon_ && factory_->IsCurrent()) return;
    hdr_mon_ = mon;
    ComPtr<IDXGIFactory4> fresh;
    if (!factory_->IsCurrent() && SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&fresh)))) factory_ = fresh;
    DXGI_OUTPUT_DESC1 desc{};
    bool found = FindOutput(factory_.Get(), mon, desc);
    hdr_display_ = found && desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    g_hdr_display = hdr_display_;
    bool known_peak = found && desc.MaxLuminance > 0 && desc.MaxLuminance <= kMaxPeakNits;
    peak_nits_ = known_peak ? desc.MaxLuminance : kDefaultPeakNits;
    paper_nits_ = SdrWhiteNits(mon);
    LOGR("Display HDR: %s, peak %.0f nits, SDR white %.0f nits", hdr_display_ ? "on" : "off", peak_nits_,
         paper_nits_);
}

bool D3D12Backend::CreateOutTarget(int i, DXGI_FORMAT fmt) {
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = TextureDesc(fmt, swap_w_, swap_h_);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    out_state_[i] = D3D12_RESOURCE_STATE_RENDER_TARGET;
    if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, out_state_[i], nullptr,
                                             IID_PPV_ARGS(&out_[i])))) {
        LOGE("d3d12: no %ux%u HDR10 output target", swap_w_, swap_h_);
        return false;
    }
    dev_->CreateRenderTargetView(out_[i].Get(), nullptr, Rtv(kOutRtv + i));
    return true;
}

// the HDR10 output's targets at the back buffers' size
bool D3D12Backend::EnsureOutTargets() {
    if (out_[kOutFrame] && out_[kOutPanel] && out_w_ == swap_w_ && out_h_ == swap_h_) return true;
    for (auto& o : out_) {
        if (o) Release(std::move(o));
    }
    out_w_ = swap_w_;
    out_h_ = swap_h_;
    return CreateOutTarget(kOutFrame, kOutFrameFormat) && CreateOutTarget(kOutPanel, kSwapFormat);
}

// the frame over its box in the window (FrameBox), bars around it, into target of format rtv
void D3D12Backend::BlitToSwap(ID3D12Resource* src, D3D12_RESOURCE_STATES& state, DXGI_FORMAT fmt, DXGI_FORMAT rtv,
                              D3D12_CPU_DESCRIPTOR_HANDLE target, UINT mapping, uint32_t w, uint32_t h) {
    ID3D12PipelineState* pso = EnsureResolvePipeline(rtv, false, true);
    if (!pso) return;
    D3D12_RESOURCE_STATES* src_state = &state;
    if (sr::Get().smaa) {
        Transition(src, state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
        if (ID3D12Resource* aa = Smaa(src, fmt, w, h)) {
            src = aa;
            src_state = &smaa_state_[2];
        }
    }
    ID3D12Resource* lut = GammaLut();
    L().cl->OMSetRenderTargets(1, &target, FALSE, nullptr);
    sr::Box box = sr::FrameBox(float(swap_w_), float(swap_h_));
    uint32_t views = AllocViews(kPsTextures);
    ShaderView(lut, kGammaLutFormat, views + 1);
    NullViews(views + 2, kPsTextures - 2);
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = fmt;
    v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    v.Shader4ComponentMapping = mapping;
    v.Texture2D.MipLevels = 1;
    Transition(src, *src_state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    dev_->CreateShaderResourceView(src, &v, ViewCpu(views));
    float cb[kResolveConsts] = {0, 0, float(w), float(h), 1, 0, 0, 0};
    uint32_t mode = std::min(sr::Get().colour_blind, 3u);
    if (mode) {
        std::array<float, 9> colour = ColourBlindMatrix(mode);
        for (int row = 0; row < 3; row++) std::memcpy(cb + 8 + row * 4, colour.data() + row * 3, 3 * sizeof(float));
        cb[11] = 1;
    }
    cb[15] = lut ? 1.0f : 0.0f;
    D3D12_GPU_VIRTUAL_ADDRESS addr = UploadConstants(cb, sizeof(cb));
    D3D12_VIEWPORT vp{box.x, box.y, box.w, box.h, 0, 1};
    D3D12_RECT sc{0, 0, LONG(swap_w_), LONG(swap_h_)};
    L().cl->RSSetViewports(1, &vp);
    L().cl->RSSetScissorRects(1, &sc);
    L().cl->SetPipelineState(pso);
    L().cl->SetGraphicsRootConstantBufferView(kRootVsConsts, addr);
    L().cl->SetGraphicsRootConstantBufferView(kRootPsConsts, addr);
    L().cl->SetGraphicsRootDescriptorTable(kRootPsViews, ViewGuest(views));
    L().cl->SetGraphicsRootDescriptorTable(kRootPsSamplers, LinearSamplers());
    L().cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    L().cl->DrawInstanced(4, 1, 0, 0);
    Unbind();
}

void D3D12Backend::RenderUi() {
    std::lock_guard lock(app::UiLock());
    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    if (app::kGame.ui) app::kGame.ui(fps_);
    ImGui::Render();
    ID3D12DescriptorHeap* uh[] = {ui_heap_.Get()};
    L().cl->SetDescriptorHeaps(1, uh);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), L().cl.Get());
}

// the front buffer, a resolve or a texture, into target of format rtv
void D3D12Backend::DrawFront(const xenos::TextureFetch& t, DXGI_FORMAT rtv, D3D12_CPU_DESCRIPTOR_HANDLE target) {
    auto resolved = resolved_.find(ResolvedKey(t.base, 0));
    if (resolved != resolved_.end()) {
        Resolved& r = resolved->second;
        uint32_t w = uint32_t(std::ceil(r.width * r.scale));
        uint32_t h = uint32_t(std::ceil(r.height * r.scale));
        BlitToSwap(r.res.Get(), r.state, r.format, rtv, target, ComponentMapping(t), w, h);
    } else if (Texture* tex = EnsureTexture(t)) {
        BlitToSwap(tex->res.Get(), tex->state, tex->format, rtv, target, ComponentMapping(t), t.width, t.height);
    }
}

// src readable: SMAA's blend of it, null when it can't run
ID3D12Resource* D3D12Backend::Smaa(ID3D12Resource* src, DXGI_FORMAT fmt, uint32_t w, uint32_t h) {
    static const std::string hlsl = std::string(kSmaaConfig) + kSmaaHlsl + kSmaaPasses;
    if (!EnsureSmaaLookups()) return nullptr;
    if (!EnsureSmaaTargets(fmt, w, h)) return nullptr;
    if (!DrawSmaaPasses(src, fmt, w, h, hlsl.c_str())) return nullptr;
    return smaa_[2].Get();
}

bool D3D12Backend::EnsureSmaaLookups() {
    // smaa_textures.h: area 160 x 560 in two channels, search 64 x 16 in one
    constexpr Lookup area{DXGI_FORMAT_R8G8_UNORM, 160, 560, 2, kSmaaArea};
    constexpr Lookup search{DXGI_FORMAT_R8_UNORM, 64, 16, 1, kSmaaSearch};
    static_assert(sizeof(kSmaaArea) == area.w * area.h * area.bpp);
    static_assert(sizeof(kSmaaSearch) == search.w * search.h * search.bpp);
    if (smaa_lut_[1]) return true;
    if (!CreateLookupTexture(smaa_lut_[0], area) || !CreateLookupTexture(smaa_lut_[1], search)) {
        smaa_lut_[0].Reset();
        smaa_lut_[1].Reset();
        return false;
    }
    return true;
}

// a lookup texture filled from l's data, left readable
bool D3D12Backend::CreateLookupTexture(ComPtr<ID3D12Resource>& r, const Lookup& l) {
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = TextureDesc(l.fmt, l.w, l.h);
    D3D12_RESOURCE_STATES st = D3D12_RESOURCE_STATE_COPY_DEST;
    if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, st, nullptr, IID_PPV_ARGS(&r)))) {
        return false;
    }
    uint32_t row = l.w * l.bpp;
    UploadRows(r.Get(), 0, std::vector<uint8_t>(l.data, l.data + size_t(row) * l.h), row);
    Transition(r.Get(), st, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    return true;
}

void D3D12Backend::SetGamma(const uint16_t* ramp) {
    std::copy_n(ramp, ramp_.size(), ramp_.begin());
    ramp_dirty_ = true;
}

// the ramp as 256 texels, null until the title sets one
ID3D12Resource* D3D12Backend::GammaLut() {
    if (!std::exchange(ramp_dirty_, false)) return gamma_lut_.Get();
    std::array<uint16_t, 256 * 4> texels;
    for (uint32_t i = 0; i < 256; i++) {
        texels[i * 4] = ramp_[i];
        texels[i * 4 + 1] = ramp_[256 + i];
        texels[i * 4 + 2] = ramp_[512 + i];
        texels[i * 4 + 3] = 0xFFFF;
    }
    if (gamma_lut_) Release(std::move(gamma_lut_));
    const Lookup l{kGammaLutFormat, 256, 1, 8, reinterpret_cast<const uint8_t*>(texels.data())};
    if (!CreateLookupTexture(gamma_lut_, l)) gamma_lut_.Reset();
    return gamma_lut_.Get();
}

bool D3D12Backend::EnsureSmaaTargets(DXGI_FORMAT fmt, uint32_t w, uint32_t h) {
    if (smaa_[2] && smaa_w_ == w && smaa_h_ == h && smaa_fmt_ == fmt) return true;
    smaa_w_ = smaa_h_ = 0;
    const DXGI_FORMAT f[kSmaaTargets] = {kSmaaEdgeFormat, kSmaaWeightFormat, fmt};
    for (int i = 0; i < kSmaaTargets; i++) {
        if (!CreateSmaaTarget(i, f[i], w, h)) {
            for (auto& r : smaa_) {
                if (r) Release(std::move(r));
            }
            return false;
        }
    }
    smaa_w_ = w;
    smaa_h_ = h;
    smaa_fmt_ = fmt;
    LOGR("D3D12: SMAA %ux%u", w, h);
    return true;
}

bool D3D12Backend::CreateSmaaTarget(int i, DXGI_FORMAT fmt, uint32_t w, uint32_t h) {
    if (smaa_[i]) Release(std::move(smaa_[i]));
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = TextureDesc(fmt, w, h);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    smaa_state_[i] = D3D12_RESOURCE_STATE_RENDER_TARGET;
    HRESULT hr = dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, smaa_state_[i], nullptr,
                                               IID_PPV_ARGS(&smaa_[i]));
    if (FAILED(hr)) return false;
    dev_->CreateRenderTargetView(smaa_[i].Get(), nullptr, SmaaView(i));
    return true;
}

// edges, blend weights, then the blend of src into smaa_[2], left readable
bool D3D12Backend::DrawSmaaPasses(ID3D12Resource* src, DXGI_FORMAT fmt, uint32_t w, uint32_t h, const char* hlsl) {
    // edge detection discards where there is no edge, so the edges start clear each frame
    const float clear[4] = {};
    float p[8] = {1.0f / w, 1.0f / h, float(w), float(h)};
    Transition(smaa_[0].Get(), smaa_state_[0], D3D12_RESOURCE_STATE_RENDER_TARGET);
    L().cl->ClearRenderTargetView(SmaaView(0), clear, 0, nullptr);
    ID3D12Resource* const edges[3] = {src, nullptr, nullptr};
    const DXGI_FORMAT edges_fmt[3] = {fmt, fmt, fmt};
    if (!DrawPass(hlsl, "vs_edges", "smaa_edges", kSmaaEdgeFormat, SmaaView(0), w, h, edges, edges_fmt, p, -1)) {
        return false;
    }
    Transition(smaa_[0].Get(), smaa_state_[0], D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(smaa_[1].Get(), smaa_state_[1], D3D12_RESOURCE_STATE_RENDER_TARGET);
    L().cl->ClearRenderTargetView(SmaaView(1), clear, 0, nullptr);
    ID3D12Resource* const weights[3] = {smaa_[0].Get(), smaa_lut_[0].Get(), smaa_lut_[1].Get()};
    const DXGI_FORMAT weights_fmt[3] = {kSmaaEdgeFormat, DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8_UNORM};
    bool drawn = DrawPass(hlsl, "vs_weights", "smaa_weights", kSmaaWeightFormat, SmaaView(1), w, h, weights,
                          weights_fmt, p, -1);
    if (!drawn) return false;
    Transition(smaa_[1].Get(), smaa_state_[1], D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    Transition(smaa_[2].Get(), smaa_state_[2], D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12Resource* const blend[3] = {src, smaa_[1].Get(), nullptr};
    const DXGI_FORMAT blend_fmt[3] = {fmt, kSmaaWeightFormat, fmt};
    if (!DrawPass(hlsl, "vs_blend", "smaa_blend", fmt, SmaaView(2), w, h, blend, blend_fmt, p, -1)) return false;
    Transition(smaa_[2].Get(), smaa_state_[2], D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    return true;
}

// HDR10: the frame and the panel into their own targets, then both into the back buffer, the panel at SDR white
void D3D12Backend::PresentHdr(const xenos::TextureFetch& t, D3D12_CPU_DESCRIPTOR_HANDLE bb) {
    D3D12_CPU_DESCRIPTOR_HANDLE frame = Rtv(kOutRtv + kOutFrame);
    D3D12_CPU_DESCRIPTOR_HANDLE panel = Rtv(kOutRtv + kOutPanel);
    float black[4] = {0, 0, 0, 1};
    float clear[4] = {0, 0, 0, 0};
    for (int i = 0; i < kOutTargets; i++) Transition(out_[i].Get(), out_state_[i], D3D12_RESOURCE_STATE_RENDER_TARGET);
    L().cl->ClearRenderTargetView(frame, black, 0, nullptr);
    L().cl->ClearRenderTargetView(panel, clear, 0, nullptr);
    DrawFront(t, kOutFrameFormat, frame);
    if (ext_) ext_->Presenting(*this);
    L().cl->OMSetRenderTargets(1, &panel, FALSE, nullptr);
    RenderUi();
    Begin();  // RenderUi left ImGui's heap and root signature bound
    for (int i = 0; i < kOutTargets; i++) {
        Transition(out_[i].Get(), out_state_[i], D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    }
    ID3D12Resource* const src[3] = {out_[kOutFrame].Get(), out_[kOutPanel].Get(), nullptr};
    const DXGI_FORMAT fmt[3] = {kOutFrameFormat, kSwapFormat, kSwapFormat};
    float p[8] = {paper_nits_, peak_nits_, 0, 0, 0, 0, 0, 0};
    Pass(kHdrHlsl, "hdr10", kHdr10Format, bb, swap_w_, swap_h_, src, fmt, p, -1);
}

// the frame and the UI into the back buffer, then shown
void D3D12Backend::ShowFrame(const xenos::TextureFetch& t) {
    uint32_t bi = swap_->GetCurrentBackBufferIndex();
    D3D12_RESOURCE_STATES bs = D3D12_RESOURCE_STATE_PRESENT;
    Transition(bb_[bi].Get(), bs, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE rh = Rtv(kRtvCount + bi);
    float black[4] = {0, 0, 0, 1};
    L().cl->ClearRenderTargetView(rh, black, 0, nullptr);
    if (!hdr_out_) {
        DrawFront(t, kSwapFormat, rh);
        if (ext_) ext_->Presenting(*this);
        RenderUi();
    } else if (EnsureOutTargets()) {
        PresentHdr(t, rh);
    }
    if (generation_swap_ && hudless_.used == presents_) DrawHudless(t);
    Transition(bb_[bi].Get(), bs, D3D12_RESOURCE_STATE_PRESENT);
    Submit(false);
    bool vsync = app::Get().vsync;
    if (generation_swap_ && upscale_.configured != presents_) ConfigureGeneration(false);
    HRESULT hr = swap_->Present(vsync ? 1 : 0, !vsync && tearing_ ? DXGI_PRESENT_ALLOW_TEARING : 0);
    if (FAILED(hr) && !std::exchange(present_failed_, true)) {
        uint32_t why = uint32_t(dev_->GetDeviceRemovedReason());
        LOGE("D3D12: present failed %08X, device removed for %08X", uint32_t(hr), why);
    }
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) lost_ = true;
}

void D3D12Backend::Present(const uint32_t front[6]) {
    xenos::TextureFetch t = xenos::DecodeTextureFetch(front);
    // a scene whose end never came leaves the next frame's targets at the output's scale
    upscale_.scene = false;
    if (cap_) {
        FinishCapture(t);
    } else if (g_capture.exchange(false)) {
        StartCapture();
    }
    UpdateHdrDisplay();
    if (GenerationWanted() != generation_wanted_) RecreateSwapChain();
    latency::Enable(generation_swap_);
    ResizeSwap();
    ShowFrame(t);
    latency::Submitted(latency_fence_, CurrentFrame().fence);

    for (auto& lane : lanes_) {
        for (const UploadChunk& c : lane->rings[frame_ % kFrames].list) g_perf.upload_bytes += c.used;
    }
    presents_++;
    frame_++;
    after_jitter_[0] = 0;
    after_jitter_[1] = 0;
    HashAhead();
    frame_textures_.clear();
    Frame& next = CurrentFrame();
    WaitFence(next.fence);
    LandCpuReads();
    next.alloc->Reset();
    next.garbage.clear();
    RecycleLanes();
    Recycle(next.texels);
    if (texturedumper::Update()) ReleasePackTextures();
    L().cl->Reset(next.alloc.Get(), nullptr);
    Begin();

    fps_frames_++;
    auto now = std::chrono::steady_clock::now();
    double secs = std::chrono::duration<double>(now - fps_start_).count();
    if (secs >= 0.5) {
        fps_ = fps_frames_ / secs;
        fps_frames_ = 0;
        fps_start_ = now;
    }
    if (diag::Perf()) LogPerf();
    if (BaseScale() != scale_ || SceneScale() != scene_scale_) {
        Submit(true);
        DropTargets();
        scale_ = BaseScale();
        scene_scale_ = SceneScale();
        taa_.reset = true;
        if (ext_) ext_->Reset(*this);
        LOGR("D3D12: render scale %.3f", scale_);
    }
    if (sr::Get().shadow_resolution != shadow_side_) {
        Submit(true);
        DropTargets();
        shadow_side_ = sr::Get().shadow_resolution;
    }
    if (app::Get().msaa != msaa_set_) {
        Submit(true);
        DropTargets();
        msaa_set_ = app::Get().msaa;
        msaa_ = Samples(msaa_set_);
        if (ext_) ext_->Reset(*this);
    }
    if (ext_ && ext_->Settings()) {
        Submit(true);
        DropTargets();
        ext_->Reset(*this);
    }
}

// Extension passes

// the draw state set since is set again by the next draw
void D3D12Backend::Unbind() {
    Lane& lane = L();
    std::fill(std::begin(lane.const_gpu), std::end(lane.const_gpu), 0);
    lane.binds = {};
    lane.tables[0].clear();
    lane.tables[1].clear();
    if (OnRenderThread()) unbinds_++;
}

// a copy of the target to read while drawing to it; a multisampled one is resolved into it
ID3D12Resource* D3D12Backend::Feedback(Target& t) {
    if (t.depth) return nullptr;
    bool ms = t.samples > 1;
    if (!t.fb) {
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC d = t.res->GetDesc();
        d.Flags = D3D12_RESOURCE_FLAG_NONE;
        d.SampleDesc.Count = 1;
        if (ms) d.Format = t.fmt;
        t.fb_state = D3D12_RESOURCE_STATE_COPY_DEST;
        if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, t.fb_state, nullptr,
                                                 IID_PPV_ARGS(&t.fb)))) {
            return nullptr;
        }
    }
    auto read = ms ? D3D12_RESOURCE_STATE_RESOLVE_SOURCE : D3D12_RESOURCE_STATE_COPY_SOURCE;
    auto write = ms ? D3D12_RESOURCE_STATE_RESOLVE_DEST : D3D12_RESOURCE_STATE_COPY_DEST;
    Transition(t.res.Get(), t.state, read);
    Transition(t.fb.Get(), t.fb_state, write);
    if (ms)
        L().cl->ResolveSubresource(t.fb.Get(), 0, t.res.Get(), 0, t.fmt);
    else
        L().cl->CopyResource(t.fb.Get(), t.res.Get());
    Transition(t.fb.Get(), t.fb_state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    return t.fb.Get();
}

// a full screen pipeline of hlsl's vs and entry, kept by its source; null when it cannot be made
ID3D12PipelineState* D3D12Backend::EnsurePassPipeline(const std::string& hlsl, const char* entry, DXGI_FORMAT rtv,
                                                      float blend, const char* vs_entry, uint32_t samples) {
    uint64_t seed = uint64_t(samples) << 16 | uint64_t(rtv) << 1 | (blend >= 0 ? 1 : 0);
    uint64_t key = Hash64(entry, std::strlen(entry), Hash64(hlsl.data(), hlsl.size(), seed));
    key = Hash64(vs_entry, std::strlen(vs_entry), key);
    auto& pso = pass_pipelines_[key];
    if (pso) return pso.Get();
    std::vector<uint8_t> vs;
    std::vector<uint8_t> ps;
    if (!CompileHlsl(std::string("#define ") + vs_entry + " main\n" + hlsl, L"vs_6_0", vs)) return nullptr;
    if (!CompileHlsl(std::string("#define ") + entry + " main\n" + hlsl, L"ps_6_0", ps)) return nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_.Get();
    d.VS = {vs.data(), vs.size()};
    d.PS = {ps.data(), ps.size()};
    D3D12_RENDER_TARGET_BLEND_DESC& b = d.BlendState.RenderTarget[0];
    b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    if (blend >= 0) {
        b.BlendEnable = TRUE;
        b.SrcBlend = b.SrcBlendAlpha = D3D12_BLEND_BLEND_FACTOR;
        b.DestBlend = b.DestBlendAlpha = D3D12_BLEND_INV_BLEND_FACTOR;
        b.BlendOp = b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    }
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = rtv;
    // a depth format: the pass writes depth alone, everywhere
    if (rtv == DXGI_FORMAT_D32_FLOAT_S8X24_UINT) {
        b.RenderTargetWriteMask = 0;
        d.NumRenderTargets = 0;
        d.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
        d.DSVFormat = rtv;
        d.DepthStencilState.DepthEnable = TRUE;
        d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    }
    d.SampleDesc.Count = samples;
    if (FAILED(dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso)))) return nullptr;
    return pso.Get();
}

void D3D12Backend::ShaderView(ID3D12Resource* res, DXGI_FORMAT fmt, uint32_t slot) {
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = res ? fmt : DXGI_FORMAT_R8G8B8A8_UNORM;
    v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Texture2D.MipLevels = 1;
    dev_->CreateShaderResourceView(res, &v, ViewCpu(slot));
}

// one triangle over the viewport: p in b1, the views table from t0, s0 linear and s1 point, both clamped
// s0 linear, s1 point, both clamped
D3D12_GPU_DESCRIPTOR_HANDLE D3D12Backend::LinearSamplers() {
    D3D12_SAMPLER_DESC linear{};
    linear.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    linear.AddressU = linear.AddressV = linear.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    linear.MaxLOD = D3D12_FLOAT32_MAX;
    D3D12_SAMPLER_DESC point = linear;
    point.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    D3D12_SAMPLER_DESC pair[2] = {linear, point};
    return SamplerTable(SamplerRun(pair, 2));
}

void D3D12Backend::FullScreen(ID3D12PipelineState* pso, uint32_t views, const float p[8]) {
    D3D12_GPU_DESCRIPTOR_HANDLE samplers = LinearSamplers();
    L().cl->SetPipelineState(pso);
    L().cl->SetGraphicsRootConstantBufferView(kRootFlow, UploadConstants(p, 8 * sizeof(float)));
    L().cl->SetGraphicsRootDescriptorTable(kRootPsViews, ViewGuest(views));
    L().cl->SetGraphicsRootDescriptorTable(kRootPsSamplers, samplers);
    L().cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    L().cl->DrawInstanced(3, 1, 0, 0);
    Unbind();
}

void D3D12Backend::Blit(ID3D12Resource* src, DXGI_FORMAT fmt, const float uvrect[4], bool gamma, bool alpha,
                        uint32_t taps, float mul, DXGI_FORMAT rtv) {
    ID3D12PipelineState* pso = EnsurePassPipeline(kBlitHlsl, "blit", rtv, -1);
    if (!pso) return;
    uint32_t views = AllocViews(kPsTextures);
    ShaderView(src, fmt, views);
    NullViews(views + 1, kPsTextures - 1);
    float p[8] = {uvrect[0], uvrect[1], uvrect[2], uvrect[3], gamma ? 1.0f : 0.0f, alpha ? 1.0f : 0.0f, float(taps),
                  mul};
    FullScreen(pso, views, p);
}

void D3D12Backend::Pass(const char* hlsl, const char* entry, DXGI_FORMAT rtv, D3D12_CPU_DESCRIPTOR_HANDLE rh,
                        uint32_t w, uint32_t h, ID3D12Resource* const src[3], const DXGI_FORMAT fmt[3],
                        const float p[8], float blend) {
    DrawPass(hlsl, "vs", entry, rtv, rh, w, h, src, fmt, p, blend);
}

bool D3D12Backend::DrawPass(const char* hlsl, const char* vs_entry, const char* entry, DXGI_FORMAT rtv,
                            D3D12_CPU_DESCRIPTOR_HANDLE rh, uint32_t w, uint32_t h, ID3D12Resource* const src[3],
                            const DXGI_FORMAT fmt[3], const float p[8], float blend) {
    ID3D12PipelineState* pso = EnsurePassPipeline(hlsl, entry, rtv, blend, vs_entry);
    if (!pso) return false;
    uint32_t views = AllocViews(kPsTextures);
    for (uint32_t i = 0; i < 3; i++) ShaderView(src[i], fmt[i], views + i);
    NullViews(views + 3, kPsTextures - 3);
    L().cl->OMSetRenderTargets(1, &rh, FALSE, nullptr);
    D3D12_VIEWPORT vp{0, 0, float(w), float(h), 0, 1};
    D3D12_RECT sc{0, 0, LONG(w), LONG(h)};
    L().cl->RSSetViewports(1, &vp);
    L().cl->RSSetScissorRects(1, &sc);
    if (blend >= 0) {
        float f[4] = {blend, blend, blend, blend};
        L().cl->OMSetBlendFactor(f);
    }
    FullScreen(pso, views, p);
    return true;
}

// Capture

void D3D12Backend::StartCapture() {
    // without XEX_CAPTURE_DIR, beside the exe
    std::filesystem::path root = diag::CaptureDir();
    if (root.empty()) root = app::ExeDir() / "captures";
    cap_dir_ = root / ("frame_" + std::to_string(presents_));
    std::error_code ec;
    std::filesystem::create_directories(cap_dir_, ec);
    cap_ = _wfopen((cap_dir_ / "draws.txt").c_str(), L"w");
    cap_i_ = 0;
    cap_rt_ = nullptr;
    cap_shaders_.clear();
    if (cap_) LOGR("capture: frame %llu into %ls", static_cast<unsigned long long>(presents_), cap_dir_.c_str());
}

// the frame ends: its last target and the picture presented saved
void D3D12Backend::FinishCapture(const xenos::TextureFetch& front) {
    CapStep(nullptr);
    auto resolved = resolved_.find(ResolvedKey(front.base, 0));
    if (resolved != resolved_.end()) {
        Resolved& r = resolved->second;
        uint32_t w = uint32_t(std::ceil(r.width * r.scale));
        uint32_t h = uint32_t(std::ceil(r.height * r.scale));
        CapSave(r.res.Get(), r.state, r.format, 1, false, w, h, 1, "present");
    }
    std::fclose(cap_);
    cap_ = nullptr;
    LOGR("capture: %u steps saved", cap_i_);
}

// the frame moves to another colour target: save the one it leaves
void D3D12Backend::CapStep(Target* rt) {
    if (rt == cap_rt_) return;
    if (cap_rt_) {
        char name[48];
        std::snprintf(name, sizeof(name), "%04u_%u_%ux%u", cap_i_, cap_rt_->surface.base, cap_rt_->width,
                      cap_rt_->height);
        CapSave(*cap_rt_, name, cap_rt_->range);
    }
    cap_rt_ = rt;
}

void D3D12Backend::CapSave(Target& t, const std::string& name, float mul) {
    DXGI_FORMAT view = t.depth ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : ReadFormat(t);
    CapSave(t.res.Get(), t.state, view, t.samples, t.depth, t.w, t.h, t.depth ? 1 : mul, name);
}

void D3D12Backend::Capture(Target& t, const char* tag, float mul) {
    if (!cap_) return;
    char name[48];
    std::snprintf(name, sizeof(name), "%04u_%s_%u", cap_i_++, tag, t.surface.base);
    CapSave(t, name, mul);
}

// the registers that pick a step's targets and how it blends and tests
void D3D12Backend::CapState(const State& s) {
    std::fprintf(cap_, "     colour %08X %08X %08X %08X mask %08X surface %08X depth %08X %08X blend %08X stencil %08X\n",
                 ColorInfo(s, 0), ColorInfo(s, 1), ColorInfo(s, 2), ColorInfo(s, 3), s.Reg(kRbColorMask),
                 s.Reg(kRbSurfaceInfo), s.Reg(kRbDepthInfo), s.Reg(kRbDepthControl), s.Reg(kRbBlendControl0),
                 s.Reg(kRbStencilRefMask));
}

// a fetch constant as the guest wrote it, and the first bytes of a small texture as the host decodes them
void D3D12Backend::CapFetch(const uint32_t fetch[6], const xenos::TextureFetch& t) {
    std::fprintf(cap_, "       fetch %08X %08X %08X %08X %08X %08X\n", fetch[0], fetch[1], fetch[2], fetch[3], fetch[4],
                 fetch[5]);
    constexpr uint32_t kSmallTexels = 256;
    constexpr size_t kShownBytes = 16;
    if (!t.base || t.width * t.height > kSmallTexels) return;
    std::vector<uint8_t> rows;
    uint32_t pitch = 0;
    xenos::LoadLevel(Guest(0), t, xenos::Levels(t)[0], 0, rows, pitch);
    std::fprintf(cap_, "       texels");
    for (size_t i = 0; i < std::min(rows.size(), kShownBytes); i++) std::fprintf(cap_, " %02X", rows[i]);
    std::fputc('\n', cap_);
}

// the float constants a shader reads, as the draw has them
void D3D12Backend::CapConstants(const char* stage, const uint8_t* be, const ShaderInfo& info) {
    bool relative = info.constants[0] == ~0ull && info.constants[1] == ~0ull;
    if (relative) std::fprintf(cap_, "     %s constants read relative\n", stage);
    for (uint32_t i = 0; i < 256; i++) {
        if (!relative && !(info.constants[i / 128] >> (i / 2 % 64) & 1)) continue;
        float v[4];
        for (uint32_t k = 0; k < 4; k++) {
            uint32_t bits = Be32(be + i * 16 + k * 4);
            std::memcpy(&v[k], &bits, 4);
        }
        std::fprintf(cap_, "     %s c%u %g %g %g %g\n", stage, i, v[0], v[1], v[2], v[3]);
    }
}

// each vertex fetch as the draw reads it, with the raw bytes of its element in the draw's first vertex
void D3D12Backend::CapStreams(const DrawArgs& a, const ShaderInfo& vs, uint32_t min, uint32_t max) {
    constexpr uint32_t kShownBytes = 16;
    std::fprintf(cap_, "     vertices %u to %u base %d\n", min, max, a.base_vertex);
    for (size_t k = 0; k < vs.fetches.size(); k++) {
        const StreamFetch& sf = a.streams[k];
        const VertexFetchConstant& f = sf.fetch;
        std::fprintf(cap_, "     vfetch %zu offset %u stride %u format %X swizzle %03X endian %u size %u", k, f.address,
                     f.stride, f.format, f.swizzle, sf.endian, sf.size);
        int64_t at = (int64_t(min) + a.base_vertex) * f.stride + f.address;
        if (sf.data && at >= sf.first && at + kShownBytes <= sf.size) {
            const uint8_t* p = sf.data + (at - sf.first);
            std::fprintf(cap_, " bytes");
            for (uint32_t i = 0; i < kShownBytes; i++) std::fprintf(cap_, " %02X", p[i]);
        }
        std::fputc('\n', cap_);
    }
}

// a shader's HLSL as the draw used it, once per capture in the shaders folder, named by its key in draws.txt
void D3D12Backend::CapShader(const Shader* sh, const ShaderOptions& opt, uint64_t key) {
    if (!cap_shaders_.insert(key).second) return;
    ShaderInfo info;
    std::string hlsl = TranslateShader(sh->stage, sh->code.data(), sh->code.size(), opt, info);
    std::filesystem::path dir = cap_dir_ / "shaders";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx.hlsl", static_cast<unsigned long long>(key));
    std::ofstream(dir / name, std::ios::binary) << hlsl;
}

// drawn into an 8 bit copy, read back and written as a BMP; waits for the GPU
void D3D12Backend::CapSave(ID3D12Resource* res, D3D12_RESOURCE_STATES& state, DXGI_FORMAT view, uint32_t samples,
                           bool depth, uint32_t w, uint32_t h, float mul, const std::string& name) {
    constexpr DXGI_FORMAT kBgra = DXGI_FORMAT_B8G8R8A8_UNORM;
    ID3D12PipelineState* pso = EnsureResolvePipeline(kBgra, samples > 1);
    if (!pso || !w || !h || free_rtv_.empty()) return;
    ComPtr<ID3D12Resource> copy;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = TextureDesc(kBgra, w, h);
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_RESOURCE_STATES copy_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, copy_state, nullptr, IID_PPV_ARGS(&copy))))
        return;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT64 total = 0;
    dev_->GetCopyableFootprints(&d, 0, 1, 0, &fp, nullptr, nullptr, &total);
    ComPtr<ID3D12Resource> readback;
    D3D12_HEAP_PROPERTIES rp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC bd = BufferDesc(total);
    if (FAILED(dev_->CreateCommittedResource(&rp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                             IID_PPV_ARGS(&readback))))
        return;
    uint32_t rtv = free_rtv_.back();
    dev_->CreateRenderTargetView(copy.Get(), nullptr, Rtv(rtv));
    uint32_t views = AllocViews(kPsTextures);
    NullViews(views + 1, kPsTextures - 1);
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = view;
    v.ViewDimension = samples > 1 ? D3D12_SRV_DIMENSION_TEXTURE2DMS : D3D12_SRV_DIMENSION_TEXTURE2D;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Texture2D.MipLevels = 1;
    Transition(res, state, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    dev_->CreateShaderResourceView(res, &v, ViewCpu(views));
    float cb[kResolveConsts] = {0, 0, float(w), float(h), float(samples), depth ? 1.0f : 0.0f, mul, 0};
    D3D12_GPU_VIRTUAL_ADDRESS addr = UploadConstants(cb, sizeof(cb));
    D3D12_CPU_DESCRIPTOR_HANDLE rh = Rtv(rtv);
    L().cl->OMSetRenderTargets(1, &rh, FALSE, nullptr);
    D3D12_VIEWPORT vp{0, 0, float(w), float(h), 0, 1};
    D3D12_RECT sc{0, 0, LONG(w), LONG(h)};
    L().cl->RSSetViewports(1, &vp);
    L().cl->RSSetScissorRects(1, &sc);
    L().cl->SetPipelineState(pso);
    L().cl->SetGraphicsRootConstantBufferView(kRootVsConsts, addr);
    L().cl->SetGraphicsRootConstantBufferView(kRootPsConsts, addr);
    L().cl->SetGraphicsRootDescriptorTable(kRootPsViews, ViewGuest(views));
    L().cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    L().cl->DrawInstanced(4, 1, 0, 0);
    Transition(copy.Get(), copy_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION dst{readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    dst.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION src{copy.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    L().cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    Submit(true);
    uint8_t* p = nullptr;
    if (FAILED(readback->Map(0, nullptr, reinterpret_cast<void**>(&p)))) return;
    std::vector<uint8_t> px(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; y++) std::memcpy(&px[size_t(y) * w * 4], p + size_t(y) * fp.Footprint.RowPitch, w * 4);
    readback->Unmap(0, nullptr);
    WriteBmp(cap_dir_ / (name + ".bmp"), w, h, px);
}

// Queries

void D3D12Backend::BeginQuery(uint32_t q) {
    q %= kQueryCount;
    if (!queries_[q].open) open_queries_++;
    queries_[q] = {0, true};
    query_scale_ = 1;
    L().cl->BeginQuery(query_heap_.Get(), D3D12_QUERY_TYPE_OCCLUSION, q);
}

void D3D12Backend::EndQuery(uint32_t q) {
    q %= kQueryCount;
    if (!queries_[q].open) return;
    queries_[q].open = false;
    queries_[q].scale = query_scale_;
    open_queries_--;
    L().cl->EndQuery(query_heap_.Get(), D3D12_QUERY_TYPE_OCCLUSION, q);
    L().cl->ResolveQueryData(query_heap_.Get(), D3D12_QUERY_TYPE_OCCLUSION, q, 1, query_read_.Get(), q * 8ull);
    // resolved in the next submission
    queries_[q].fence = fence_value_ + 1;
}

bool D3D12Backend::QueryResult(uint32_t q, uint32_t& samples) {
    q %= kQueryCount;
    const Query& query = queries_[q];
    if (query.open || !query.fence) return false;
    // the title waits on a result of the frame still being recorded: hand that much to the GPU
    if (query.fence > fence_value_) Submit(true);
    if (fence_->GetCompletedValue() < query.fence) return false;
    D3D12_RANGE range{q * 8ull, q * 8ull + 8};
    uint64_t* p = nullptr;
    if (FAILED(query_read_->Map(0, &range, reinterpret_cast<void**>(&p)))) return false;
    // the title compares counts in its own samples; any sample seen counts, as rounding hid jittered slivers
    samples = uint32_t(std::min<double>(std::ceil(double(p[q]) / query.scale), UINT32_MAX));
    D3D12_RANGE none{0, 0};
    query_read_->Unmap(0, &none);
    return true;
}

}  // namespace

std::unique_ptr<Backend> CreateBackend() { return std::make_unique<D3D12Backend>(); }

ListedProgress ListedPipelines() { return {g_listed_done.load(), g_listed_queued.load()}; }

// slots below a bound one get the null target format, as BindTargets gives them
void RecordDraw(const RecordedDraw& d) {
    ListedPipeline e;
    e.vs_shader = d.vs_shader;
    e.vs_opt = d.vs_opt;
    e.vs_opt.sampler_heap = true;
    if (d.ps_shader) {
        e.ps_shader = d.ps_shader;
        e.ps_opt = d.ps_opt;
        e.ps_opt.sampler_heap = true;
    }
    PipelineKey& k = e.key;
    for (uint32_t i = 0; i < 4; i++) {
        if (!d.rt_formats[i]) continue;
        for (uint32_t j = 0; j < i; j++) {
            if (!k.rt_formats[j]) k.rt_formats[j] = kNullRtvFormat;
        }
        k.rt_formats[i] = d.rt_formats[i];
    }
    if (d.depth) k.ds_format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    k.samples = 0;
    std::copy(std::begin(d.blend), std::end(d.blend), k.blend);
    k.color_mask = d.color_mask;
    k.color_control = d.color_control;
    k.depth_control = d.depth_control;
    k.stencil = d.stencil;
    k.su_mode = d.su_mode;
    std::copy(std::begin(d.poly_offset), std::end(d.poly_offset), k.poly_offset);
    k.topology = d.topology;
    if (d.strip_cut) k.strip_cut = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF;
    k.stream_out = d.stream_out;
    if (d.motion) k.motion = kMotionFormat;
    k.title_samples = d.title_samples;
    WriteRecorded(e);
}

// unordered_map nodes stay put, so the build threads keep pointers into code
void StartListedPipelines() {
    ListedShaders& l = Listed();
    std::lock_guard lock(g_listed_lock);
    if (l.started || !l.live) return;
    l.started = true;
    for (const ArchiveShader& a : ArchiveShaders()) {
        l.code.try_emplace(a.hash, ListedCode{a.stage, a.code.data(), a.code.size()});
    }
    QueueAll(l);
}

void QueueListed(const Shader& s) {
    ListedShaders& l = Listed();
    std::lock_guard lock(g_listed_lock);
    if (!l.code.try_emplace(s.hash, ListedCode{s.stage, s.code.data(), s.code.size()}).second || !l.started) return;
    auto uses = l.uses.find(s.hash);
    if (uses == l.uses.end()) return;
    for (size_t i : uses->second) QueueEntry(l, i);
}

// the next loading screen holds for what the last renderer's builds left
void ListPipelinesFor(ShaderTarget target) {
    ListedShaders& l = Listed();
    std::lock_guard lock(g_listed_lock);
    l.target = target;
    l.live = true;
    g_listed_generation++;
    if (!l.started) return;
    std::fill(l.queued.begin(), l.queued.end(), false);
    l.variants_queued.clear();
    QueueAll(l);
}

}  // namespace gpu

bool sr::RayTracing() { return gpu::g_ray_tracing; }
