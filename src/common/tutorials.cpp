// TUTORIALS: with it off the help boxes are never queued, so each one the game had left to show waits until it is on
#include "common/settings.h"
#include "xdk/hle.h"

PPC_EXTERN_FUNC(GUEST_ORIG(HelpBox_Show));

PPC_FUNC(GUEST(HelpBox_Show)) {
    if (sr::Get().tutorials) GUEST_ORIG(HelpBox_Show)(ctx, base);
}
