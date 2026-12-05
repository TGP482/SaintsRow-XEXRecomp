// Recomp Settings, Mouse and Keyboard and Controller in the game's OPTIONS menu, after CONTROLS, DISPLAY and AUDIO,
// and in the pause menu's OPTIONS tab between AUDIO and QUIT GAME.
// Each opens on a list of its categories, then a category's rows, the F10 panel's own; Left and Right change a
// value, A on a bind waits for the key, B goes back up. The pages run in the CONTROLS page's menu state (0x16) with
// its build and input replaced, so the game draws them as any options page, a value in a one choice widget.
// The pause menu INFO tab's ACHIEVEMENTS runs the same page in its own state (0x26) instead of the console's guide.
#include "common/options_menu.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "app/app.h"
#include "common/achievement_icons.h"
#include "common/achievements.h"
#include "common/exit_menu.h"
#include "common/keys.h"
#include "common/menu.h"
#include "common/mouse.h"
#include "common/pad_binds.h"
#include "common/translations.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;
namespace O = sr::options;

namespace {

// menu list: +0 the first item's node, +0x3A u16 item count, +0x3E u16 selected item, +0x188 the scroll arrows'
// flag the pages clear; its items are a ring of nodes, +0 the one before, +4 the one after
constexpr uint32_t kListCount = 0x3A;
constexpr uint32_t kListSelected = 0x3E;
constexpr uint32_t kListArrows = 0x188;
constexpr uint32_t kNodePrev = 0;
constexpr uint32_t kNodeNext = 4;
constexpr uint32_t kOptionsItems = 3;  // CONTROLS, DISPLAY, AUDIO
constexpr uint32_t kControlsState = 0x16;
constexpr uint32_t kOptionsState = 0x15;
constexpr uint32_t kPauseContext = 2;  // Options_Context in the pause menu
constexpr uint32_t kPauseOptionsState = 0x2B;
constexpr uint16_t kPastPauseCases = 4;  // the pause tab's A switch knows items 0 to 3, QUIT GAME 3
constexpr uint32_t kInfoState = 0x20;
constexpr uint32_t kAchievementsState = 0x26;
constexpr uint32_t kInfoAchievements = 5;  // ACHIEVEMENTS in InfoItems
// the input actions the options pages read
constexpr uint32_t kUp = 0x25;
constexpr uint32_t kDown = 0x26;
constexpr uint32_t kLeft = 0x27;
constexpr uint32_t kRight = 0x28;
constexpr uint32_t kBack = 0x38;

// one choice widget a value row draws (ChoiceVtable): +0x10 the choices' texts, +0x110 their ids, +0x210 their
// colours, +0x310 count, +0x314 the choice shown, +0x318 u8 drawn with its arrows
constexpr uint32_t kChoiceTexts = 0x10;
constexpr uint32_t kChoiceIds = 0x110;
constexpr uint32_t kChoiceColours = 0x210;
constexpr uint32_t kChoiceCount = 0x310;
constexpr uint32_t kChoiceArrows = 0x318;
constexpr uint32_t kChoiceBytes = 0x340;

constexpr uint32_t kMaxRows = 48;
constexpr uint32_t kTextChars = 64;
constexpr uint32_t kTextBytes = kTextChars * 2;
constexpr uint32_t kHintChars = 256;
constexpr float kIconGap = 0.25f;  // of the icon's size, between it and the label

// guest block: the header's title and subtitle pointers, the two capture prompts, then per row a label, a value text
// and a widget, then the hint line and the achievements page's heading
struct Block {
    uint32_t header = 0;
    uint32_t title = 0;
    uint32_t prompts = 0;
    uint32_t labels = 0;
    uint32_t values = 0;
    uint32_t widgets = 0;
    uint32_t hint = 0;
    uint32_t measure = 0;  // Text_Measure's {width, height}
    uint32_t heading = 0;
};
Block g_block;

// what the page shows: none, the page's categories, or one category's rows
int g_page = -1;
int g_category = -1;  // its heading's index in the page's rows, -1 for the categories
std::vector<O::Row> g_rows;  // the rows on the list now, in list order
int g_capture = -1;  // the list item of the bind waiting for a key
int g_pause_item = -1;  // the pause tab's item A picked, while its switch sees the item it knows
bool g_capture_armed = false;
bool g_achievements = false;  // the INFO tab's ACHIEVEMENTS page is up, in place of g_page's
bool g_reset_confirmed = false;  // YES on the reset's confirm box, taken by the page's next input
float g_row_icon = 0;  // an unselected achievement row's icon size
uint32_t g_drawn_widget = 0;  // the choice widget Choice_Draw is drawing, 0 outside it
constexpr char kResetLabel[] = "Reset to Default";
constexpr char kAchievementsResetLabel[] = "Reset Achievements";

bool EnsureBlock() {
    if (g_block.header) return true;
    uint32_t size = 16 + kTextBytes * 3 + kMaxRows * (kTextBytes * 2 + kChoiceBytes) + kHintChars * 2 + 8 + kTextBytes;
    uint32_t base = mem::AllocSystem(size);
    if (!base) return false;
    g_block.header = base;
    g_block.title = base + 16;
    g_block.prompts = g_block.title + kTextBytes;
    g_block.labels = g_block.prompts + kTextBytes * 2;
    g_block.values = g_block.labels + kMaxRows * kTextBytes;
    g_block.widgets = g_block.values + kMaxRows * kTextBytes;
    g_block.hint = g_block.widgets + kMaxRows * kChoiceBytes;
    g_block.measure = g_block.hint + kHintChars * 2;
    g_block.heading = g_block.measure + 8;
    return true;
}

std::u16string_view ResetQuestion() {
    switch (app::BootLanguage()) {
        case app::kFrench: return u"Voulez-vous vraiment réinitialiser tous les succès ?";
        case app::kGerman: return u"Möchtest du wirklich alle Erfolge zurücksetzen?";
        case app::kItalian: return u"Vuoi davvero azzerare tutti gli obiettivi?";
        case app::kSpanish: return u"¿Seguro que quieres restablecer todos los logros?";
        default: return u"Are you sure you want to reset every achievement?";
    }
}

// lower case for ASCII and the Latin-1 capitals the translations use
char16_t LowerCase(char16_t c) {
    bool upper = (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7);
    return upper ? char16_t(c + 0x20) : c;
}

bool IsLower(char16_t c) { return (c >= 'a' && c <= 'z') || (c >= 0xDF && c <= 0xFF && c != 0xF7); }

// ß and ÿ have no Latin-1 capital
char16_t UpperCase(char16_t c) { return IsLower(c) && c != 0xDF && c != 0xFF ? char16_t(c - 0x20) : c; }

bool Has(std::span<const std::u16string_view> list, const std::u16string& word) {
    return std::ranges::find(list, word) != list.end();
}

// the words a title keeps in lower case after its first, in the language the game booted with
std::span<const std::u16string_view> SmallWords() {
    static constexpr std::u16string_view kEnglish[] = {u"AND", u"OR", u"TO", u"OF"};
    static constexpr std::u16string_view kFrench[] = {u"ET", u"OU", u"DE",  u"DU",  u"DES",  u"LA", u"LE", u"LES",
                                                      u"EN", u"SUR", u"PAR", u"POUR", u"AU", u"AUX", u"À"};
    static constexpr std::u16string_view kGerman[] = {u"UND", u"ODER", u"VON", u"ZU",  u"MIT", u"IM",
                                                      u"DER", u"DIE",  u"DAS", u"DES", u"BEIM"};
    static constexpr std::u16string_view kItalian[] = {u"E",  u"O",   u"DI",  u"DA", u"DEL", u"DELLA", u"DELLE", u"DEI",
                                                       u"IN", u"PER", u"CON", u"SU", u"A",   u"AL",    u"ALLA"};
    static constexpr std::u16string_view kSpanish[] = {u"Y",   u"O",  u"DE",  u"DEL", u"LA",   u"EL", u"LOS",
                                                       u"LAS", u"EN", u"POR", u"CON", u"PARA", u"AL", u"A"};
    switch (app::BootLanguage()) {
        case app::kFrench: return kFrench;
        case app::kGerman: return kGerman;
        case app::kItalian: return kItalian;
        case app::kSpanish: return kSpanish;
        default: return kEnglish;
    }
}

// the panel's upper case words in title case; acronyms, mixed case words and key names stay as they are. A key a
// value names beside " / " is no small word, and an elided article (D'AFFICHAGE) is lower case after the first word
std::u16string TitleCase(std::u16string text) {
    static constexpr std::u16string_view kAcronyms[] = {u"HDR", u"MSAA", u"SMAA", u"TAA", u"FSR3", u"FPS", u"PNG",
                                                        u"DDS", u"HUD", u"LMB", u"RMB", u"MMB", u"LB",   u"RB",
                                                        u"LT",  u"RT",  u"LS",  u"RS",  u"IP"};
    size_t start = 0;
    while (start < text.size()) {
        size_t end = std::min(text.find(u' ', start), text.size());
        std::u16string word = text.substr(start, end - start);
        // an API's own spelling
        if (word == u"DIRECTX") {
            word = u"DirectX";
            text.replace(start, word.size(), word);
        }
        bool upper = std::none_of(word.begin(), word.end(), IsLower);
        bool acronym = Has(kAcronyms, word);
        bool key = (start >= 2 && text[start - 2] == u'/') || (end + 1 < text.size() && text[end + 1] == u'/');
        bool elided = word.size() > 2 && word[1] == u'\'';
        bool small = start > 0 && (elided || (Has(SmallWords(), word) && !key));
        if (upper && !acronym) {
            for (size_t i = small ? start : start + 1; i < end; i++) text[i] = LowerCase(text[i]);
        }
        start = end + 1;
    }
    return text;
}

void PutUtf16(uint32_t at, const std::u16string& text, uint32_t chars) {
    uint32_t n = 0;
    for (; n < text.size() && n + 1 < chars; n++) W16(at + n * 2, uint16_t(text[n]));
    W16(at + n * 2, 0);
}

void PutText(uint32_t at, std::string_view text) {
    PutUtf16(at, TitleCase(sr::Utf16(sr::Translate(text))), kTextChars);
}

// achievement names keep the SPA's own case
void PutLabel(uint32_t at, const O::Row& row) {
    if (g_achievements && row.kind == O::Row::Value) PutUtf16(at, sr::Utf16(row.label), kTextChars);
    else PutText(at, row.label);
}

std::vector<O::Row> PageRows() { return g_achievements ? sr::achievements::Rows() : O::Rows(g_page); }

std::string RowValue(const O::Row& row) {
    return g_achievements ? sr::achievements::Value(row) : O::Value(row);
}

// the INFO tab's ACHIEVEMENTS in the header font's capitals
uint32_t PutHeading() {
    uint32_t from = R32(SYM_InfoItems + kInfoAchievements * 4);
    uint32_t n = 0;
    for (; from && n + 1 < kTextChars && R16(from + n * 2); n++) {
        W16(g_block.heading + n * 2, uint16_t(UpperCase(char16_t(R16(from + n * 2)))));
    }
    W16(g_block.heading + n * 2, 0);
    return g_block.heading;
}

// a guest call that leaves the hook's own return address as it was
uint64_t Call(PPCContext& ctx, uint32_t fn, std::initializer_list<uint32_t> args) {
    uint64_t lr = ctx.lr;
    uint64_t r = CallGuest(ctx, fn, args);
    ctx.lr = lr;
    return r;
}

bool Pressed(PPCContext& ctx, uint32_t fn, std::initializer_list<uint32_t> args) {
    return (Call(ctx, fn, args) & 0xFF) && (Call(ctx, SYM_Menu_InputReady, {}) & 0xFF);
}

uint32_t Widget(uint32_t row) { return g_block.widgets + row * kChoiceBytes; }

void UpdateValue(uint32_t row) { PutText(g_block.values + row * kTextBytes, RowValue(g_rows[row])); }

// what a bind row shows while it waits for its key or button
uint32_t Prompt(O::Row::Kind kind) {
    uint32_t at = g_block.prompts + (kind == O::Row::PadBind ? kTextBytes : 0);
    PutText(at, kind == O::Row::PadBind ? "Press a Button" : "Press a Key");
    return at;
}

// a one choice widget showing the row's value
uint32_t ValueWidget(uint32_t row) {
    uint32_t w = Widget(row);
    for (uint32_t i = 0; i < kChoiceBytes; i += 4) W32(w + i, 0);
    W32(w, SYM_ChoiceVtable);
    W32(w + kChoiceTexts, g_block.values + row * kTextBytes);
    W32(w + kChoiceIds, 0xFFFFFFFFu);
    W32(w + kChoiceColours, R32(SYM_MenuTextColour));
    W32(w + kChoiceCount, 1);
    W8(w + kChoiceArrows, 1);
    // a bind row's prompt as a second choice never shown, so the value column fits it (82292008 measures all)
    if (g_rows[row].kind != O::Row::Value) {
        W32(w + kChoiceTexts + 4, Prompt(g_rows[row].kind));
        W32(w + kChoiceIds + 4, 0xFFFFFFFFu);
        W32(w + kChoiceColours + 4, R32(SYM_MenuTextColour));
        W32(w + kChoiceCount, 2);
    }
    UpdateValue(row);
    return w;
}

// the page's categories, then RESET TO DEFAULT; or the category's rows
void FillRows() {
    g_rows.clear();
    std::vector<O::Row> all = PageRows();
    if (g_category < 0) {
        for (const O::Row& r : all) {
            if (r.kind == O::Row::Heading) g_rows.push_back(r);
        }
        g_rows.push_back({O::Row::Heading, -1, g_achievements ? kAchievementsResetLabel : kResetLabel});
        return;
    }
    for (size_t i = size_t(g_category) + 1; i < all.size() && all[i].kind != O::Row::Heading; i++) {
        g_rows.push_back(all[i]);
    }
}

// as the CONTROLS page builds itself: header, then a list item per row
void Build(PPCContext& ctx, int selected) {
    if (!EnsureBlock()) return;
    FillRows();
    if (g_rows.size() > kMaxRows) g_rows.resize(kMaxRows);
    std::string title = g_achievements ? "" : O::PageTitle(g_page);
    if (g_category >= 0) title = PageRows()[size_t(g_category)].label;
    PutText(g_block.title, title);
    uint32_t options_title = R32(SYM_OptionsTitle);
    if (g_achievements) options_title = PutHeading();
    uint32_t header_lines = title.empty() ? 1 : 2;
    // the front end frames the page itself, the pause menu keeps its own frame
    if (Call(ctx, SYM_Options_Context, {}) == 0) {
        Call(ctx, SYM_Menu_ResetTitle, {});
        Call(ctx, SYM_Menu_ResetTabs, {});
        Call(ctx, SYM_Menu_ResetHints, {});
        if (SYM_Menu_ResetPrompts) Call(ctx, SYM_Menu_ResetPrompts, {});  // the demo's menus set the prompt inline
        W32(SYM_MenuBackPrompt, uint32_t(Call(ctx, SYM_Strings_Get, {SYM_BackPromptKey})));
        W32(SYM_MenuBackPrompt - 4, 0);
        Call(ctx, SYM_Menu_Title, {0xFFFFFFFFu, options_title});
    }
    W32(g_block.header, options_title);
    W32(g_block.header + 4, g_block.title);
    Call(ctx, SYM_Menu_Init, {g_block.header, header_lines, 0, 1, 0});
    for (uint32_t i = 0; i < g_rows.size(); i++) {
        const O::Row& r = g_rows[i];
        uint32_t label = g_block.labels + i * kTextBytes;
        PutLabel(label, r);
        // an achievements heading shows its count, the reset row none
        bool counted = g_achievements && r.id >= 0;
        uint32_t widget = r.kind == O::Row::Heading && !counted ? 0 : ValueWidget(i);
        Call(ctx, SYM_Menu_AddItem, {label, widget, i == uint32_t(selected), 0xFFFFFFFFu, 1, 0});
    }
    uint32_t list = R32(SYM_MenuList);
    Call(ctx, SYM_Menu_SetSelection, {uint32_t(selected)});
    W32(list + kListArrows, 0);
    W32(SYM_MenuRebuild, 1);
    ctx.f[1] = 0.0;
    Call(ctx, SYM_Menu_Layout, {0xFFFFFFFFu, 0xFFFFFFFFu});
}

void Open(PPCContext& ctx, int category, int selected) {
    g_category = category;
    g_capture = -1;
    Build(ctx, selected);
}

// the category's heading index on its page
int CategoryIndex(int item) {
    std::vector<O::Row> all = PageRows();
    int seen = -1;
    for (size_t i = 0; i < all.size(); i++) {
        if (all[i].kind == O::Row::Heading && ++seen == item) return int(i);
    }
    return -1;
}

int CategoryItem(int category) {
    std::vector<O::Row> all = PageRows();
    int seen = -1;
    for (int i = 0; i <= category && i < int(all.size()); i++) {
        if (all[size_t(i)].kind == O::Row::Heading) seen++;
    }
    return seen;
}

// Escape cancels, any other key or mouse button binds once the keys that started it are up; a controller button's
// row takes a bindable button, Back cancels it too
void PollCapture(PPCContext& ctx) {
    uint32_t row = uint32_t(g_capture);
    bool pad = g_rows[row].kind == O::Row::PadBind;
    uint8_t vk = sr::keys::PressedKey();
    int button = pad ? sr::pad::HeldButton() : -1;
    if (!g_capture_armed) {
        g_capture_armed = vk == 0 && button < 0;
        return;
    }
    bool cancel = vk == VK_ESCAPE || button == sr::pad::kBack;
    if (pad && !cancel && !sr::pad::Bindable(button)) return;
    if (!pad && !vk) return;
    if (!cancel && pad) sr::pad::Bind(g_rows[row].id, button);
    if (!cancel && !pad) sr::keys::Bind(g_rows[row].id, vk, 0);
    if (!cancel) app::Save();
    g_capture = -1;
    UpdateValue(row);
    Call(ctx, SYM_Menu_PlaySound, {R32(SYM_SelectSound), 1, 1});
}

void Back(PPCContext& ctx) {
    Call(ctx, SYM_Menu_PlaySound, {R32(SYM_BackSound), 0, 1});
    if (g_category >= 0) {
        Open(ctx, -1, CategoryItem(g_category));
        return;
    }
    g_page = -1;
    W32(SYM_MenuRebuild, 1);
    if (g_achievements) {
        g_achievements = false;
        W32(SYM_MenuState, kInfoState);
        return;
    }
    bool pause = Call(ctx, SYM_Options_Context, {}) == kPauseContext;
    W32(SYM_MenuState, pause ? kPauseOptionsState : kOptionsState);
}

void Confirm(PPCContext& ctx, uint32_t item) {
    const O::Row& r = g_rows[item];
    if (g_achievements && g_category >= 0) return;
    Call(ctx, SYM_Menu_PlaySound, {R32(SYM_SelectSound), 1, 1});
    // RESET TO DEFAULT is the categories' last item
    if (g_category < 0 && item + 1 == g_rows.size() && g_achievements) {
        sr::Confirm(ctx, ResetQuestion(), [] { g_reset_confirmed = true; });
        return;
    }
    if (g_category < 0 && item + 1 == g_rows.size()) {
        O::Reset(g_page);
        return;
    }
    if (g_category < 0) {
        Open(ctx, CategoryIndex(int(item)), 0);
        return;
    }
    if (r.kind == O::Row::Bind || r.kind == O::Row::PadBind) {
        g_capture = int(item);
        g_capture_armed = false;
        PutText(g_block.values + item * kTextBytes, r.kind == O::Row::Bind ? "Press a Key" : "Press a Button");
        return;
    }
    O::Step(r, 1);
    UpdateValue(item);
}

void Change(PPCContext& ctx, uint32_t item, int step) {
    const O::Row& r = g_rows[item];
    if (g_category < 0 || r.kind != O::Row::Value || g_achievements) return;
    O::Step(r, step);
    UpdateValue(item);
    Call(ctx, SYM_Menu_PlaySound, {R32(SYM_SelectSound), 0, 1});
}

// the selected achievement's description on the frame's hint line
void UpdateHint() {
    uint32_t item = R16(R32(SYM_MenuList) + kListSelected);
    std::string text = item < g_rows.size() ? sr::achievements::Description(g_rows[item]) : "";
    PutUtf16(g_block.hint, sr::Utf16(text), kHintChars);
    W32(SYM_MenuHint, g_block.hint);
    W8(SYM_MenuHint - 4, 0);
}

// as the CONTROLS page reads its input
void Input(PPCContext& ctx) {
    sr::NoteListPage();
    if (std::exchange(g_reset_confirmed, false) && g_achievements) {
        sr::achievements::Reset();
        Open(ctx, -1, int(g_rows.size()) - 1);
    }
    uint32_t list = R32(SYM_MenuList);
    if (g_capture >= 0) {
        PollCapture(ctx);
    } else if (Pressed(ctx, SYM_Input_Held, {kUp})) {
        Call(ctx, SYM_Menu_Up, {1});
    } else if (Pressed(ctx, SYM_Input_Held, {kDown})) {
        Call(ctx, SYM_Menu_Down, {1});
    } else if (Pressed(ctx, SYM_Input_Pressed, {kBack})) {
        Back(ctx);
    } else {
        uint32_t item = R16(list + kListSelected);
        bool valid = item < g_rows.size();
        if (valid && Pressed(ctx, SYM_Input_Confirm, {})) Confirm(ctx, item);
        else if (valid && Pressed(ctx, SYM_Input_Held, {kLeft})) Change(ctx, item, -1);
        else if (valid && Pressed(ctx, SYM_Input_Held, {kRight})) Change(ctx, item, 1);
    }
    if (g_achievements) UpdateHint();
    Call(ctx, SYM_Menu_InputEnd, {});
}

// the options list's item for a recomp page, opened on its categories
void OpenPage(uint32_t item) {
    g_page = int(item - kOptionsItems);
    g_category = -1;
    g_achievements = false;
    W32(SYM_MenuRebuild, 1);
    W32(SYM_MenuState, kControlsState);
}

}  // namespace

