// PC prompts in the game's text, keys in place of pad buttons
#pragma once
#include <cstdint>

namespace sr {

// a copy of the UTF-16 text with START named as the pause key and verbs fitted to the keys, 0 when nothing changes
// or a controller is in use
uint32_t PcText(uint32_t text);

// a tab bar of two or more tabs was drawn in the last 250 ms; any thread
bool TabsShown();

}  // namespace sr
