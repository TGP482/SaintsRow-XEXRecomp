#include "common/keys.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <mutex>

#include <toml++/toml.hpp>

#include "app/app.h"
#include "common/mouse.h"
#include "common/prompts.h"
#include "core/input.h"
#include "xdk/hle.h"

namespace sr::keys {

uint64_t NowMs() {
    auto since = std::chrono::steady_clock::now().time_since_epoch();
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(since).count());
}

namespace {

// what an action presses on the pad
enum class Target : uint8_t { Button, LeftTrigger, RightTrigger, MoveUp, MoveDown, MoveLeft, MoveRight, Walk, Host };

struct ActionInfo {
    const char* key;  // settings file name
    const char* label;
    uint8_t first;
    uint8_t second;
    Target target;
    uint16_t button;  // for Target::Button
};

constexpr ActionInfo kActions[kActionCount] = {
    {"move_forward", "MOVE FORWARD", 'W', 0, Target::MoveUp, 0},
    {"move_back", "MOVE BACK", 'S', 0, Target::MoveDown, 0},
    {"move_left", "MOVE LEFT", 'A', 0, Target::MoveLeft, 0},
    {"move_right", "MOVE RIGHT", 'D', 0, Target::MoveRight, 0},
    {"walk", "WALK", VK_CAPITAL, 0, Target::Walk, 0},
    {"sprint", "SPRINT", VK_SHIFT, 0, Target::Button, input::kRightShoulder},
    {"jump", "JUMP", VK_SPACE, 0, Target::Button, input::kX},
    {"crouch", "CROUCH", 'C', 0, Target::Button, input::kLeftThumb},
    {"fire", "FIRE / RIGHT PUNCH", VK_LBUTTON, 0, Target::RightTrigger, 0},
    {"left_punch", "LEFT PUNCH / LIGHT TOSS", VK_RBUTTON, 0, Target::LeftTrigger, 0},
    {"kick", "KICK", VK_CONTROL, 0, Target::Button, input::kLeftShoulder},
    {"reload", "RELOAD / PICK UP WEAPON", 'R', 0, Target::Button, input::kA},
    {"action", "ENTER VEHICLE / ACTION", 'E', 0, Target::Button, input::kY},
    {"weapon_select", "WEAPON SELECT", 'Q', 0, Target::Button, input::kB},
    {"zoom", "FINE AIM", 'V', 0, Target::Button, input::kRightThumb},
    {"homies", "RECRUIT / DISMISS HOMIES", VK_UP, 0, Target::Button, input::kDpadUp},
    {"cancel_activity", "CANCEL ACTIVITY", VK_DOWN, 0, Target::Button, input::kDpadDown},
    {"previous_song", "PREVIOUS SONG", VK_LEFT, 0, Target::Button, input::kDpadLeft},
    {"next_song", "NEXT SONG", VK_RIGHT, 0, Target::Button, input::kDpadRight},
    {"map", "MAP", VK_TAB, 0, Target::Button, input::kBack},
    {"pause", "PAUSE", VK_ESCAPE, 0, Target::Button, input::kStart},
    {"vehicle_accelerate", "ACCELERATE", 'W', 0, Target::Button, input::kA},
    {"vehicle_reverse", "BRAKE / REVERSE", 'S', 0, Target::Button, input::kX},
    {"vehicle_steer_left", "STEER LEFT", 'A', 0, Target::MoveLeft, 0},
    {"vehicle_steer_right", "STEER RIGHT", 'D', 0, Target::MoveRight, 0},
    {"vehicle_handbrake", "HANDBRAKE", VK_SPACE, 0, Target::LeftTrigger, 0},
    {"vehicle_fire", "FIRE", VK_LBUTTON, 0, Target::RightTrigger, 0},
    {"vehicle_exit", "EXIT VEHICLE", 'E', 0, Target::Button, input::kY},
    {"vehicle_weapon_select", "WEAPON SELECT", 'Q', 0, Target::Button, input::kB},
    {"vehicle_look_left", "LOOK LEFT", 'O', 0, Target::Button, input::kLeftShoulder},
    {"vehicle_look_right", "LOOK RIGHT", 'P', 0, Target::Button, input::kRightShoulder},
    {"vehicle_look_behind", "LOOK BEHIND", 'X', 0, Target::Button, input::kLeftShoulder | input::kRightShoulder},
    {"vehicle_horn", "HORN / HYDRAULICS", 'H', 0, Target::Button, input::kLeftThumb},
    {"vehicle_nitrous", "NITROUS / HYDRAULIC JUMP", VK_SHIFT, 0, Target::Button, input::kRightThumb},
    {"vehicle_homies", "RECRUIT / DISMISS HOMIES", VK_UP, 0, Target::Button, input::kDpadUp},
    {"vehicle_cancel_activity", "CANCEL ACTIVITY", VK_DOWN, 0, Target::Button, input::kDpadDown},
    {"vehicle_previous_station", "PREVIOUS STATION", VK_LEFT, 0, Target::Button, input::kDpadLeft},
    {"vehicle_next_station", "NEXT STATION", VK_RIGHT, 0, Target::Button, input::kDpadRight},
    {"vehicle_map", "MAP", VK_TAB, 0, Target::Button, input::kBack},
    {"vehicle_pause", "PAUSE", VK_ESCAPE, 0, Target::Button, input::kStart},
    {"next_weapon", "NEXT WEAPON", kWheelDown, 0, Target::Host, 0},
    {"previous_weapon", "PREVIOUS WEAPON", kWheelUp, 0, Target::Host, 0},
    {"weapon_slot_1", "WEAPON SLOT 1", '1', 0, Target::Host, 0},
    {"weapon_slot_2", "WEAPON SLOT 2", '2', 0, Target::Host, 0},
    {"weapon_slot_3", "WEAPON SLOT 3", '3', 0, Target::Host, 0},
    {"weapon_slot_4", "WEAPON SLOT 4", '4', 0, Target::Host, 0},
    {"weapon_slot_5", "WEAPON SLOT 5", '5', 0, Target::Host, 0},
    {"weapon_slot_6", "WEAPON SLOT 6", '6', 0, Target::Host, 0},
    {"weapon_slot_7", "WEAPON SLOT 7", '7', 0, Target::Host, 0},
    {"weapon_slot_8", "WEAPON SLOT 8", '8', 0, Target::Host, 0},
    {"item_up", "ITEM / ACTION UP", VK_F5, 0, Target::Host, 0},
    {"item_right", "ITEM / ACTION RIGHT", VK_F6, 0, Target::Host, 0},
    {"item_down", "ITEM / ACTION DOWN", VK_F7, 0, Target::Host, 0},
    {"item_left", "ITEM / ACTION LEFT", VK_F8, 0, Target::Host, 0},
    {"toggle_hud", "TOGGLE HUD", 0, 0, Target::Host, 0},
    {"first_person", "FIRST PERSON", 'B', 0, Target::Host, 0},
    {"noclip", "NOCLIP KEY", VK_F1, 0, Target::Host, 0},
    {"debug_console", "DEBUG CONSOLE", 0, 0, Target::Host, 0},
};

// keys that press the same control in the game's menus, whatever is bound to them
struct Fixed {
    uint8_t vk;
    uint16_t button;
};
// in menus A and B come only from these keys, so a bind such as R does not confirm
constexpr uint16_t kMenuButtons = input::kA | input::kB;
constexpr Fixed kFixed[] = {
    {VK_UP, input::kDpadUp}, {VK_DOWN, input::kDpadDown}, {VK_LEFT, input::kDpadLeft},
    {VK_RIGHT, input::kDpadRight}, {VK_RETURN, input::kA}, {VK_BACK, input::kB},
};

struct Name {
    uint8_t vk;
    const char* name;
};

// F10, the panel, is no bind
constexpr Name kNames[] = {
    {VK_LBUTTON, "LMB"}, {VK_RBUTTON, "RMB"}, {VK_MBUTTON, "MMB"}, {VK_XBUTTON1, "Mouse4"}, {VK_XBUTTON2, "Mouse5"},
    {VK_SPACE, "Space"}, {VK_RETURN, "Enter"}, {VK_ESCAPE, "Escape"}, {VK_BACK, "Backspace"}, {VK_TAB, "Tab"},
    {VK_SHIFT, "Shift"}, {VK_CONTROL, "Ctrl"}, {VK_MENU, "Alt"}, {VK_CAPITAL, "CapsLock"},
    {VK_UP, "Up"}, {VK_DOWN, "Down"}, {VK_LEFT, "Left"}, {VK_RIGHT, "Right"},
    {VK_INSERT, "Insert"}, {VK_DELETE, "Delete"}, {VK_HOME, "Home"}, {VK_END, "End"},
    {VK_PRIOR, "PageUp"}, {VK_NEXT, "PageDown"},
    {'A', "A"}, {'B', "B"}, {'C', "C"}, {'D', "D"}, {'E', "E"}, {'F', "F"}, {'G', "G"}, {'H', "H"}, {'I', "I"},
    {'J', "J"}, {'K', "K"}, {'L', "L"}, {'M', "M"}, {'N', "N"}, {'O', "O"}, {'P', "P"}, {'Q', "Q"}, {'R', "R"},
    {'S', "S"}, {'T', "T"}, {'U', "U"}, {'V', "V"}, {'W', "W"}, {'X', "X"}, {'Y', "Y"}, {'Z', "Z"},
    {'0', "0"}, {'1', "1"}, {'2', "2"}, {'3', "3"}, {'4', "4"}, {'5', "5"}, {'6', "6"}, {'7', "7"}, {'8', "8"},
    {'9', "9"},
    {VK_F1, "F1"}, {VK_F2, "F2"}, {VK_F3, "F3"}, {VK_F4, "F4"}, {VK_F5, "F5"}, {VK_F6, "F6"}, {VK_F7, "F7"},
    {VK_F8, "F8"}, {VK_F9, "F9"}, {VK_F11, "F11"}, {VK_F12, "F12"},
    {VK_NUMPAD0, "Numpad0"}, {VK_NUMPAD1, "Numpad1"}, {VK_NUMPAD2, "Numpad2"}, {VK_NUMPAD3, "Numpad3"},
    {VK_NUMPAD4, "Numpad4"}, {VK_NUMPAD5, "Numpad5"}, {VK_NUMPAD6, "Numpad6"}, {VK_NUMPAD7, "Numpad7"},
    {VK_NUMPAD8, "Numpad8"}, {VK_NUMPAD9, "Numpad9"}, {VK_ADD, "NumpadPlus"}, {VK_SUBTRACT, "NumpadMinus"},
    {VK_MULTIPLY, "NumpadStar"}, {VK_DIVIDE, "NumpadSlash"}, {VK_DECIMAL, "NumpadPeriod"},
    {VK_OEM_3, "Backtick"}, {VK_OEM_MINUS, "Minus"}, {VK_OEM_PLUS, "Equals"}, {VK_OEM_4, "LBracket"},
    {VK_OEM_6, "RBracket"}, {VK_OEM_5, "Backslash"}, {VK_OEM_1, "Semicolon"}, {VK_OEM_7, "Quote"},
    {VK_OEM_COMMA, "Comma"}, {VK_OEM_PERIOD, "Period"}, {VK_OEM_2, "Slash"},
    {kWheelUp, "WheelUp"}, {kWheelDown, "WheelDown"},
};

// the US layout's keys that other layouts print differently, by scan code
struct Position {
    uint8_t vk;
    uint8_t scan;
};
constexpr Position kPositions[] = {
    {'1', 0x02}, {'2', 0x03}, {'3', 0x04}, {'4', 0x05}, {'5', 0x06}, {'6', 0x07}, {'7', 0x08}, {'8', 0x09},
    {'9', 0x0A}, {'0', 0x0B}, {VK_OEM_MINUS, 0x0C}, {VK_OEM_PLUS, 0x0D},
    {'Q', 0x10}, {'W', 0x11}, {'E', 0x12}, {'R', 0x13}, {'T', 0x14}, {'Y', 0x15}, {'U', 0x16}, {'I', 0x17},
    {'O', 0x18}, {'P', 0x19}, {VK_OEM_4, 0x1A}, {VK_OEM_6, 0x1B},
    {'A', 0x1E}, {'S', 0x1F}, {'D', 0x20}, {'F', 0x21}, {'G', 0x22}, {'H', 0x23}, {'J', 0x24}, {'K', 0x25},
    {'L', 0x26}, {VK_OEM_1, 0x27}, {VK_OEM_7, 0x28}, {VK_OEM_3, 0x29}, {VK_OEM_5, 0x2B},
    {'Z', 0x2C}, {'X', 0x2D}, {'C', 0x2E}, {'V', 0x2F}, {'B', 0x30}, {'N', 0x31}, {'M', 0x32},
    {VK_OEM_COMMA, 0x33}, {VK_OEM_PERIOD, 0x34}, {VK_OEM_2, 0x35},
};

// the layout the player types with, per window thread
HKL Layout() { return GetKeyboardLayout(GetWindowThreadProcessId(static_cast<HWND>(app::Window()), nullptr)); }

// the key the player's layout has where the US layout has vk; the table is made again when the layout changes,
// which is looked at every 250 ms, as each poll reads every bind
UINT LiveKey(uint8_t vk) {
    constexpr uint64_t kLayoutCheckMs = 250;
    thread_local HKL layout = nullptr;
    thread_local uint64_t checked = 0;
    thread_local std::array<uint8_t, 256> live{};
    uint64_t now = GetTickCount64();
    if (!checked || now - checked >= kLayoutCheckMs) {
        checked = now;
        HKL current = Layout();
        if (current != layout || !layout) {
            layout = current;
            for (int k = 0; k < 256; k++) live[k] = uint8_t(k);
            std::bitset<256> mapped;
            for (const Position& p : kPositions) {
                if (mapped[p.vk]) continue;
                mapped[p.vk] = true;
                UINT key = MapVirtualKeyExW(p.scan, MAPVK_VSC_TO_VK_EX, layout);
                if (key && key < 256) live[p.vk] = uint8_t(key);
            }
        }
    }
    return live[vk];
}

std::mutex g_bind_lock;
uint8_t g_binds[kActionCount][2];

uint8_t ParseName(std::string_view name) {
    for (const Name& n : kNames)
        if (name == n.name) return n.vk;
    return 0;
}

constexpr double kWalkSpeed = 0.4;  // of a full stick
constexpr int kTapPolls = 2;  // a wheel notch holds its key this many polls, then releases it as long

std::atomic<uint8_t> g_wheel_held{0};  // the wheel key a notch holds down now
std::atomic<bool> g_kbm{false};
std::atomic<bool> g_pad_held{false};  // a controller button, trigger or stick is held now
std::atomic<bool> g_hud_hidden{false};
std::atomic<bool> g_console_toggle{false};
std::atomic<int> g_weapon_steps{0};
std::atomic<int> g_weapon_pick{-1};
std::atomic<int> g_item_pick{-1};

constexpr uint8_t kPadTrigger = 0x20;  // a trigger past this, or a stick past kPadStick, is the controller in use
constexpr int kPadStick = 16000;

bool Down(uint8_t vk) {
    if (vk == kWheelUp || vk == kWheelDown) return g_wheel_held == vk;
    return vk && (GetAsyncKeyState(int(LiveKey(vk))) & 0x8000);
}

// guest thread: keys held as play and the menus swap press nothing until they come up, so the key that paused does
// not back straight out
std::bitset<256> g_stale;
std::bitset<256> g_held_through;  // down since play gave way, which play takes back as still held (W walks on)

bool Live(uint8_t vk) {
    bool down = Down(vk);
    if (!down) g_stale[vk] = false;
    return down && !g_stale[vk];
}

bool IsMouse(uint8_t vk) {
    return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2 ||
           vk == kWheelUp || vk == kWheelDown;
}

bool IsMenuKey(uint8_t vk) {
    for (const Fixed& f : kFixed)
        if (f.vk == vk) return true;
    return vk == kTabLeft || vk == kTabRight;
}

bool IsPauseKey(uint8_t vk) { return vk && (vk == Key(kPause, 0) || vk == Key(kPause, 1)); }

void UpdateStale(bool play) {
    static bool was_play = false;
    if (play == was_play) {
        for (int vk = 0; !play && vk < 256; vk++) {
            if (g_held_through[vk] && !Down(uint8_t(vk))) g_held_through[vk] = false;
        }
        return;
    }
    was_play = play;
    g_stale.set();
    if (play) {
        g_stale &= ~g_held_through;
        return;
    }
    g_held_through.reset();
    for (int vk = 1; vk < 256; vk++) {
        uint8_t key = uint8_t(vk);
        g_held_through[vk] = Down(key) && !IsMenuKey(key) && !IsPauseKey(key);
    }
}

// in menus the mouse buttons and the menus' own keys press no binds
bool BindDown(uint8_t vk, bool play) { return Live(vk) && (play || (!IsMouse(vk) && !IsMenuKey(vk))); }

bool Held(int action, bool play) { return BindDown(Key(action, 0), play) || BindDown(Key(action, 1), play); }

// a film skips on A; these keys skip it as they come up, so the key that skips presses nothing after it
constexpr uint8_t kSkipKeys[] = {VK_SHIFT, VK_RETURN, VK_SPACE, VK_ESCAPE, VK_LBUTTON};

// guest thread: A held for kTapPolls once a skip key comes up while a film plays, never past the film's end
bool UpdateMovieSkip() {
    static uint8_t was_down = 0;
    static int polls = 0;
    uint8_t down = 0;
    for (size_t i = 0; i < std::size(kSkipKeys); i++) down |= uint8_t(Down(kSkipKeys[i])) << i;
    bool playing = MoviePlaying();
    if (!playing) polls = 0;
    else if (was_down & ~down) polls = kTapPolls;
    was_down = down;
    if (!polls) return false;
    polls--;
    return true;
}

constexpr uint64_t kContinueFreshMs = 250;  // a continue press older than this is no longer waiting
std::atomic<uint64_t> g_continue_ms{0};

// a help box took the continue: its keys press nothing more until released, as the game is back in play under them
std::atomic<bool> g_continue_taken{false};

// guest thread: a press of Enter or the pause key, for a help box or cutscene to take
void UpdateContinue() {
    if (g_continue_taken.exchange(false)) {
        g_stale[VK_RETURN] = true;
        g_stale[Key(kPause, 0)] = true;
        g_stale[Key(kPause, 1)] = true;
    }
    static bool was_down = false;
    bool down = Down(VK_RETURN) || Down(Key(kPause, 0)) || Down(Key(kPause, 1));
    if (down && !was_down) g_continue_ms = NowMs();
    was_down = down;
}

// guest thread: each press of TOGGLE HUD flips the HUD
void UpdateHud() {
    static bool was_held = false;
    bool held = Held(kToggleHud, true);
    if (held && !was_held) g_hud_hidden = !g_hud_hidden;
    was_held = held;
}

// guest thread: each press of DEBUG CONSOLE, read past the stale keys the open console leaves
void UpdateConsole() {
    static bool was_down = false;
    bool down = Down(Key(kDebugConsole, 0)) || Down(Key(kDebugConsole, 1));
    if (down && !was_down) g_console_toggle = true;
    was_down = down;
}

bool ConsoleOpen() { return kernel::R8(SYM_ConsoleOpen) != 0; }

// guest thread: each press of NEXT WEAPON or PREVIOUS WEAPON in play
void UpdateWeaponSteps(bool play) {
    static bool was_next = false;
    static bool was_previous = false;
    bool next = play && Held(kNextWeapon, true);
    bool previous = play && Held(kPreviousWeapon, true);
    if (next && !was_next) g_weapon_steps++;
    if (previous && !was_previous) g_weapon_steps--;
    was_next = next;
    was_previous = previous;
}

// guest thread: each press of a WEAPON SLOT in play
void UpdateWeaponPick(bool play) {
    static std::bitset<8> was_held;
    for (int i = 0; i < 8; i++) {
        bool held = play && Held(kWeaponSlot1 + i, true);
        if (held && !was_held[i]) g_weapon_pick = i;
        was_held[i] = held;
    }
}

// guest thread: each press of an ITEM bind in play
void UpdateItemPick(bool play) {
    static std::bitset<4> was_held;
    for (int i = 0; i < 4; i++) {
        bool held = play && Held(kItemUp + i, true);
        if (held && !was_held[i]) g_item_pick = i;
        was_held[i] = held;
    }
}

// guest thread: each wheel notch taps its wheel key
void UpdateWheel() {
    static int queued = 0;
    static int polls = 0;
    static uint8_t vk = 0;
    queued += TakeWheel();
    if (polls == 0 && queued != 0) {
        vk = queued > 0 ? kWheelUp : kWheelDown;
        queued += queued > 0 ? -1 : 1;
        polls = kTapPolls * 2;
    }
    g_wheel_held = polls > kTapPolls ? vk : 0;
    if (polls) polls--;
}

}  // namespace

