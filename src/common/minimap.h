// MINIMAP SIZE: the minimap's 2D draws scaled inside Minimap_Draw, before the HUD fit places them
#pragma once
#include <cstdint>

struct PPCContext;

namespace sr {

// the batches filled since the last call, before Draw2D_Begin or Draw2D_End takes them
void ScaleMinimapBatches();
// a batch Draw2D_Begin handed out, filled by the next call
void NoteMinimapBatch(uint32_t vertices, uint32_t count);
// Draw2D_Clip's rect in r3 to r6, unless it covers the whole screen
void ScaleMinimapClip(PPCContext& ctx);

}  // namespace sr
