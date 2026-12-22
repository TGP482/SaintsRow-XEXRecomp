#include "common/pad_binds.h"

#include <array>
#include <atomic>
#include <iterator>
#include <optional>
#include <string_view>

#include <toml++/toml.hpp>

#include "core/input.h"

namespace sr::pad {

namespace {

constexpr const char* kButtonNames[kButtonCount] = {
    "A", "B", "X", "Y", "LB", "RB", "LT", "RT", "D-PAD RIGHT", "D-PAD UP", "D-PAD LEFT", "D-PAD DOWN",
    "START", "BACK", "LS", "RS",
};

// Scheme A's actions (8203A998 on foot, 8203AAD8 in a vehicle), named as the keyboard binds name them
constexpr Action kActions[] = {
    {"sprint", "SPRINT", kOnFoot, kRb, 9, -1},
    {"jump", "JUMP", kOnFoot, kX, 7, -1},
    {"crouch", "CROUCH", kOnFoot, kLs, 14, -1},
    {"fire", "FIRE / RIGHT PUNCH", kOnFoot, kRt, 4, -1},
    {"left_punch", "LEFT PUNCH / LIGHT TOSS", kOnFoot, kLt, 5, -1},
    {"kick", "KICK", kOnFoot, kLb, 6, -1},
    {"reload", "RELOAD / PICK UP WEAPON", kOnFoot, kA, 2, -1},
    {"weapon_select", "WEAPON SELECT", kOnFoot, kB, 0, -1},
    {"action", "ENTER VEHICLE / ACTION", kOnFoot, kY, -1, -1},
    {"zoom", "FINE AIM", kOnFoot, kRs, 3, -1},
    {"homies", "RECRUIT / DISMISS HOMIES", kOnFoot, kUp, 11, -1},
    {"cancel_activity", "CANCEL ACTIVITY", kOnFoot, kDown, 10, -1},
    {"previous_song", "PREVIOUS SONG", kOnFoot, kLeft, 12, -1},
    {"next_song", "NEXT SONG", kOnFoot, kRight, 13, -1},
    {"vehicle_accelerate", "ACCELERATE", kVehicle, kA, 17, -1},
    {"vehicle_reverse", "BRAKE / REVERSE", kVehicle, kX, 18, -1},
    {"vehicle_handbrake", "HANDBRAKE", kVehicle, kLt, 19, -1},
    {"vehicle_fire", "FIRE", kVehicle, kRt, 23, -1},
    {"vehicle_weapon_select", "WEAPON SELECT", kVehicle, kB, 15, -1},
    {"vehicle_exit", "EXIT VEHICLE", kVehicle, kY, -1, -1},
    {"vehicle_look_left", "LOOK LEFT", kVehicle, kLb, 26, -1},
    {"vehicle_look_right", "LOOK RIGHT", kVehicle, kRb, 27, -1},
    {"vehicle_horn", "HORN / HYDRAULICS", kVehicle, kLs, 22, 30},
    {"vehicle_nitrous", "NITROUS / HYDRAULIC JUMP", kVehicle, kRs, 24, 31},
    {"vehicle_homies", "RECRUIT / DISMISS HOMIES", kVehicle, kUp, 16, -1},
    {"vehicle_previous_station", "PREVIOUS STATION", kVehicle, kLeft, 21, -1},
    {"vehicle_next_station", "NEXT STATION", kVehicle, kRight, 20, -1},
};
constexpr int kCount = int(std::size(kActions));

std::array<std::atomic<int>, kCount> g_binds{};
std::atomic<uint32_t> g_version{0};

constexpr uint8_t kTriggerDown = 0x80;

// the pad's mask per button number, 0 for the triggers
constexpr uint16_t kMasks[kButtonCount] = {
    input::kA, input::kB, input::kX, input::kY, input::kLeftShoulder, input::kRightShoulder, 0, 0,
    input::kDpadRight, input::kDpadUp, input::kDpadLeft, input::kDpadDown, input::kStart, input::kBack,
    input::kLeftThumb, input::kRightThumb,
};

int ButtonNamed(std::string_view name) {
    for (int b = 0; b < kButtonCount; b++) {
        if (name == kButtonNames[b]) return b;
    }
    return -1;
}

// a hand edited file may leave a group without one button each: that group goes back to Scheme A
void SettleGroup(Group group) {
    std::array<bool, kButtonCount> taken{};
    bool valid = true;
    for (int i = 0; i < kCount; i++) {
        if (kActions[i].group != group) continue;
        int b = g_binds[i];
        valid = valid && Bindable(b) && !taken[size_t(b)];
        if (Bindable(b)) taken[size_t(b)] = true;
    }
    if (valid) return;
    for (int i = 0; i < kCount; i++) {
        if (kActions[i].group == group) g_binds[i] = kActions[i].stock;
    }
}

}  // namespace

int ActionCount() { return kCount; }

const Action& ActionAt(int action) { return kActions[action]; }

int Bound(int action) { return g_binds[action]; }

std::string ButtonName(int button) { return button >= 0 && button < kButtonCount ? kButtonNames[button] : ""; }

bool Bindable(int button) { return button >= 0 && button < kButtonCount && button != kStart && button != kBack; }

bool Held(const input::Pad& pad, int button) {
    if (button == kLt) return pad.left_trigger > kTriggerDown;
    if (button == kRt) return pad.right_trigger > kTriggerDown;
    return pad.buttons & kMasks[button];
}

void Press(input::Pad& pad, int button, bool down) {
    uint8_t trigger = down ? 255 : 0;
    if (button == kLt) pad.left_trigger = trigger;
    else if (button == kRt) pad.right_trigger = trigger;
    else if (down) pad.buttons |= kMasks[button];
    else pad.buttons &= uint16_t(~kMasks[button]);
}

void Bind(int action, int button) {
    if (action < 0 || action >= kCount || !Bindable(button)) return;
    int old = g_binds[action];
    for (int i = 0; i < kCount; i++) {
        if (kActions[i].group == kActions[action].group && g_binds[i] == button) g_binds[i] = old;
    }
    g_binds[action] = button;
    g_version++;
}

void ResetBinds() {
    for (int i = 0; i < kCount; i++) g_binds[i] = kActions[i].stock;
    g_version++;
}

// the defaults stand until a settings file holds binds
const bool g_defaults = (ResetBinds(), true);

uint32_t Version() { return g_version; }

int HeldButton() {
    input::Pad pad = input::HeldOnAnyControllerPad();
    for (int b = 0; b < kButtonCount; b++) {
        if (Held(pad, b)) return b;
    }
    return -1;
}

void Load(const void* table) {
    ResetBinds();
    const toml::table* binds = (*static_cast<const toml::table*>(table))["pad_binds"].as_table();
    if (!binds) return;
    for (int i = 0; i < kCount; i++) {
        std::optional<std::string> v = (*binds)[kActions[i].key].value<std::string>();
        if (v) g_binds[i] = ButtonNamed(*v);
    }
    SettleGroup(kOnFoot);
    SettleGroup(kVehicle);
    g_version++;
}

void Save(void* table) {
    toml::table binds;
    for (int i = 0; i < kCount; i++) binds.insert(kActions[i].key, ButtonName(g_binds[i]));
    static_cast<toml::table*>(table)->insert_or_assign("pad_binds", std::move(binds));
}

}  // namespace sr::pad
