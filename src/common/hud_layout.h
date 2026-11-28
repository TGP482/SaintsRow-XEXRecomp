// the HUD keeps its shape and its side of the frame at every aspect, the menus their shape at its centre
#pragma once

struct PPCContext;

namespace sr {

// around Hud_Draw, on the thread drawing it; every other 2D draw to the screen is fitted as a menu
void BeginHudFit(PPCContext& ctx);
void EndHudFit();
// the 2D draws we add keep the frame's edges
void HoldFit(PPCContext& ctx, bool held);
// a 2D x a menu was drawn at, as the menu placed it
float UnfitMenuX(float x);

}  // namespace sr