const char* Label(int action) { return kActions[action].label; }

bool MoviePlaying() {
    // a menu's background loop is no film
    constexpr uint32_t kMenuBackground = 1;
    return kernel::R32(SYM_MovieHandle) != 0 && kernel::R32(SYM_MovieMode) != kMenuBackground;
}

bool ActionHeld(int action) { return Held(action, true); }

uint8_t Key(int action, int slot) {
    std::lock_guard lock(g_bind_lock);
    return g_binds[action][slot];
}

void Bind(int action, uint8_t vk, int slot) {
    std::lock_guard lock(g_bind_lock);
    g_binds[action][slot] = vk;
}

void ResetBinds() {
    std::lock_guard lock(g_bind_lock);
    for (int i = 0; i < kActionCount; i++) {
        g_binds[i][0] = kActions[i].first;
        g_binds[i][1] = kActions[i].second;
    }
}

// the defaults stand until a settings file holds binds
const bool g_defaults = (ResetBinds(), true);

std::string KeyName(uint8_t vk) {
    for (const Name& n : kNames)
        if (vk && n.vk == vk) return n.name;
    return {};
}

std::string KeyLabel(uint8_t vk) {
    UINT live = LiveKey(vk);
    if (live == vk) return KeyName(vk);
    if ((live >= 'A' && live <= 'Z') || (live >= '0' && live <= '9')) return std::string(1, char(live));
    // the top bit flags a dead key
    UINT c = MapVirtualKeyExW(live, MAPVK_VK_TO_CHAR, Layout()) & 0x7FFF;
    if (c > ' ' && c < 0x7F) return std::string(1, char(c));
    return KeyName(vk);
}

