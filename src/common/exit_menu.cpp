// Exit to Desktop: an item after EXTRAS on the main menu. Picking it opens the game's own confirm box, as the quit
// dialog at 8281D460 is built, with the WARNING title and YES / NO; YES closes the window. Other pages ask through
// the same box (sr::Confirm).
#include "common/exit_menu.h"

#include <string_view>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "app/app.h"
#include "common/main_menu.h"
#include "common/options_menu.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// menu list: +0x3A u16 item count, +0x3E u16 selected item
constexpr uint32_t kListCount = 0x3A;
constexpr uint32_t kListSelected = 0x3E;

// confirm box, a screen pushed with Screen_Push: +0 vtable, +8 result callback (1 yes, 2 back), +0xC title, +0x10
// text, +0x14 / +0x18 the two buttons, +0x2C a float the game sets to 120
constexpr uint32_t kBoxCallback = 0x08;
constexpr uint32_t kBoxTitle = 0x0C;
constexpr uint32_t kBoxText = 0x10;
constexpr uint32_t kBoxYes = 0x14;
constexpr uint32_t kBoxNo = 0x18;
constexpr uint32_t kBoxWidth = 0x2C;
constexpr uint32_t kBoxBytes = 0x30;
constexpr uint32_t kYes = 1;
constexpr uint32_t kBack = 2;
constexpr uint32_t kQuestionChars = 128;

constexpr char kWarningKey[] = "MENU_TITLE_WARNING";

struct Texts {
    std::u16string_view item;
    std::u16string_view question;
};

Texts Local() {
    switch (app::BootLanguage()) {
        case app::kFrench: return {u"QUITTER VERS LE BUREAU", u"Voulez-vous vraiment quitter vers le bureau ?"};
        case app::kGerman: return {u"ZUM DESKTOP BEENDEN", u"Möchtest du das Spiel wirklich beenden?"};
        case app::kItalian: return {u"ESCI AL DESKTOP", u"Vuoi davvero uscire al desktop?"};
        case app::kSpanish: return {u"SALIR AL ESCRITORIO", u"¿Seguro que quieres salir al escritorio?"};
        default: return {u"EXIT TO DESKTOP", u"Are you sure you want to exit to the desktop?"};
    }
}

// block: the box, the item's text, the warning key, then the question asked
uint32_t g_box = 0;
uint32_t g_item = 0;
uint32_t g_warning_key = 0;
uint32_t g_question = 0;
int g_exit_index = -1;
void (*g_on_yes)() = nullptr;  // the box asking, null when none

uint32_t PutWide(uint32_t& at, std::u16string_view text) {
    uint32_t start = at;
    for (char16_t c : text) {
        W16(at, uint16_t(c));
        at += 2;
    }
    W16(at, 0);
    at = (at + 2 + 3) & ~3u;
    return start;
}

bool EnsureBlock() {
    if (g_box) return true;
    Texts texts = Local();
    uint32_t size = kBoxBytes + uint32_t(texts.item.size()) * 2 + sizeof(kWarningKey) + kQuestionChars * 2 + 16;
    uint32_t block = mem::AllocSystem(size);
    if (!block) return false;
    uint32_t at = block + kBoxBytes;
    g_item = PutWide(at, texts.item);
    g_warning_key = at;
    for (uint32_t i = 0; i < sizeof(kWarningKey); i++) W8(at + i, uint8_t(kWarningKey[i]));
    g_question = (at + sizeof(kWarningKey) + 3) & ~3u;
    g_box = block;
    return true;
}

void ClosePc() { PostMessageW(static_cast<HWND>(app::Window()), WM_CLOSE, 0, 0); }

}  // namespace

// the box as the game builds its quit dialog, its strings in the game's language
void sr::Confirm(PPCContext& ctx, std::u16string_view question, void (*on_yes)()) {
    if (!EnsureBlock()) return;
    uint32_t n = 0;
    for (; n < question.size() && n + 1 < kQuestionChars; n++) W16(g_question + n * 2, uint16_t(question[n]));
    W16(g_question + n * 2, 0);
    for (uint32_t i = 0; i < kBoxBytes; i += 4) W32(g_box + i, 0);
    W32(g_box, SYM_QuitBoxVtable);
    W32(g_box + kBoxCallback, SYM_QuitBox_Result);
    W32(g_box + kBoxTitle, uint32_t(CallGuest(ctx, SYM_Strings_Get, {g_warning_key})));
    W32(g_box + kBoxText, g_question);
    W32(g_box + kBoxYes, R32(SYM_YesText));
    W32(g_box + kBoxNo, R32(SYM_NoText));
    W32(g_box + kBoxWidth, 0x42F00000);  // 120.0f
    g_on_yes = on_yes;
    CallGuest(ctx, SYM_Screen_Push, {g_box, 1});
}

PPC_EXTERN_FUNC(GUEST_ORIG(Menu_SetSelection));
PPC_EXTERN_FUNC(GUEST_ORIG(Menu_PlaySound));
PPC_EXTERN_FUNC(GUEST_ORIG(QuitBox_Result));

// the main menu's build ends by restoring its selection; XBOX LIVE comes off and the item goes in before that, last on
// the list
PPC_FUNC(GUEST(Menu_SetSelection)) {
    if (uint32_t(ctx.lr) == SYM_OptionsSelection_return) sr::AddOptionsItems(ctx);
    if (uint32_t(ctx.lr) == SYM_MainMenuSelection_return) sr::HideLiveItem();
    if (uint32_t(ctx.lr) == SYM_MainMenuSelection_return && EnsureBlock()) {
        uint64_t selection = ctx.r[3];
        uint64_t lr = ctx.lr;
        g_exit_index = R16(R32(SYM_MenuList) + kListCount);
        CallGuest(ctx, SYM_Menu_AddItem, {g_item, 0, 0, 0xFFFFFFFFu, 1, 0});
        ctx.r[3] = selection;
        ctx.lr = lr;
    }
    GUEST_ORIG(Menu_SetSelection)(ctx, base);
}

// the main menu plays the select sound once A picked an item, then acts on the built items 0 to 6
PPC_FUNC(GUEST(Menu_PlaySound)) {
    bool main_menu = uint32_t(ctx.lr) == SYM_MainMenuPick_return;
    bool options = uint32_t(ctx.lr) == SYM_OptionsPick_return;
    GUEST_ORIG(Menu_PlaySound)(ctx, base);
    if (options) sr::PickOptionsItem(ctx);
    if (main_menu && g_exit_index >= 0 && R16(R32(SYM_MenuList) + kListSelected) == g_exit_index) {
        sr::Confirm(ctx, Local().question, ClosePc);
    }
}

// the quit dialog's result; for our box only its closing work runs, as for back
PPC_FUNC(GUEST(QuitBox_Result)) {
    if (!g_on_yes) {
        GUEST_ORIG(QuitBox_Result)(ctx, base);
        return;
    }
    void (*on_yes)() = std::exchange(g_on_yes, nullptr);
    bool yes = uint32_t(ctx.r[3]) == kYes;
    ctx.r[3] = kBack;
    GUEST_ORIG(QuitBox_Result)(ctx, base);
    if (yes) on_yes();
}
