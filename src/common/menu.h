// the options panel on F10
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace input {
struct Pad;
}

namespace sr {

bool MenuOpen();
void ToggleMenu();

// the DEBUG page's missions (debug.cpp)
struct MissionEntry {
    uint32_t hash;
    std::string label;
};
std::vector<MissionEntry> Missions();  // the story missions in the order the game added them, none outside a game
bool CanStartMission();  // in a game, unpaused, no mission running
void StartMission(uint32_t hash);  // on the game's next frame

// the DEBUG page's cutscenes (debug.cpp)
struct CutsceneEntry {
    uint32_t record;
    std::string label;
};
std::vector<CutsceneEntry> Cutscenes();  // every one the game lists, side missions' too, none outside a game
bool CanPlayCutscene();  // in a game, unpaused
void PlayCutscene(uint32_t record);  // as the pause menu's theater plays one, the player back where they stood

// the DEBUG page's time of day (debug.cpp), in minutes past midnight
int GameTime();  // the game's clock, or the hour it moves to next, -1 outside a game
void SetGameHour(int hour);  // on the game's next frame, forward to it

// noclip (noclip.cpp): port 0's pad, after the keys merged in
void NoclipPad(input::Pad& pad);

// GameInfo hooks
void DrawUi(double fps);
bool MenuMessage(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);

// the panel's pages as the game's own options menu shows them, the same rows and settings
namespace options {

int PageCount();
const char* PageTitle(int page);

struct Row {
    enum Kind : uint8_t { Heading, Value, Bind, PadBind } kind;
    int id;  // a value row's setting, a bind row's action, a pad bind row's controller action
    const char* label;
};
std::vector<Row> Rows(int page);
std::string Value(const Row& row);  // a value, a bind's keys or a pad bind's button
void Step(const Row& row, int step);  // a value row only, applied and saved
void Reset(int page);

}  // namespace options

}  // namespace sr