void sr::AddOptionsItems(PPCContext& ctx) {
    if (!EnsureBlock()) return;
    g_page = -1;
    uint64_t selection = ctx.r[3];
    for (int page = 0; page < O::PageCount(); page++) {
        uint32_t label = g_block.labels + uint32_t(page) * kTextBytes;
        PutText(label, O::PageTitle(page));
        Call(ctx, SYM_Menu_AddItem, {label, 0, 0, 0xFFFFFFFFu, 1, 0});
    }
    ctx.r[3] = selection;
}

// A does nothing on an achievement, so the hint line's key is greyed and its text is not
bool sr::PromptKeyGreyed(uint32_t text) { return g_achievements && g_category >= 0 && text && text == g_block.hint; }

// binds are set by a key press and achievements are only shown, so neither steps left or right
bool sr::ValueArrowsHidden() {
    uint32_t offset = g_drawn_widget - g_block.widgets;
    uint32_t row = offset / kChoiceBytes;
    if (!g_drawn_widget || offset % kChoiceBytes || row >= g_rows.size()) return false;
    return g_achievements || g_rows[row].kind == O::Row::Bind || g_rows[row].kind == O::Row::PadBind;
}

// Text_Draw (x, y, text, unused, font, render state, f1 scale): a square as tall as the line
void sr::AchievementRowIcon(PPCContext& ctx) {
    uint32_t offset = uint32_t(ctx.r[5]) - g_block.labels;
    uint32_t row = offset / kTextBytes;
    if (!g_achievements || g_category < 0 || offset % kTextBytes || row >= g_rows.size()) return;
    uint32_t image = sr::achievements::Image(g_rows[row]);
    if (!image) return;
    PPCContext saved = ctx;
    uint32_t text = uint32_t(saved.r[5]);
    uint32_t font = uint32_t(saved.r[7]);
    CallGuest(ctx, SYM_Text_Measure, {g_block.measure, g_block.measure + 4, text, 0xFFFFFFFFu, font});
    float line = float(int32_t(R32(g_block.measure + 4)) * saved.f[1]);
    // the selected row's label is drawn larger; its icon keeps the other rows' size, centred on its line
    bool selected = row == R16(R32(SYM_MenuList) + kListSelected);
    if (!selected) g_row_icon = line;
    float size = selected && g_row_icon > 0 ? g_row_icon : line;
    float x = float(int32_t(saved.r[3]));
    float y = float(int32_t(saved.r[4]));
    bool locked = sr::achievements::Locked(g_rows[row]);
    sr::achievement_icons::Draw(ctx, image, x, y + (line - size) / 2, size, 1.0f, locked);
    ctx = saved;
    ctx.r[3] = uint32_t(std::lround(x + size * (1 + kIconGap)));
}

