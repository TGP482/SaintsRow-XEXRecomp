#include "d3d/shader_archive.h"

#include <cstring>
#include <string>

#include "gpu/compiler.h"
#include "kernel/kernel.h"
#include "xdk/layout.h"

namespace d3d {

namespace {

constexpr const char* kShaderArchive = "game:\\packfiles\\shaders.vpp_xbox2";

uint32_t Be32(const std::vector<uint8_t>& b, size_t at) {
    uint32_t v;
    std::memcpy(&v, &b[at], 4);
    return _byteswap_ulong(v);
}

// the packfile's containers, found by their magic: low byte 0 pixel, 1 vertex
std::vector<ArchiveShader> ReadArchive(const std::vector<uint8_t>& file) {
    constexpr size_t kMaxBytes = 0x100000;
    constexpr size_t kHeaderBytes = 0x18;
    std::vector<ArchiveShader> shaders;
    for (size_t c = 0; c + kHeaderBytes <= file.size(); c += 4) {
        uint32_t magic = Be32(file, c);
        if (magic >> 8 != XDK_Shader_Magic || (magic & 0xFF) > 1) continue;
        size_t code_at = c + Be32(file, c + 4);
        size_t code_bytes = Be32(file, c + XDK_Shader_CodeSize);
        if (!code_bytes || code_bytes > kMaxBytes || code_at + code_bytes > file.size()) continue;
        ArchiveShader a;
        a.stage = magic & 1 ? gpu::ShaderStage::Vertex : gpu::ShaderStage::Pixel;
        a.code.resize(code_bytes / 4);
        for (size_t i = 0; i < a.code.size(); i++) a.code[i] = Be32(file, code_at + i * 4);
        a.hash = gpu::Hash64(a.code.data(), a.code.size() * 4);
        shaders.push_back(std::move(a));
    }
    return shaders;
}

}  // namespace

const std::vector<ArchiveShader>& ArchiveShaders() {
    static const std::vector<ArchiveShader> shaders = [] {
        std::vector<uint8_t> file;
        if (!kernel::ReadGameFile(kShaderArchive, file)) return std::vector<ArchiveShader>{};
        return ReadArchive(file);
    }();
    return shaders;
}

}  // namespace d3d