uint8_t PressedKey() {
    for (const Name& n : kNames)
        if (Down(n.vk)) return n.vk;
    return 0;
}

namespace {

// a new button press, a pulled trigger or a pushed stick; a drifting stick stays under the threshold
bool PadUsed(const input::Pad& pad) {
    static uint16_t last_buttons = 0;
    uint16_t pressed = pad.buttons & ~last_buttons;
    last_buttons = pad.buttons;
    bool triggers = pad.left_trigger > kPadTrigger || pad.right_trigger > kPadTrigger;
    bool sticks = std::abs(pad.lx) > kPadStick || std::abs(pad.ly) > kPadStick || std::abs(pad.rx) > kPadStick ||
                  std::abs(pad.ry) > kPadStick;
    g_pad_held = pad.buttons || triggers || sticks;
    return pressed || triggers || sticks;
}

bool KeysUsed(const input::Pad& before, const input::Pad& after) {
    return after.buttons != before.buttons || after.left_trigger != before.left_trigger ||
           after.right_trigger != before.right_trigger || after.lx != before.lx || after.ly != before.ly;
}

void PressKeys(input::Pad& pad) {
    if (GetForegroundWindow() != static_cast<HWND>(app::Window())) return;
    pad.connected = true;
    UpdateWheel();
    UpdateConsole();
    // the open console takes the keyboard; keys held as it closes press nothing until released
    if (ConsoleOpen()) {
        g_stale.set();
        return;
    }
    UpdateHud();
    UpdateContinue();
    // a film takes only its skip
    bool skip = UpdateMovieSkip();
    if (MoviePlaying()) {
        if (skip) pad.buttons |= input::kA;
        return;
    }
    bool play = InPlay();
    UpdateStale(play);
    UpdateWeaponSteps(play);
    UpdateWeaponPick(play);
    UpdateItemPick(play);
    int x = 0;
    int y = 0;
    bool walk = false;
    // menus and films take the on foot keys
    bool vehicle = play && !OnFoot();
    int first = vehicle ? kFirstVehicleAction : 0;
    int last = vehicle ? kFirstGeneralAction : kFirstVehicleAction;
    // the left and right move keys step a tab bar; customize views and the map keep them for sliders and panning
    bool move_tabs = !play && TabsShown() && !CustomizeShown() && !MapShown();
    for (int i = first; i < last; i++) {
        if (!Held(i, play)) continue;
        // in menus the pause key backs out, as B does
        bool back = !play && i == kPause;
        if (!play && !back && (kActions[i].button & kMenuButtons)) continue;
        switch (kActions[i].target) {
            case Target::Button: pad.buttons |= back ? input::kB : kActions[i].button; break;
            case Target::LeftTrigger: pad.left_trigger = 255; break;
            case Target::RightTrigger: pad.right_trigger = 255; break;
            case Target::MoveUp: y++; break;
            case Target::MoveDown: y--; break;
            case Target::MoveLeft:
                if (move_tabs) pad.left_trigger = 255;
                else x--;
                break;
            case Target::MoveRight:
                if (move_tabs) pad.right_trigger = 255;
                else x++;
                break;
            case Target::Walk: walk = true; break;
            case Target::Host: break;
        }
    }
    for (const Fixed& f : kFixed)
        if (!play && Live(f.vk)) pad.buttons |= f.button;
    // the open radial picks an item by its d-pad direction
    if (RadialShown()) {
        constexpr uint16_t kItemPads[] = {input::kDpadUp, input::kDpadRight, input::kDpadDown, input::kDpadLeft};
        for (int i = 0; i < 4; i++) {
            if (Held(kItemUp + i, true)) pad.buttons |= kItemPads[i];
        }
    }
    // a customize view turns and the map zooms on the right button instead
    if (!play && !CustomizeShown() && !MapShown() && Live(VK_RBUTTON)) pad.buttons |= input::kB;
    // the menus' tabs, whose triggers are mouse buttons by default
    if (!play && Live(kTabLeft)) pad.left_trigger = 255;
    if (!play && Live(kTabRight)) pad.right_trigger = 255;
    // in menus the wheel steps the selection
    if (!play && Live(kWheelUp)) pad.buttons |= input::kDpadUp;
    if (!play && Live(kWheelDown)) pad.buttons |= input::kDpadDown;
    if (!x && !y) return;
    // in play a diagonal stays on the stick's circle; menus press each axis fully, as the map pans each by its cube
    double length = play ? std::hypot(double(x), double(y)) : 1.0;
    double scale = (walk ? kWalkSpeed : 1.0) * 32767.0 / length;
    pad.lx = int16_t(std::lround(x * scale));
    pad.ly = int16_t(std::lround(y * scale));
}

}  // namespace

