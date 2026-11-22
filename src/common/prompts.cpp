// PC prompts: a "<btn name>" tag in the game's text draws a pad icon. On keyboard and mouse the tag hands its text
// loop a copy of the rest of the string starting with the bound key, "Press (G) to recruit", so every draw, measure
// and wrap of it follows the device live. A tag with nothing bound keeps its icon.
#include <atomic>
#include <cctype>
#include <string>
#include <string_view>

#include "common/keys.h"
#include "core/input.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;
namespace K = sr::keys;

namespace {

// the tags' button names in the order the control schemes number them (827B0398)
constexpr std::string_view kButtonNames[] = {"a",     "b",  "x",    "y",     "lbump", "rbump",  "ltrig",  "rtrig",
                                             "right", "up", "left", "down", "start", "back",  "lthumb", "rthumb"};
constexpr uint16_t kButtonBits[] = {input::kA,         input::kB,           input::kX,
                                     input::kY,         input::kLeftShoulder, input::kRightShoulder,
                                     0,                 0,                    input::kDpadRight,
                                     input::kDpadUp,    input::kDpadLeft,     input::kDpadDown,
                                     input::kStart,     input::kBack,         input::kLeftThumb,
                                     input::kRightThumb};
constexpr int kLeftTrigger = 6;
constexpr int kRightTrigger = 7;
constexpr int kButtons = 16;

// the control scheme: per action {u32 button, u32 second button, u32 input, char* name}, 81 of them (8251CF78)
constexpr uint32_t kSchemeEntry = 0x10;
constexpr uint32_t kSchemeName = 0x0C;
constexpr int kSchemeActions = 0x51;

constexpr char16_t kTag[] = u"<btn ";
constexpr uint32_t kTagChars = 5;
constexpr uint32_t kMaxName = 64;

// copies of the text after a tag, round robin: a string holds a few tags and every thread draws text
constexpr uint32_t kCopies = 32;
constexpr uint32_t kCopyChars = 2048;
uint32_t g_copies = 0;
std::atomic<uint32_t> g_next{0};

std::string GuestString(uint32_t va) {
    std::string s;
    for (char c; va && s.size() < kMaxName && (c = char(R8(va))); va++) s += c;
    return s;
}

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// the pad button an action or button name stands for, -1 for neither
int ButtonOf(const std::string& name) {
    for (int i = 0; i < kSchemeActions; i++) {
        uint32_t entry = SYM_ControlScheme + uint32_t(i) * kSchemeEntry;
        if (GuestString(R32(entry + kSchemeName)) != name) continue;
        uint32_t button = R32(entry);
        return button < kButtons ? int(button) : -1;
    }
    for (int i = 0; i < kButtons; i++) {
        if (kButtonNames[i] == name) return i;
    }
    return -1;
}

// the key text for a tag's name, "" to keep the icon
std::string KeyText(const std::string& name) {
    // a stick on its own is the move keys or the mouse, its click is a button the schemes name
    if (name == "lthumb") return K::ControlKeys(K::Control::LeftStick, 0);
    if (name == "rthumb") return K::ControlKeys(K::Control::RightStick, 0);
    int button = ButtonOf(name);
    if (button < 0) return {};
    if (button == kLeftTrigger) return K::ControlKeys(K::Control::LeftTrigger, 0);
    if (button == kRightTrigger) return K::ControlKeys(K::Control::RightTrigger, 0);
    return K::ControlKeys(K::Control::Button, kButtonBits[button]);
}

bool AtTag(uint32_t text) {
    for (uint32_t i = 0; i < kTagChars; i++) {
        if (R16(text + i * 2) != kTag[i]) return false;
    }
    return true;
}

// "(key)" and the text after the tag, in a copy; 0 when the copies are not there
uint32_t CopyWithKey(const std::string& key, uint32_t after) {
    if (!g_copies) return 0;
    uint32_t copy = g_copies + (g_next++ % kCopies) * kCopyChars * 2;
    std::string head = "(" + key + ")";
    uint32_t n = 0;
    for (char c : head) W16(copy + n++ * 2, uint8_t(c));
    for (uint16_t c; n + 1 < kCopyChars && (c = R16(after)); after += 2) W16(copy + n++ * 2, c);
    W16(copy + n * 2, 0);
    return copy;
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Text_ButtonTag));

// (UTF-16 text pointer in out, icon out): at "<btn name>" sets the icon, moves the pointer past the tag, returns 1
PPC_FUNC(GUEST(Text_ButtonTag)) {
    uint32_t at = uint32_t(ctx.r[3]);
    uint32_t icon = uint32_t(ctx.r[4]);
    uint32_t text = at ? R32(at) : 0;
    if (!K::KbmActive() || !text || !AtTag(text)) return GUEST_ORIG(Text_ButtonTag)(ctx, base);
    uint32_t name_start = text + kTagChars * 2;
    std::string name;
    uint32_t end = name_start;
    for (uint16_t c; name.size() < kMaxName && (c = R16(end)) && c != u'>'; end += 2) name += char(c);
    if (R16(end) != u'>') return GUEST_ORIG(Text_ButtonTag)(ctx, base);
    std::string key = KeyText(Lower(name));
    if (!g_copies) g_copies = mem::AllocSystem(kCopies * kCopyChars * 2);
    uint32_t copy = key.empty() ? 0 : CopyWithKey(key, end + 2);
    if (!copy) return GUEST_ORIG(Text_ButtonTag)(ctx, base);
    W32(at, copy);
    if (icon) W32(icon, 0xFFFFFFFFu);  // no icon: the loop goes on drawing the copy as text
    ctx.r[3] = 1;
}
