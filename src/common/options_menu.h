// the port's pages inside the game's own OPTIONS menu
#pragma once
#include <cstdint>

struct PPCContext;

namespace sr {

// guest thread, Menu_SetSelection at the end of the OPTIONS menu's build: its own items are on the list
void AddOptionsItems(PPCContext& ctx);
// guest thread, Menu_PlaySound once A picked an OPTIONS item: the item picked is one of the port's
void PickOptionsItem(PPCContext& ctx);
// Text_Draw about to draw: an achievement row's label gets its picture in front and moves right of it
void AchievementRowIcon(PPCContext& ctx);
// Prompt_Draw: the prompt's key or icon is drawn greyed, its text as usual
bool PromptKeyGreyed(uint32_t text);
// Draw_Image inside a value row's widget: its left and right arrows are left off
bool ValueArrowsHidden();

}  // namespace sr
