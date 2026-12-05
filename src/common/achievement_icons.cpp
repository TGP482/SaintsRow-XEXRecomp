// A 2D draw binds its texture by index (Draw2D_Texture); the render thread looks the index up with Texture_Entry and
// sets entry +4's record +0x44 as the D3D texture. Our indices start past the game's, each answered with an entry
// of our own whose texture is the picture as linear 8888 texels in physical memory.
#include "common/achievement_icons.h"

#include <bit>
#include <map>
#include <mutex>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "kernel/memory.h"
#include "xam/xam.h"
#include "xdk/hle.h"

using namespace kernel;
using Microsoft::WRL::ComPtr;

namespace {

constexpr int32_t kFirstIndex = 0x40000000;
// texture table entry: +4 the bitmap record, whose +0x44 is the D3D texture
constexpr uint32_t kEntryRecord = 0x4;
constexpr uint32_t kEntryBytes = 0x14;
constexpr uint32_t kRecordTexture = 0x44;
constexpr uint32_t kRecordBytes = 0x48;
// D3D texture: +0x1C the six fetch constant dwords
constexpr uint32_t kTextureFetch = 0x1C;
constexpr uint32_t kTextureBytes = 0x34;
// fetch constant: dword 0 type texture and pitch in 32 texel units, 1 format 8888 and the base, 2 size,
// 3 swizzle xyzw, 5 dimension 2D
constexpr uint32_t kFetchTexture = 2;
constexpr uint32_t kPitchShift = 22;
constexpr uint32_t kPitchUnit = 32;
constexpr uint32_t kFormat8888 = 6;
constexpr uint32_t kHeightShift = 13;
constexpr uint32_t kSwizzleXyzw = 0xD10;
constexpr uint32_t kDimension2D = 0x200;
// 2D vertex, 0x1C bytes: x, y, two unused, colour as A then R, G, B halved, u, v
constexpr uint32_t kVertexBytes = 0x1C;
constexpr uint32_t kVertexColour = 0x10;
constexpr uint32_t kVertexU = 0x14;
constexpr uint32_t kVertexV = 0x18;
constexpr uint32_t kTextureGrey = 0x80;  // the textured 2D shader doubles the colour
constexpr uint32_t kDimGrey = 0x38;

std::mutex g_lock;
std::vector<uint32_t> g_entries;  // by index past kFirstIndex
std::map<uint32_t, int32_t> g_indices;  // SPA picture to index, -1 when it could not be made

bool Decode(const std::vector<uint8_t>& png, std::vector<uint8_t>& bgra, UINT& w, UINT& h) {
    static const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    (void)com;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    if (png.empty()) return false;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (SUCCEEDED(hr)) hr = wic->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromMemory(const_cast<BYTE*>(png.data()), DWORD(png.size()));
    if (SUCCEEDED(hr)) hr = wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder);
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = wic->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr)) {
        hr = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                   WICBitmapPaletteTypeCustom);
    }
    if (SUCCEEDED(hr)) hr = converter->GetSize(&w, &h);
    if (FAILED(hr)) return false;
    bgra.resize(size_t(w) * h * 4);
    return SUCCEEDED(converter->CopyPixels(nullptr, w * 4, UINT(bgra.size()), bgra.data()));
}

// the texels as R, G, B, A bytes in rows of pitch texels; the texture table entry, 0 on failure
uint32_t MakeEntry(const std::vector<uint8_t>& bgra, uint32_t w, uint32_t h) {
    uint32_t pitch = (w + kPitchUnit - 1) / kPitchUnit * kPitchUnit;
    uint32_t texels = mem::AllocPhysical(pitch * h * 4, 0, 0, 0xFFFFFFFF, 4096);
    uint32_t block = mem::AllocSystem(kEntryBytes + kRecordBytes + kTextureBytes);
    if (!texels || !block) return 0;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t* p = &bgra[(size_t(y) * w + x) * 4];
            uint32_t at = texels + (y * pitch + x) * 4;
            W8(at, p[2]);
            W8(at + 1, p[1]);
            W8(at + 2, p[0]);
            W8(at + 3, p[3]);
        }
    }
    uint32_t record = block + kEntryBytes;
    uint32_t texture = record + kRecordBytes;
    W32(block + kEntryRecord, record);
    W32(record + kRecordTexture, texture);
    uint32_t fetch = texture + kTextureFetch;
    W32(fetch, kFetchTexture | (pitch / kPitchUnit) << kPitchShift);
    W32(fetch + 4, mem::PhysicalFromVirtual(texels) | kFormat8888);
    W32(fetch + 8, (w - 1) | (h - 1) << kHeightShift);
    W32(fetch + 12, kSwizzleXyzw);
    W32(fetch + 20, kDimension2D);
    return block;
}

int32_t Index(uint32_t image) {
    std::lock_guard lock(g_lock);
    auto it = g_indices.find(image);
    if (it != g_indices.end()) return it->second;
    std::vector<uint8_t> bgra;
    UINT w = 0;
    UINT h = 0;
    uint32_t entry = Decode(xam::AchievementImage(image), bgra, w, h) ? MakeEntry(bgra, w, h) : 0;
    int32_t index = entry ? kFirstIndex + int32_t(g_entries.size()) : -1;
    if (entry) g_entries.push_back(entry);
    g_indices[image] = index;
    return index;
}

void PutVertex(uint32_t at, float x, float y, float u, float v, uint32_t colour) {
    W32(at, std::bit_cast<uint32_t>(x));
    W32(at + 4, std::bit_cast<uint32_t>(y));
    W32(at + kVertexColour, colour);
    W32(at + kVertexU, std::bit_cast<uint32_t>(u));
    W32(at + kVertexV, std::bit_cast<uint32_t>(v));
}

}  // namespace

void sr::achievement_icons::Draw(PPCContext& ctx, uint32_t image, float x, float y, float size, float alpha, bool dim) {
    if (!SYM_Texture_Entry || !SYM_Draw2D_Texture || !SYM_Draw2D_State) return;
    int32_t index = Index(image);
    if (index < 0) return;
    uint32_t grey = dim ? kDimGrey : kTextureGrey;
    uint32_t colour = uint32_t(alpha * 255) << 24 | grey << 16 | grey << 8 | grey;
    CallGuest(ctx, SYM_Draw2D_Texture, {uint32_t(index)});
    CallGuest(ctx, SYM_Draw2D_State, {SYM_Draw2DState});
    uint32_t v = uint32_t(CallGuest(ctx, SYM_Draw2D_Begin, {4, 0}));
    if (!v) return;
    // top right, bottom right, top left, bottom left, as Draw_Image
    PutVertex(v, x + size, y, 1, 0, colour);
    PutVertex(v + kVertexBytes, x + size, y + size, 1, 1, colour);
    PutVertex(v + kVertexBytes * 2, x, y, 0, 0, colour);
    PutVertex(v + kVertexBytes * 3, x, y + size, 0, 1, colour);
    CallGuest(ctx, SYM_Draw2D_End, {});
}

PPC_EXTERN_FUNC(GUEST_ORIG(Texture_Entry));

PPC_FUNC(GUEST(Texture_Entry)) {
    int32_t index = int32_t(ctx.r[3]);
    if (index < kFirstIndex) {
        GUEST_ORIG(Texture_Entry)(ctx, base);
        return;
    }
    std::lock_guard lock(g_lock);
    uint32_t slot = uint32_t(index - kFirstIndex);
    ctx.r[3] = slot < g_entries.size() ? g_entries[slot] : 0;
}
