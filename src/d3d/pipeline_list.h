#pragma once
#include <cstdint>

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

}  // namespace gpu
