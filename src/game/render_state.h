// the view state the scene draws with and the device a thread draws into
#pragma once
#include <cstdint>

#include "d3d/occlusion.h"
#include "xdk/hle.h"

namespace sr {

// the device the calling thread draws with, a command buffer's while recording
uint32_t ThreadDevice(const PPCContext& ctx);
// a render state's projection (RenderState); false when it isn't a perspective one
bool ReadProjection(uint32_t state, gpu::OcclusionArgs& a);

}  // namespace sr