void Merge(input::Pad& pad) {
    input::Pad before = pad;
    PressKeys(pad);
    if (PadUsed(before)) g_kbm = false;
    else if (KeysUsed(before, pad)) g_kbm = true;
    // a motor left running when the keyboard took over, which the game may not set again
    static bool was_kbm = false;
    if (g_kbm && !was_kbm) input::Rumble(input::KeyboardPort(), 0, 0);
    was_kbm = g_kbm;
}

std::string ControlKeys(Control control, uint16_t button) {
    // a customize view turns and the map zooms on a right drag, play looks with the mouse
    if (control == Control::RightStick) return CustomizeShown() || MapShown() ? "RMB" : "MOUSE";
    bool vehicle = InPlay() && !OnFoot();
    int first = vehicle ? kFirstVehicleAction : 0;
    int last = vehicle ? kFirstGeneralAction : kFirstVehicleAction;
    std::string keys;
    for (int i = first; i < last; i++) {
        Target t = kActions[i].target;
        bool move = t == Target::MoveUp || t == Target::MoveDown || t == Target::MoveLeft || t == Target::MoveRight;
        bool match = (control == Control::LeftStick && move) ||
                     (control == Control::LeftTrigger && t == Target::LeftTrigger) ||
                     (control == Control::RightTrigger && t == Target::RightTrigger) ||
                     (control == Control::Button && t == Target::Button && kActions[i].button == button);
        if (!match || !Key(i, 0)) continue;
        std::string name = KeyLabel(Key(i, 0));
        if (control != Control::LeftStick) return name;
        keys += keys.empty() ? name : "/" + name;
    }
    return keys;
}

