// the HUD keeps its shape and its side of the frame at every aspect, the menus their shape at its centre
#pragma once

struct PPCContext;

namespace sr {

// around Hud_Draw, on the thread drawing it; every other 2D draw to the screen is fitted as a menu
void BeginHudFit(PPCContext& ctx);
void EndHudFit();
// the 2D draws we add sit in the game's shape at the frame's centre
void CentreFit(PPCContext& ctx, bool on);
// and at the frame's left edge, as the HUD keeps its offsets in play
void LeftFit(PPCContext& ctx, bool on);
// around Text_Draw: its glyphs anchor by the line's centre; false when it drew no pin
bool PinTextLine(PPCContext& ctx);
void UnpinTextLine(PPCContext& ctx);
// a 2D x a menu was drawn at, as the menu placed it
float UnfitMenuX(float x);

}  // namespace sr
