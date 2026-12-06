#pragma once
#include <cstdint>
#include <vector>

#include "gpu/shaders.h"

namespace gpu {

struct ArchiveShader {
    ShaderStage stage = ShaderStage::Vertex;
    std::vector<uint32_t> code;
    int8_t vpos = -1;  // pixel: the register VPOS lands in, as a draw links it
    uint64_t hash = 0;  // as the renderer's Shader::hash
};

// the player's shader packfile, read once; empty without it
const std::vector<ArchiveShader>& ArchiveShaders();

// every shader in the player's shader packfile, built behind anything drawn with the options its draws mostly take
// (vertex unlinked, pixel alpha tested), so most are cached before their first draw; once per target
void BuildArchiveShaders(ShaderTarget target, bool sampler_heap, const wchar_t* vs_profile, const wchar_t* ps_profile);

}  // namespace gpu
