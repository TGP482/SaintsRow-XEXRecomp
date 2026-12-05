// the SPA's achievement pictures drawn as 2D quads, through texture indices past the game's own
#pragma once
#include <cstdint>

struct PPCContext;

namespace sr::achievement_icons {

// the picture as a 2D quad at the frame's pixels, alpha 0 to 1, dimmed for a locked one; nothing when it can't be
// made
void Draw(PPCContext& ctx, uint32_t image, float x, float y, float size, float alpha, bool dim = false);

}  // namespace sr::achievement_icons
