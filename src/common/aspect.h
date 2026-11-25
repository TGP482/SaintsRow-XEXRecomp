// the frame's shape: the output's, over the 16:9 or 4:3 back buffer the game draws
#pragma once

namespace sr {

float DisplayAspect();  // the output's width over height, 4:3 at the narrowest: the frame is shown that wide
float GameAspect();     // the shape the game's mode was made for: 16:9, else 4:3

struct Box {
    float x, y, w, h;
};
// any thread: where the frame sits in a client area of w by h
Box FrameBox(float w, float h);

}  // namespace sr
