// The frame is shown at the output's shape. The game's view projects at that shape, so its stretch over the window
// shows the world true; its vertical angle comes from the screen info's pixel aspect, set before each view is made.
#include "common/aspect.h"

#include <algorithm>
#include <bit>

#include "app/app.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// screen info, 0xB0 bytes: +0 width, +4 height, +0x10 pixel aspect, width / height over the display's aspect (8263D8D8)
constexpr uint32_t kScreenWidth = 0x00;
constexpr uint32_t kScreenHeight = 0x04;
constexpr uint32_t kScreenPixelAspect = 0x10;
constexpr uint32_t kScreenSize = 0xB0;
constexpr uint32_t kCopyStride = 0xC0;
constexpr uint32_t kCopies = 6;

void UpdatePixelAspect(uint32_t screen, float aspect) {
    uint32_t w = R32(screen + kScreenWidth);
    uint32_t h = R32(screen + kScreenHeight);
    if (!w || !h) return;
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
    float aspect = sr::DisplayAspect();
    UpdatePixelAspect(SYM_Screen, aspect);
    UpdatePixelAspect(SYM_Screen + kScreenSize, aspect);
    for (uint32_t i = 0; i < kCopies; i++) UpdatePixelAspect(SYM_ScreenCopies + i * kCopyStride, aspect);
    GUEST_ORIG(View_Setup)(ctx, base);
}
