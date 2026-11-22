#include "app/app.h"
#include "common/menu.h"

const app::GameInfo app::kGame = {
    .title = L"Saints Row - XEX Recomp",
    .short_title = L"Saints Row - XEX Recomp",
    .name = L"SaintsRow",
    .log = "saintsrow",
    .settings = "settings.toml",
    .splash = L"splash",
    .missing = L"Put the game in the assets folder: its disc image (.iso), or default.xex with its folders beside it.",
    .images = {{"default.xex", "SaintsRow"}},
    .options = {},
    .load = nullptr,
    .save = nullptr,
    .init = nullptr,
    .loaded = nullptr,
    .window = nullptr,
    .message = sr::MenuMessage,
    .ui = sr::DrawUi,
    .pad = sr::MenuPad,
    .rumble = nullptr,
    // the main menu: its panel, the logo's silver, unselected rows, the gold highlight and its black label
    .compiler_colours = {.background = 0xFF100B09,
                         .text = 0xFFCECECE,
                         .dim = 0xFF5C5A59,
                         .bar_empty = 0xFF342A0F,
                         .bar_full = 0xFF9C7D2C,
                         .lit_text = 0xFF000000},
};
