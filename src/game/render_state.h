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
// the opaque list entries the calling base pass job draws, and whether it is the frame's first (base_pass_jobs.cpp)
bool BasePassTakes(uint32_t entry);
bool BasePassFirstJob();

}  // namespace sr
