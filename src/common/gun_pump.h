// The pump of a shotgun in first person slides with his hand
#pragma once
#include <cstdint>

namespace sr {

// a mesh held to the eyes that the frame has queued to draw, and its entry
void QueuedHeldMesh(uint32_t mesh, uint32_t entry);

}  // namespace sr
