// TOGGLE HUD: while hidden the HUD draw runs as when the game turns its HUD off (show_hud clear), which skips every
// element; the game's own value comes back after the draw. The HUD is fitted to the frame's shape around it
#include "common/hud_layout.h"
#include "common/keys.h"
#include "common/mouse.h"
#include "xdk/hle.h"

PPC_EXTERN_FUNC(GUEST_ORIG(Hud_Draw));

PPC_FUNC(GUEST(Hud_Draw)) {
    sr::BeginHudFit(ctx);
    if (kernel::R8(SYM_HudShown)) sr::NoteHudDrawn();
    if (!sr::keys::HudHidden()) {
        GUEST_ORIG(Hud_Draw)(ctx, base);
    } else {
        uint8_t shown = kernel::R8(SYM_HudShown);
        kernel::W8(SYM_HudShown, 0);
        GUEST_ORIG(Hud_Draw)(ctx, base);
        kernel::W8(SYM_HudShown, shown);
    }
    sr::EndHudFit();
}
