// In first person the player's own car is drawn without its glass while he is inside, some of it is tinted nearly black
#include "common/head_view.h"
#include "common/lean_out.h"
#include "kernel/kernel.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

constexpr uint32_t kHandle = 0x44;
// a car's component
constexpr uint32_t kFlags = 0x6C;
constexpr uint32_t kGlass = 0x40;  // its windscreen and windows, drawn last

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Component_Render));

// r3 the component, r4 its car
PPC_FUNC(GUEST(Component_Render)) {
    bool glass = R32(uint32_t(ctx.r[3]) + kFlags) & kGlass;
    if (glass && sr::ByHead()) {
        uint32_t player = R32(SYM_Player);
        bool own = R32(uint32_t(ctx.r[4]) + kHandle) == R32(player + XDK_Human_Vehicle);
        if (own && sr::InsideCar(player)) return;
    }
    GUEST_ORIG(Component_Render)(ctx, base);
}