void sr::PickOptionsItem(PPCContext&) {
    uint32_t item = R16(R32(SYM_MenuList) + kListSelected);
    if (item < kOptionsItems || item >= kOptionsItems + uint32_t(O::PageCount())) return;
    OpenPage(item);
}

// the pause tab's build (822B7328) before its layout: the pages go on the end, then QUIT GAME moves after them
void PauseOptionsItems(PPCContext& ctx, uint8_t*) {
    uint32_t list = R32(SYM_MenuList);
    uint32_t head = R32(list);
    if (!head || R16(list + kListCount) != kOptionsItems + 1) return;
    uint32_t quit = R32(head + kNodePrev);
    sr::AddOptionsItems(ctx);
    uint32_t before = R32(quit + kNodePrev);
    uint32_t after = R32(quit + kNodeNext);
    W32(before + kNodeNext, after);
    W32(after + kNodePrev, before);
    uint32_t last = R32(head + kNodePrev);
    W32(quit + kNodePrev, last);
    W32(quit + kNodeNext, head);
    W32(last + kNodeNext, quit);
    W32(head + kNodePrev, quit);
}

// the pause tab's input (822B7D68) once A is pressed, before its switch on the item
void PauseOptionsPick(PPCContext&, uint8_t*) {
    uint32_t list = R32(SYM_MenuList);
    uint32_t item = R16(list + kListSelected);
    uint32_t quit = kOptionsItems + uint32_t(O::PageCount());
    if (item < kOptionsItems || item > quit) return;
    g_pause_item = int(item);
    if (item == quit) {
        W16(list + kListSelected, kOptionsItems);
        return;
    }
    // past the switch's cases A only plays the select sound
    W16(list + kListSelected, kPastPauseCases);
    OpenPage(item);
}

