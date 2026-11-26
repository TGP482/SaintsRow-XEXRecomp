// in game cutscenes step the game in whole 30 fps ticks, every frame drawn between the last two
#pragma once

namespace sr {

// true when the frame about to run falls between two cutscene ticks: it runs and draws, but no game time passes
bool BetweenCutsceneTicks();

}  // namespace sr
