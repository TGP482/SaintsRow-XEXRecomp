// DEBUG CONSOLE: the game's developer console, which retail never opens. Frame_Build's end runs its input while
// ConsoleOpen and draws it sliding toward that state; the key opens it and closes it as its own close does
#include "common/keys.h"
#include "common/pad_binds.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// keys typed in play still wait in the keystroke queue, so the opened console starts empty
void Toggle(PPCContext& ctx) {
    bool open = !R8(SYM_ConsoleOpen);
    if (open) CallGuest(ctx, SYM_Keyboard_Poll, {});
    CallGuest(ctx, SYM_Keyboard_Reset, {});
    W8(SYM_ConsoleOpen, open);
    W8(SYM_ConsoleSliding, 1);
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Console_Frame));

PPC_FUNC(GUEST(Console_Frame)) {
    sr::pad::SyncKeyboardScheme(ctx);
    if (sr::keys::TakeConsoleToggle()) Toggle(ctx);
    if (R8(SYM_ConsoleOpen)) CallGuest(ctx, SYM_Keyboard_Poll, {});
    GUEST_ORIG(Console_Frame)(ctx, base);
}
