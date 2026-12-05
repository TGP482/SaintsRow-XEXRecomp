// The main menu's XBOX LIVE item is taken off its list, with no gap, as the port has no Xbox Live. The menu's switch
// (822861F0) still numbers the items as built, so it sees the list's selection moved back down past the removed item
// while it runs.
#include "common/main_menu.h"

#include "xdk/hle.h"

using namespace kernel;

namespace {

// menu list: +0 first item, +0x3A u16 item count, +0x3E u16 selected item, +0x40 a u8 enabled flag per item
constexpr uint32_t kListCount = 0x3A;
constexpr uint32_t kListSelected = 0x3E;
constexpr uint32_t kListEnabled = 0x40;
// item: +0 previous, +4 next, in a ring; the free items make a ring of their own at MenuFreeItems
constexpr uint32_t kItemPrevious = 0x0;
constexpr uint32_t kItemNext = 0x4;
// main menu state: +8 u16 the item its switch acts on, the list's selection after each move
constexpr uint32_t kStateItem = 0x8;

constexpr uint16_t kLiveItem = 2;  // NEW GAME, LOAD GAME, XBOX LIVE, SYSTEM LINK, ...

bool g_hidden = false;  // the current main menu list has no XBOX LIVE item

void Unlink(uint32_t item) {
    uint32_t previous = R32(item + kItemPrevious);
    uint32_t next = R32(item + kItemNext);
    W32(previous + kItemNext, next);
    W32(next + kItemPrevious, previous);
}

// as Menu_AddItem takes items, the ring's head the next one out
void Free(uint32_t item) {
    uint32_t head = R32(SYM_MenuFreeItems);
    if (!head) {
        W32(item + kItemPrevious, item);
        W32(item + kItemNext, item);
        W32(SYM_MenuFreeItems, item);
        return;
    }
    uint32_t tail = R32(head + kItemPrevious);
    W32(item + kItemPrevious, tail);
    W32(item + kItemNext, head);
    W32(tail + kItemNext, item);
    W32(head + kItemPrevious, item);
}

// the switch's numbering for a list position
uint16_t BuiltItem(uint16_t shown) { return g_hidden && shown >= kLiveItem ? shown + 1 : shown; }

}  // namespace

void sr::HideLiveItem() {
    uint32_t list = R32(SYM_MenuList);
    uint16_t count = R16(list + kListCount);
    uint32_t first = R32(list);
    g_hidden = false;
    if (!first || count <= kLiveItem) return;
    uint32_t item = first;
    for (uint16_t i = 0; i < kLiveItem; i++) item = R32(item + kItemNext);
    Unlink(item);
    Free(item);
    for (uint16_t i = kLiveItem; i + 1 < count; i++) W8(list + kListEnabled + i, R8(list + kListEnabled + i + 1));
    W16(list + kListCount, count - 1);
    g_hidden = true;
}

PPC_EXTERN_FUNC(GUEST_ORIG(MainMenu_Process));

// a move leaves the list's new selection in the state, a pick reads the state's item
PPC_FUNC(GUEST(MainMenu_Process)) {
    uint32_t state = uint32_t(ctx.r[3]);
    uint32_t list = R32(SYM_MenuList);
    uint16_t shown = R16(state + kStateItem);
    uint16_t selected = R16(list + kListSelected);
    W16(state + kStateItem, BuiltItem(shown));
    GUEST_ORIG(MainMenu_Process)(ctx, base);
    if (R16(list + kListSelected) == selected) W16(state + kStateItem, shown);
}
