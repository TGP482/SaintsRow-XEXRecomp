// the options panel on F10
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace sr {

bool MenuOpen();
void ToggleMenu();

// GameInfo hooks
void DrawUi(double fps);
bool MenuMessage(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);

// the panel's pages as the game's own options menu shows them, the same rows and settings
namespace options {

int PageCount();
const char* PageTitle(int page);

struct Row {
    enum Kind : uint8_t { Heading, Value, Bind } kind;
    int id;  // a value row's setting, a bind row's action
    const char* label;
};
std::vector<Row> Rows(int page);
std::string Value(const Row& row);  // a value, or a bind's keys
void Step(const Row& row, int step);  // a value row only, applied and saved
void Reset(int page);

}  // namespace options

}  // namespace sr
