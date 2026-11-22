// raw mouse look: held in the window while the follow camera runs, its motion turns the camera
#pragma once
#include <cstdint>

namespace sr {

// GameInfo hooks
void MouseWindow(void* hwnd);
bool MouseMessage(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);

}  // namespace sr
