#include <algorithm>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "app/app.h"
#include "common/keys.h"
#include "common/menu.h"
#include "common/mods.h"
#include "common/mouse.h"
#include "common/pad_binds.h"
#include "common/settings.h"
#include "core/diag.h"
#include "core/input.h"

const app::GameInfo app::kGame = {
    .title = L"Saints Row - XEX Recomp",
    .short_title = L"Saints Row - XEX Recomp",
    .name = L"SaintsRow",
    .log = "saintsrow",
    .settings = "settings.toml",
    .splash = L"splash",
    .missing = L"Put the game in the assets folder: its disc image (.iso), or default.xex with its folders beside it. The demo goes in the demo folder.",
    .images = {{"default.xex", "SaintsRow"}},
    .releases = {{"saintsrow.xex", "aa3697ce49348d28d687e025896efbe22b35d01a", "game_demo.toml", L"Saints Row Demo", "demo"}},  // the USA demo
    .options = {},
    .load = sr::LoadSettings,
    .save = sr::SaveSettings,
    .init = nullptr,
    .loaded = sr::LoadMods,
    .window = sr::MouseWindow,
    .message = [](void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result) {
        sr::NoteMenuMouse(msg);
        // F3's frame capture and thread dump are for debug builds
        if (!diag::kDebug && msg == WM_KEYDOWN && wp == VK_F3) {
            *result = 0;
            return true;
        }
        return sr::MenuMessage(hwnd, msg, wp, lp, result) || sr::MouseMessage(hwnd, msg, wp, lp, result);
    },
    .ui = sr::DrawUi,
    // the game sees no buttons while the panel has the controller
    .pad = [](int port, input::Pad& pad) {
        sr::pad::SyncScheme();
        if (port == 0) sr::pad::SwapY(pad);
        if (sr::MenuOpen()) {
            pad = input::Pad{.connected = pad.connected};
        } else if (port == input::KeyboardPort()) {
            sr::keys::Merge(pad);
            sr::MenuMousePad(pad);
        }
        if (port == 0 && !sr::MenuOpen()) sr::NoclipPad(pad);
        // the keyboard never unplugs, so no controller disconnected box while unfocused or in the panel
        if (port == input::KeyboardPort()) pad.connected = true;
    },
    // VIBRATION STRENGTH, and no rumble on keyboard and mouse
    .rumble = [](int port, uint16_t& left, uint16_t& right) {
        uint32_t strength = sr::Get().vibration_strength;
        if (port == input::KeyboardPort() && sr::keys::KbmActive()) strength = 0;
        left = uint16_t(std::min<uint32_t>(left * strength / 100, 0xFFFF));
        right = uint16_t(std::min<uint32_t>(right * strength / 100, 0xFFFF));
    },
    // the main menu: its panel, the logo's silver, unselected rows, the gold highlight and its black label
    .compiler_colours = {.background = 0xFF100B09,
                         .text = 0xFFCECECE,
                         .dim = 0xFF5C5A59,
                         .bar_empty = 0xFF342A0F,
                         .bar_full = 0xFF9C7D2C,
                         .lit_text = 0xFF000000},
    .languages = {app::kEnglish, app::kFrench, app::kGerman, app::kItalian, app::kSpanish},
};
