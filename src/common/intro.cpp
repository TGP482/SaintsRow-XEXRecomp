// Skip intros: main plays logo_thq_hd.bik then logo_volition_hd.bik before the loader starts, both refused at their
// two call sites, and the legal screen over the first load is dropped. Attract mode and the game's other movies are
// left alone.
#include "common/settings.h"
#include "xdk/hle.h"

PPC_EXTERN_FUNC(GUEST_ORIG(Movie_Play));

// Movie_Play(name, file, fullscreen); a movie it cannot open stops nothing and leaves no movie running, which the
// intro loop takes as finished and moves on from
PPC_FUNC(GUEST(Movie_Play)) {
    uint32_t from = uint32_t(ctx.lr);
    bool intro = from == SYM_IntroFirstMovie_return || from == SYM_IntroSecondMovie_return;
    if (!sr::Get().skip_intros || !intro) GUEST_ORIG(Movie_Play)(ctx, base);
}

PPC_EXTERN_FUNC(GUEST_ORIG(Startup_Load));

// the startup draw skips a legal bitmap below 0
PPC_FUNC(GUEST(Startup_Load)) {
    GUEST_ORIG(Startup_Load)(ctx, base);
    if (sr::Get().skip_intros) kernel::W32(SYM_LegalBitmap, 0xFFFFFFFFu);
}
