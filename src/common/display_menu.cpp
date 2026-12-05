// Title Update 1's two V-SYNC rows on the DISPLAY page are left off, the port's VERTICAL SYNC setting does their job.
// The page keeps its own row beside the list's, where the update's rows are 3 and 4 and RESTORE DEFAULTS is 6, so its
// steps go past them and its hint reads the page's row.
#include "kernel/kernel.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// menu list: +0x3E u16 selected item
constexpr uint32_t kListSelected = 0x3E;
constexpr uint32_t kFirstVsyncRow = 3;
constexpr uint32_t kRowAbove = 2;
constexpr uint32_t kRowBelow = 5;

bool g_building = false;
uint32_t g_added = 0;

bool VsyncRow(uint32_t row) { return row == kFirstVsyncRow || row == kFirstVsyncRow + 1; }

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Display_Build));
PPC_EXTERN_FUNC(GUEST_ORIG(Display_Input));
PPC_EXTERN_FUNC(GUEST_ORIG(Display_Hint));
PPC_EXTERN_FUNC(GUEST_ORIG(Menu_AddItem));

PPC_FUNC(GUEST(Display_Build)) {
    g_building = TitleUpdated();
    g_added = 0;
    GUEST_ORIG(Display_Build)(ctx, base);
    g_building = false;
}

PPC_FUNC(GUEST(Menu_AddItem)) {
    if (g_building) {
        uint32_t row = g_added++;
        if (VsyncRow(row)) return;
    }
    GUEST_ORIG(Menu_AddItem)(ctx, base);
}

// a step onto a V-SYNC row goes on past it, the way it was going
PPC_FUNC(GUEST(Display_Input)) {
    uint32_t before = R32(SYM_DisplayCursor);
    GUEST_ORIG(Display_Input)(ctx, base);
    uint32_t row = R32(SYM_DisplayCursor);
    if (!TitleUpdated() || !VsyncRow(row)) return;
    W32(SYM_DisplayCursor, row > before ? kRowBelow : kRowAbove);
    CallGuest(ctx, SYM_Display_Hint, {});
}

// the update's hint names RESTORE DEFAULTS when the list's row is 6, the page's row now that the list is shorter
PPC_FUNC(GUEST(Display_Hint)) {
    uint32_t list = R32(SYM_MenuList);
    if (!TitleUpdated() || !list) {
        GUEST_ORIG(Display_Hint)(ctx, base);
        return;
    }
    uint16_t selected = R16(list + kListSelected);
    W16(list + kListSelected, uint16_t(R32(SYM_DisplayCursor)));
    GUEST_ORIG(Display_Hint)(ctx, base);
    W16(list + kListSelected, selected);
}
