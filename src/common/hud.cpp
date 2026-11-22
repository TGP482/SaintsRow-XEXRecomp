// TOGGLE HUD: while hidden the HUD draw runs as when the game turns its HUD off (show_hud clear), which skips every
// element; the game's own value comes back after the draw
#include "common/keys.h"
#include "xdk/hle.h"

PPC_EXTERN_FUNC(GUEST_ORIG(Hud_Draw));

PPC_FUNC(GUEST(Hud_Draw)) {
    if (!sr::keys::HudHidden()) {
        GUEST_ORIG(Hud_Draw)(ctx, base);
        return;
    }
    uint8_t shown = kernel::R8(SYM_HudShown);
    kernel::W8(SYM_HudShown, 0);
    GUEST_ORIG(Hud_Draw)(ctx, base);
    kernel::W8(SYM_HudShown, shown);
}
