// PC prompts in the game's text, keys in place of pad buttons
#pragma once
#include <cstdint>

struct PPCContext;

namespace sr {

// a copy of the UTF-16 text with START named as the pause key and verbs fitted to the keys, 0 when nothing changes
// or a controller is in use
uint32_t PcText(uint32_t text);

// a tab bar of two or more tabs was drawn in the last 250 ms; any thread
bool TabsShown();

// while a confirm box draws: its yes and no icons as wide as their keys, the keys drawn at its label scale
void ApplyBoxKeys(PPCContext& ctx);
void RestoreBoxKeys();

}  // namespace sr
