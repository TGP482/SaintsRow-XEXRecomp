// ITEM GLOW: with it off the items draw as when the Item_glows console toggle is clear, which leaves out their glow
// colour; the game's own value comes back after the draw
#include "common/settings.h"
#include "xdk/hle.h"

PPC_EXTERN_FUNC(GUEST_ORIG(Items_Render));

PPC_FUNC(GUEST(Items_Render)) {
    if (sr::Get().item_glow) {
        GUEST_ORIG(Items_Render)(ctx, base);
        return;
    }
    uint8_t glows = kernel::R8(SYM_ItemGlows);
    kernel::W8(SYM_ItemGlows, 0);
    GUEST_ORIG(Items_Render)(ctx, base);
    kernel::W8(SYM_ItemGlows, glows);
}
