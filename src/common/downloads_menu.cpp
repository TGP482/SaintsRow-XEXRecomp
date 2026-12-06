// Retail's DOWNLOADABLE CONTENT page leaves out its Xbox Live Marketplace row and treats the profile as signed in
// to Xbox Live, so VIEW DOWNLOADED CONTENT opens and the SIGN IN prompt and its key are gone.
#include "kernel/kernel.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

bool g_on_page = false;

// runs a page function with the Live flag set, the flag goes back to the game's value after
template <typename Fn>
void OnPage(Fn&& fn) {
    uint8_t live = R8(SYM_LiveSignedIn);
    W8(SYM_LiveSignedIn, 1);
    g_on_page = true;
    fn();
    g_on_page = false;
    W8(SYM_LiveSignedIn, live);
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Strings_Get));
PPC_EXTERN_FUNC(GUEST_ORIG(Live_SignInUpdate));
PPC_EXTERN_FUNC(GUEST_ORIG(Downloads_Enter));
PPC_EXTERN_FUNC(GUEST_ORIG(Downloads_Build));
PPC_EXTERN_FUNC(GUEST_ORIG(Downloads_Input));

// the page only adds a row whose text was found
PPC_FUNC(GUEST(Strings_Get)) {
    if (SYM_MarketplaceKey && uint32_t(ctx.r[3]) == SYM_MarketplaceKey) {
        ctx.r[3] = 0;
        return;
    }
    GUEST_ORIG(Strings_Get)(ctx, base);
}

// on the page the flag stays set and never reads as changed
PPC_FUNC(GUEST(Live_SignInUpdate)) {
    if (g_on_page) {
        ctx.r[3] = 0;
        return;
    }
    GUEST_ORIG(Live_SignInUpdate)(ctx, base);
}

PPC_FUNC(GUEST(Downloads_Enter)) {
    OnPage([&] { GUEST_ORIG(Downloads_Enter)(ctx, base); });
}

// row 1 is VIEW DOWNLOADED CONTENT, the build selects it by the page's row
PPC_FUNC(GUEST(Downloads_Build)) {
    W32(SYM_DownloadsCursor, 1);
    GUEST_ORIG(Downloads_Build)(ctx, base);
}

// up and down would step the page's row onto the marketplace's row 0
PPC_FUNC(GUEST(Downloads_Input)) {
    W32(SYM_DownloadsCursor, 1);
    OnPage([&] { GUEST_ORIG(Downloads_Input)(ctx, base); });
}
