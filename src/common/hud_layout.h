// the HUD keeps its shape and its side of the frame at every aspect
#pragma once

struct PPCContext;

namespace sr {

// around Hud_Draw, on the thread drawing it
void BeginHudFit(PPCContext& ctx);
void EndHudFit();

}  // namespace sr
