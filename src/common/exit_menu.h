// the game's own confirm box (src/common/exit_menu.cpp)
#pragma once
#include <string_view>

struct PPCContext;

namespace sr {

// WARNING, the question, YES and NO; YES runs on_yes once the box closes
void Confirm(PPCContext& ctx, std::u16string_view question, void (*on_yes)());

}  // namespace sr