// a keyboard no player has never counts, however the mouse moves
bool KbmActive() { return g_kbm && input::KeyboardPort() >= 0; }

bool TakeContinue() {
    uint64_t at = g_continue_ms.exchange(0);
    bool taken = at && NowMs() - at < kContinueFreshMs;
    if (taken) g_continue_taken = true;
    return taken;
}

bool HudHidden() { return g_hud_hidden; }

bool TakeConsoleToggle() { return g_console_toggle.exchange(false); }

int TakeWeaponSteps() { return g_weapon_steps.exchange(0); }

int TakeWeaponPick() { return g_weapon_pick.exchange(-1); }

int TakeItemPick() { return g_item_pick.exchange(-1); }

bool ItemHeld() {
    for (int i = kItemUp; i <= kItemLeft; i++) {
        if (Down(Key(i, 0)) || Down(Key(i, 1))) return true;
    }
    return false;
}

// a mouse nudged while the controller holds something does not take over: a held button would change its action
void NoteKbm() {
    if (!g_pad_held) g_kbm = true;
}

void Load(const void* table) {
    ResetBinds();
    const toml::table* binds = (*static_cast<const toml::table*>(table))["keys"].as_table();
    if (!binds) return;
    for (int i = 0; i < kActionCount; i++) {
        std::optional<std::string> v = (*binds)[kActions[i].key].value<std::string>();
        if (!v) continue;
        size_t comma = v->find(',');
        Bind(i, ParseName(std::string_view(*v).substr(0, comma)), 0);
        Bind(i, comma == std::string::npos ? 0 : ParseName(std::string_view(*v).substr(comma + 1)), 1);
    }
}

