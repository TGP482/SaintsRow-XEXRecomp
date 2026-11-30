#pragma once
#include <cstdint>
#include <vector>

#include "gpu/shader_object.h"
#include "gpu/shaders.h"

namespace gpu {

// recorded pipelines queued since the first loading screen, and how many of them are made
struct ListedProgress {
    uint32_t done = 0;
    uint32_t queued = 0;
};
ListedProgress ListedPipelines();
// the first loading screen: every recorded pipeline whose shaders the disc or the title has starts compiling, and
// from then on each one the title's new shaders complete
void StartListedPipelines();
// the title's shader, for the recorded pipelines the disc's packfile lacks
void QueueListed(const Shader& s);
// a renderer started: the recorded pipelines build with its compiler from here, every one again after a swap
void ListPipelinesFor(ShaderTarget target);

// a recorded pipeline's fixed state as Vulkan keys it
struct ListedState {
    uint32_t rt_formats[4] = {};  // DXGI, 0 where the pixel shader writes nothing
    bool depth = false;
    bool motion = false;
    uint32_t title_samples = 1;
    uint32_t blend[4] = {};
    uint32_t color_mask = 0;
    uint32_t color_control = 0;
    uint32_t su_mode = 0;
    uint32_t topology = 0;  // D3D12_PRIMITIVE_TOPOLOGY_TYPE
};
// on a build thread: made into the live Vulkan renderer's pipeline cache, where a draw's own finds it
void MakeListedVulkan(const ListedState& s, const std::vector<uint8_t>& vs, const std::vector<uint8_t>* ps);

}  // namespace gpu
