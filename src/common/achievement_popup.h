// achievements unlocked in play, shown one at a time at the top of the frame with picture and description
#pragma once

struct PPCContext;

namespace sr::achievement_popup {

void Draw(PPCContext& ctx);  // once a frame, after the popup screens

}  // namespace sr::achievement_popup