void Save(void* table) {
    toml::table binds;
    for (int i = 0; i < kActionCount; i++) {
        std::string v = KeyName(Key(i, 0));
        if (Key(i, 1)) v += "," + KeyName(Key(i, 1));
        binds.insert(kActions[i].key, v);
    }
    static_cast<toml::table*>(table)->insert_or_assign("keys", std::move(binds));
}

}  // namespace sr::keys


namespace {

// the actions a menu's list and tabs poll, up, down, LT and RT; the character creator polls them without pausing
constexpr uint32_t kMenuActions[] = {0x29, 0x2A, 0x40, 0x41};
// a help box's continue and a cutscene's skip (82169BC0): the script waits on it with the player's controls off
constexpr uint32_t kContinue = 0x42;

// the help box manager's START actions (82223610); START's pause action 0x24 is left alone, shops poll it
bool HelpBoxContinue(uint32_t action) { return action == 0x50 || action == 0x35; }

// the mission complete screen reads START as A and B as quit, where the pause key presses B
thread_local bool g_own_buttons = false;

void NoteAction(uint32_t action) {
    for (uint32_t a : kMenuActions)
        if (a == action) sr::NoteMenuShown();
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Input_Pressed));
PPC_EXTERN_FUNC(GUEST_ORIG(Input_Held));
PPC_EXTERN_FUNC(GUEST_ORIG(Input_JustPressed));
PPC_EXTERN_FUNC(GUEST_ORIG(MissionComplete_Update));

