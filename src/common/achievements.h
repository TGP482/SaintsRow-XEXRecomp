// The INFO tab's ACHIEVEMENTS page: the single player achievements kept on the PC
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "common/menu.h"

namespace sr::achievements {

void Refresh();  // read again from the saved achievements; the rows' labels point into what it read
// the SINGLE PLAYER heading followed by its achievements, earned first
std::vector<options::Row> Rows();
std::string Value(const options::Row& row);  // a heading's count as "5 / 30 (16%)", else Unlocked or Locked
std::string Description(const options::Row& row);  // an achievement's, empty for a heading
uint32_t Image(const options::Row& row);  // an achievement's SPA picture, 0 for none
bool Locked(const options::Row& row);
void Reset();

}  // namespace sr::achievements
