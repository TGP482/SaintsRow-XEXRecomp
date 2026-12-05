#include "d3d/shader_archive.h"

#include <atomic>
#include <cstring>
#include <string>
#include <vector>

#include "core/log.h"
#include "gpu/compiler.h"
#include "kernel/kernel.h"
#include "xdk/layout.h"

namespace gpu {

namespace {

constexpr const char* kShaderArchive = "game:\\packfiles\\shaders.vpp_xbox2";

struct ArchiveShader {
    ShaderStage stage = ShaderStage::Vertex;
    std::vector<uint32_t> code;
    int8_t vpos = -1;  // pixel: the register VPOS lands in, as a draw links it
};

uint32_t Be32(const std::vector<uint8_t>& b, size_t at) {
    uint32_t v;
    std::memcpy(&v, &b[at], 4);
    return _byteswap_ulong(v);
}

// the packfile's containers, found by their magic: low byte 0 pixel, 1 vertex; read as d3d9's ReadContainer reads one
std::vector<ArchiveShader> ReadArchive(const std::vector<uint8_t>& file) {
    constexpr size_t kMaxBytes = 0x100000;
    constexpr size_t kHeaderBytes = 0x18;
    std::vector<ArchiveShader> shaders;
    for (size_t c = 0; c + kHeaderBytes <= file.size(); c += 4) {
        uint32_t magic = Be32(file, c);
        if (magic >> 8 != XDK_Shader_Magic || (magic & 0xFF) > 1) continue;
        size_t code_at = c + Be32(file, c + 4);
        size_t code_bytes = Be32(file, c + XDK_Shader_CodeSize);
        size_t info = c + Be32(file, c + XDK_Shader_Info);
        if (!code_bytes || code_bytes > kMaxBytes || code_at + code_bytes > file.size()) continue;
        if (info + XDK_ShaderInfo_ContextMisc + 4 > file.size()) continue;
        ArchiveShader a;
        a.stage = magic & 1 ? ShaderStage::Vertex : ShaderStage::Pixel;
        a.code.resize(code_bytes / 4);
        for (size_t i = 0; i < a.code.size(); i++) a.code[i] = Be32(file, code_at + i * 4);
        // SQ_PROGRAM_CNTL param_gen, the register from SQ_CONTEXT_MISC
        bool vpos = Be32(file, info + XDK_ShaderInfo_ProgramControl) >> 18 & 1;
        if (vpos) a.vpos = int8_t(Be32(file, info + XDK_ShaderInfo_ContextMisc) >> 8 & 0xFF);
        shaders.push_back(std::move(a));
    }
    return shaders;
}

const std::vector<ArchiveShader>& ArchiveShaders() {
    static const std::vector<ArchiveShader> shaders = [] {
        std::vector<uint8_t> file;
        if (!kernel::ReadGameFile(kShaderArchive, file)) return std::vector<ArchiveShader>{};
        return ReadArchive(file);
    }();
    return shaders;
}

void Build(const ArchiveShader& a, ShaderTarget target, bool sampler_heap, const wchar_t* profile) {
    ShaderOptions opt;
    opt.sampler_heap = sampler_heap;
    opt.vpos_reg = a.vpos;
    opt.alpha_test = a.stage == ShaderStage::Pixel;
    ShaderInfo info;
    std::string hlsl = TranslateShader(a.stage, a.code.data(), a.code.size(), opt, info, target);
    std::vector<uint8_t> code;
    CompileHlsl(hlsl, profile, code, target);
}

}  // namespace

void BuildArchiveShaders(ShaderTarget target, bool sampler_heap, const wchar_t* vs_profile, const wchar_t* ps_profile) {
    static std::atomic<bool> started[kShaderTargets];
    if (started[size_t(target)].exchange(true)) return;
    // read on a build thread, as the packfile is megabytes
    Post([=] {
        const std::vector<ArchiveShader>& shaders = ArchiveShaders();
        LOGR("shader packfile: %zu shaders queued to build", shaders.size());
        for (const ArchiveShader& a : shaders) {
            const wchar_t* profile = a.stage == ShaderStage::Vertex ? vs_profile : ps_profile;
            Post([&a, target, sampler_heap, profile] { Build(a, target, sampler_heap, profile); });
        }
    });
}

}  // namespace gpu