// after the switch, the item picked selected again
void PauseOptionsPicked(PPCContext&, uint8_t*) {
    if (g_pause_item < 0) return;
    W16(R32(SYM_MenuList) + kListSelected, uint16_t(g_pause_item));
    g_pause_item = -1;
}

PPC_EXTERN_FUNC(GUEST_ORIG(Controls_Build));
PPC_EXTERN_FUNC(GUEST_ORIG(Controls_Input));

PPC_FUNC(GUEST(Controls_Build)) {
    if (g_page < 0) {
        GUEST_ORIG(Controls_Build)(ctx, base);
        return;
    }
    Open(ctx, -1, 0);
}

PPC_FUNC(GUEST(Controls_Input)) {
    if (g_page < 0) {
        GUEST_ORIG(Controls_Input)(ctx, base);
        return;
    }
    Input(ctx);
}

PPC_EXTERN_FUNC(GUEST_ORIG(InfoPage_Input));
PPC_EXTERN_FUNC(GUEST_ORIG(Choice_Draw));

PPC_FUNC(GUEST(Choice_Draw)) {
    g_drawn_widget = uint32_t(ctx.r[3]);
    GUEST_ORIG(Choice_Draw)(ctx, base);
    g_drawn_widget = 0;
}

PPC_FUNC(GUEST(Achievements_Build)) {
    if (!EnsureBlock()) return;
    g_achievements = true;
    g_page = -1;
    sr::achievements::Refresh();
    Open(ctx, -1, 0);
}

PPC_FUNC(GUEST(InfoPage_Input)) {
    if (!g_achievements || R32(SYM_MenuStateNow) != kAchievementsState) {
        GUEST_ORIG(InfoPage_Input)(ctx, base);
        return;
    }
    Input(ctx);
}
