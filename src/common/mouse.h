// raw mouse look: held in the window while the follow camera runs, its motion turns the camera
#pragma once
#include <cstdint>

namespace input {
struct Pad;
}

namespace sr {

// the follow camera ran in the last 250 ms, else a menu, a loading screen or a film has the screen; any thread
bool InPlay();
// in play with the on foot camera input running, else in a vehicle; any thread
bool OnFoot();
// wheel notches since the last take, up positive; any thread
int TakeWheel();

// window thread: HCURSOR from cursor.png or cursor.dds beside the exe sized to the frame, null without one
void* MenuCursor();

// window thread: the cursor's moves and left clicks, for the game's menus
void NoteMenuMouse(uint32_t msg);
// the keyboard port's pad: the presses the mouse makes in the game's menus
void MenuMousePad(input::Pad& pad);

// GameInfo hooks
void MouseWindow(void* hwnd);
bool MouseMessage(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);

}  // namespace sr
