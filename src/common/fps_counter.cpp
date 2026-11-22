// FPS counter: the game's own debug readout, "FPS 60.0" in its debug font, drawn at the end of the frame's overlays
// while its show_fps flag is set; the flag follows the setting
#include "common/settings.h"
#include "xdk/hle.h"

PPC_EXTERN_FUNC(GUEST_ORIG(Frame_DrawOverlays));

PPC_FUNC(GUEST(Frame_DrawOverlays)) {
    kernel::W8(SYM_ShowFps, sr::Get().fps_counter ? 1 : 0);
    GUEST_ORIG(Frame_DrawOverlays)(ctx, base);
}
