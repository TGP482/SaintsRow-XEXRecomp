// keyboard and mouse binds: a key and an alternate per action, pressing the pad's controls; a bind names the US
// layout key at a position, so it stays where it is on any layout
#pragma once
#include <cstdint>
#include <string>

namespace input {
struct Pad;
}

namespace sr::keys {

// the console layout on foot, then in a vehicle, then the port's own, in panel order
enum Action : int {
    kMoveForward, kMoveBack, kMoveLeft, kMoveRight, kWalk, kSprint, kJump, kCrouch, kFire, kLeftPunch, kKick, kReload,
    kAction, kWeaponSelect, kFineAim, kHomies, kCancelActivity, kPreviousSong, kNextSong, kMap, kPause,
    kAccelerate, kReverse, kSteerLeft, kSteerRight, kHandbrake, kVehicleFire, kExitVehicle, kVehicleWeaponSelect,
    kLookLeft, kLookRight, kLookBehind, kHorn, kNitrous, kVehicleHomies, kVehicleCancelActivity, kPreviousStation,
    kNextStation, kVehicleMap, kVehiclePause, kNextWeapon, kPreviousWeapon, kWeaponSlot1, kWeaponSlot2, kWeaponSlot3,
    kWeaponSlot4, kWeaponSlot5, kWeaponSlot6, kWeaponSlot7, kWeaponSlot8, kItemUp, kItemRight, kItemDown, kItemLeft,
    kToggleHud, kFirstPerson, kNoclip, kDebugConsole,
    kActionCount
};
constexpr int kFirstVehicleAction = kAccelerate;
constexpr int kFirstGeneralAction = kNextWeapon;

// Ctrl and Shift cycle the menus' tabs, as LT and RT (VK_CONTROL, VK_SHIFT)
constexpr uint8_t kTabLeft = 0x11;
constexpr uint8_t kTabRight = 0x10;

// the wheel's notches as keys, on virtual key codes Windows leaves unassigned
constexpr uint8_t kWheelUp = 0x0E;
constexpr uint8_t kWheelDown = 0x0F;

uint64_t NowMs();

const char* Label(int action);
uint8_t Key(int action, int slot);  // 0 for none
void Bind(int action, uint8_t vk, int slot);  // 0 clears
void ResetBinds();
std::string KeyName(uint8_t vk);   // as the settings file names it, "" for none
std::string KeyLabel(uint8_t vk);  // as the player's layout prints it
uint8_t PressedKey();  // a bindable key or mouse button held now, 0 for none

// the pad controls a prompt names
enum class Control : uint8_t { Button, LeftTrigger, RightTrigger, LeftStick, RightStick };

// the key or keys that press a control now, as prompts print them: on foot or in a vehicle as the player is;
// "" when nothing is bound to it
std::string ControlKeys(Control control, uint16_t button);

// the held keys onto the keyboard port's pad, while the game window has the keyboard
void Merge(input::Pad& pad);

// in play, the action's key or its alternate held
bool ActionHeld(int action);

// a film plays, a menu's background loop aside; any thread
bool MoviePlaying();

// TOGGLE HUD has hidden the HUD; any thread
bool HudHidden();

// DEBUG CONSOLE went down since the last call; any thread
bool TakeConsoleToggle();

// NEXT WEAPON presses less PREVIOUS WEAPON presses in play since the last call; any thread
int TakeWeaponSteps();

// the radial slot, 0 to 7, of the last WEAPON SLOT pressed in play since the last call, -1 for none; any thread
int TakeWeaponPick();

// the radial's item slot, 0 up then clockwise, of the last ITEM bind pressed in play since the last call, -1 for none
int TakeItemPick();

// an ITEM / ACTION key is held; any thread
bool ItemHeld();

// the keyboard or mouse was used after the keyboard port's controller; any thread
bool KbmActive();
void NoteKbm();

// Enter or the pause key went down in the last 250 ms and nothing took it yet; takes it
bool TakeContinue();

void Load(const void* table);
void Save(void* table);

}  // namespace sr::keys
