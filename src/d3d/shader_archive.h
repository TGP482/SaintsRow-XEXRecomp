#pragma once
#include <cstdint>
#include <vector>

#include "gpu/shaders.h"

namespace d3d {

struct ArchiveShader {
    gpu::ShaderStage stage = gpu::ShaderStage::Vertex;
    std::vector<uint32_t> code;
    uint64_t hash = 0;  // as the renderer's Shader::hash
};

// the disc's shader packfile, read once; empty without it
const std::vector<ArchiveShader>& ArchiveShaders();

}  // namespace d3d
