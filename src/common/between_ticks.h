// what the game moves in steps is drawn between the last two, and in game cutscenes step in whole 30 fps ticks
#pragma once

namespace sr {

// true when the frame about to run falls between two cutscene ticks: it runs and draws, but no game time passes
bool BetweenCutsceneTicks();

}  // namespace sr
