#pragma once
#include "gpu/shaders.h"

namespace gpu {

// every shader in the player's shader packfile, built behind anything drawn with the options its draws mostly take
// (vertex unlinked, pixel alpha tested), so most are cached before their first draw; once per target
void BuildArchiveShaders(ShaderTarget target, bool sampler_heap, const wchar_t* vs_profile, const wchar_t* ps_profile);

}  // namespace gpu
