// how far a gun's spread has opened with FINE AIM on
#pragma once

#include <cstdint>

namespace sr {

// 0 settled, 1 the most it opens standing still, over 1 on the move
float SpreadShare(uint32_t weapon_type, float spread);

}  // namespace sr
