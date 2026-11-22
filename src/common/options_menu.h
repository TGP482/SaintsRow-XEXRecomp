// the port's pages inside the game's own OPTIONS menu
#pragma once
#include <cstdint>

struct PPCContext;

namespace sr {

// guest thread, Menu_SetSelection at the end of the OPTIONS menu's build: its own items are on the list
void AddOptionsItems(PPCContext& ctx);
// guest thread, Menu_PlaySound once A picked an OPTIONS item: the item picked is one of the port's
void PickOptionsItem(PPCContext& ctx);

}  // namespace sr
