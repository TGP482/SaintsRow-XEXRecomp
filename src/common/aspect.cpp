// The frame is shown at the output's shape. The game's view projects at that shape, so its stretch over the window
// shows the world true; its vertical angle comes from the screen info's pixel aspect, set before each view is made.
// Views into a render target (the reflection cube's faces) keep the game's own pixel aspect, as on the console.
// The menus' background movie keeps its shape inside the frame.
#include "common/aspect.h"

#include <algorithm>
#include <bit>

#include "app/app.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// screen info, 0xB0 bytes: +0 width, +4 height (a render target's while 82647408 draws into it), +8 back buffer width,
// +0xC back buffer height, +0x10 pixel aspect, back buffer width / height over the display's aspect (8263D8D8)
constexpr uint32_t kScreenWidth = 0x00;
constexpr uint32_t kScreenHeight = 0x04;
constexpr uint32_t kBackBufferWidth = 0x08;
constexpr uint32_t kBackBufferHeight = 0x0C;
constexpr uint32_t kScreenPixelAspect = 0x10;
constexpr uint32_t kScreenSize = 0xB0;
constexpr uint32_t kCopyStride = 0xC0;
constexpr uint32_t kCopies = 6;

// the quad Movie_Draw (82107768) passes DrawVerticesUP: 4 vertices of x, y, z, u, v; 0 top left, 1 top right,
// 2 bottom left
constexpr uint32_t kQuadVertices = 4;
constexpr uint32_t kQuadStride = 0x14;
constexpr uint32_t kQuadX = 0x00;
constexpr uint32_t kQuadY = 0x04;
constexpr uint32_t kMenuBackground = 1;  // MovieMode's menu loop

void UpdatePixelAspect(uint32_t screen) {
    uint32_t w = R32(screen + kBackBufferWidth);
    uint32_t h = R32(screen + kBackBufferHeight);
    if (!w || !h) return;
    bool back_buffer = R32(screen + kScreenWidth) == w && R32(screen + kScreenHeight) == h;
    float aspect = back_buffer ? sr::DisplayAspect() : sr::GameAspect();
    W32(screen + kScreenPixelAspect, std::bit_cast<uint32_t>(float(w) / float(h) / aspect));
}

}  // namespace

namespace sr {

float DisplayAspect() {
    app::Mode m = app::CachedOutput();
    return m.height ? std::max(float(m.width) / float(m.height), 4.0f / 3.0f) : 16.0f / 9.0f;
}

float GameAspect() { return R8(SYM_Widescreen) ? 16.0f / 9.0f : 4.0f / 3.0f; }

Box FrameBox(float w, float h) {
    float aspect = DisplayAspect();
    float fw = std::min(w, h * aspect);
    float fh = fw / aspect;
    return {(w - fw) * 0.5f, (h - fh) * 0.5f, fw, fh};
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(View_Setup));

// the main screen info, the render thread's after it, and the copies render targets select
PPC_FUNC(GUEST(View_Setup)) {
    UpdatePixelAspect(SYM_Screen);
    UpdatePixelAspect(SYM_Screen + kScreenSize);
    for (uint32_t i = 0; i < kCopies; i++) UpdatePixelAspect(SYM_ScreenCopies + i * kCopyStride);
    GUEST_ORIG(View_Setup)(ctx, base);
}

// r6 the movie's quad, before it is drawn: the menu loop narrows to undo the frame's stretch (shortens on a narrower
// frame), about its centre
void MovieQuad(PPCContext& ctx, uint8_t*) {
    if (R32(SYM_MovieMode) != kMenuBackground) return;
    float k = sr::GameAspect() / sr::DisplayAspect();
    uint32_t quad = uint32_t(ctx.r[6]);
    uint32_t field = k < 1.0f ? kQuadX : kQuadY;
    uint32_t far_corner = k < 1.0f ? 1 : 2;
    float scale = k < 1.0f ? k : 1.0f / k;
    float centre = (GF(quad + field) + GF(quad + far_corner * kQuadStride + field)) * 0.5f;
    for (uint32_t i = 0; i < kQuadVertices; i++) {
        uint32_t at = quad + i * kQuadStride + field;
        W32(at, std::bit_cast<uint32_t>(centre + (GF(at) - centre) * scale));
    }
}
