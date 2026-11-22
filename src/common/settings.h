// the game's own settings, beside the runtime's in the settings file
#pragma once
#include <string>

namespace sr {

struct Settings {
    std::string monitor;  // its device name, \\.\DISPLAY2; empty the primary
    float mouse_sensitivity_x = 1.0f;
    float mouse_sensitivity_y = 1.0f;
    bool invert_mouse_x = false;
    bool invert_mouse_y = false;
};

Settings& Get();

// GameInfo load and save
void LoadSettings(const void* table);
void SaveSettings(void* table);

}  // namespace sr
