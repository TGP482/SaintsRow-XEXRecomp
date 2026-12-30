// what the game moves in steps is drawn between the last two, and in game cutscenes step in whole 30 fps ticks
#pragma once
#include <cstdint>

namespace sr {

// how many steps the game has moved things in, and how far the frame drawn is from the one before to the last
struct Steps {
    uint32_t count;
    float share;
};
Steps StepsDrawn();

// true when the frame about to run falls between two cutscene ticks: it runs and draws, but no game time passes
bool BetweenCutsceneTicks();

}  // namespace sr
