// Hooks for default.xex. A strong definition replaces the recompiled function at that address, for example:
//
// #include "xdk/hle.h"
//
// PPC_EXTERN_FUNC(__imp__sub_82012345);
// PPC_FUNC(sub_82012345) {
//     __imp__sub_82012345(ctx, base);  // the original
// }

// diag
#include <chrono>

#include "core/log.h"
#include "xdk/hle.h"

PPC_EXTERN_FUNC(__imp__sub_825D1680);
PPC_FUNC(sub_825D1680) {
    static uint32_t calls = 0;
    static uint32_t failed = 0;
    static auto at = std::chrono::steady_clock::now();
    uint32_t prim = uint32_t(ctx.r[4]);
    uint32_t count = uint32_t(ctx.r[5]);
    uint32_t stride = uint32_t(ctx.r[6]);
    __imp__sub_825D1680(ctx, base);
    calls++;
    if (!uint32_t(ctx.r[3])) failed++;
    if (std::chrono::steady_clock::now() - at >= std::chrono::seconds(1)) {
        at = std::chrono::steady_clock::now();
        LOGR("diag BeginVertices: %u calls, %u gave no room, last prim %u count %u stride %u", calls, failed, prim, count,
             stride);
        calls = 0;
        failed = 0;
    }
}