// on the keyboard Enter and the pause key also continue, as the help boxes print the pause key for START
PPC_FUNC(GUEST(Input_Pressed)) {
    uint32_t action = uint32_t(ctx.r[3]);
    NoteAction(action);
    GUEST_ORIG(Input_Pressed)(ctx, base);
    if (action == kContinue && !(ctx.r[3] & 0xFF) && sr::keys::KbmActive() && sr::keys::TakeContinue()) ctx.r[3] = 1;
}

PPC_FUNC(GUEST(Input_Held)) {
    NoteAction(uint32_t(ctx.r[3]));
    GUEST_ORIG(Input_Held)(ctx, base);
}

// a help box waits for START (actions 0x50 and 0x35) with the game paused, where Escape presses B
PPC_FUNC(GUEST(Input_JustPressed)) {
    uint32_t action = uint32_t(ctx.r[3]);
    GUEST_ORIG(Input_JustPressed)(ctx, base);
    bool take = !(ctx.r[3] & 0xFF) && HelpBoxContinue(action) && sr::keys::KbmActive() && !g_own_buttons;
    if (take && sr::keys::TakeContinue()) ctx.r[3] = 1;
}

PPC_FUNC(GUEST(MissionComplete_Update)) {
    g_own_buttons = true;
    GUEST_ORIG(MissionComplete_Update)(ctx, base);
    g_own_buttons = false;
}
