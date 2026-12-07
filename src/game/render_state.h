// the view state the scene draws with and the device a thread draws into
#pragma once
#include <cstdint>

#include "d3d/motion.h"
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
// guest data memory, and a command buffer as 82196500 makes them (base_pass_jobs.cpp)
uint32_t AllocData(PPCContext& ctx, uint32_t size);
uint32_t MakeCommandBuffer(PPCContext& ctx);
// the calling thread records a later pre pass chunk; taking its recorder, true when it does (pre_pass_jobs.cpp)
bool PrePassLaterChunk();
bool PrePassTake(PPCContext& ctx);
// MOTION BLUR for the frame the game last built (motion_blur.cpp)
gpu::MotionBlur MotionBlurNow();
// HDR RENDERING's glow and grade at the game's time of day (hdr_rendering.cpp)
gpu::HdrLook HdrLookNow();

}  // namespace sr
