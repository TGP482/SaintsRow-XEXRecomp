#pragma once
#include <cstdint>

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

}  // namespace gpu
