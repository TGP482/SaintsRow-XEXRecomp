// the crosshair opens and closes with the gun's spread while FINE AIM is on
#pragma once

struct PPCContext;

namespace sr {

// at the top of Bitmap_Draw: true when it drew the crosshair itself
bool DrawCrosshair(PPCContext& ctx);

}  // namespace sr
