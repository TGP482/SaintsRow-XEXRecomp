// raw mouse look: held in the window while the follow camera runs, its motion turns the camera
#pragma once
#include <cstdint>

struct PPCContext;

namespace input {
struct Pad;
}

namespace sr {

// the follow camera ran in the last 250 ms or 4 game frames, the game is not paused and no menu list polled, else a
// menu, a loading screen or a film has the screen; any thread
bool InPlay();
// in play or under a help box, which pauses the world with the HUD still up (menus take it down); any thread
bool HudOnScreen();
// the HUD drew with the game's show_hud set
void NoteHudDrawn();
// a menu's list or tabs polled their actions, as in the character creator, which runs over the world unpaused
void NoteMenuShown();
// the player's controls are not a vehicle's, as of the last frame that ran them; any thread
bool OnFoot();
// the camera is zoomed in to aim, down a scope or over the shoulder; any thread
bool Zoomed();
// the character creator or a shop showed its turnable view of the player in the last 250 ms or 4 game frames; any
// thread
bool CustomizeShown();
// the pause map ran its input in the last 250 ms or 4 game frames; any thread
bool MapShown();
// the weapon radial ran this frame or the last; guest thread
bool RadialShown();
// wheel notches since the last take, up positive; any thread
int TakeWheel();

// window thread: HCURSOR from cursor.png or cursor.dds beside the exe sized to the frame, null without one
void* MenuCursor();

// window thread: the cursor's moves and left clicks, for the game's menus
void NoteMenuMouse(uint32_t msg);
// the keyboard port's pad: the presses the mouse makes in the game's menus
void MenuMousePad(input::Pad& pad);
// game thread, before a state's frame runs its menu: the selection jumps to the row under a moving cursor
void MenuMouseJump(PPCContext& ctx);
// game thread: a recomp page read its input; it acts on the list's selection, so the hover may jump there
void NoteListPage();

// GameInfo hooks
void MouseWindow(void* hwnd);
bool MouseMessage(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);

}  // namespace sr
