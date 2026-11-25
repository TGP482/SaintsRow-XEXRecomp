// PC prompts: a "<btn name>" tag in the game's text draws a pad icon. On keyboard and mouse the tag hands its text
// loop a copy of the rest of the string starting with the bound key, "Press (G) to recruit", so every draw, measure
// and wrap of it follows the device live. A tag with nothing bound keeps its icon. The menus' prompt bar draws its
// icons as bitmaps; there the label becomes "(ENTER) SELECT" with no icon, in both its measure and its draw.
#include <atomic>
#include <cctype>
#include <string>
#include <string_view>

#include "common/keys.h"
#include "common/mouse.h"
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

// the prompt bar's icon slots
constexpr int kIconSlots = 9;
constexpr uint32_t kNoIcon = 0xFFFFFFFFu;
constexpr uint8_t kEnter = 0x0D;  // VK_RETURN
constexpr uint8_t kLeft = 0x25;   // VK_LEFT, then up, right, down
constexpr uint8_t kUp = 0x26;
constexpr uint8_t kRight = 0x27;
constexpr uint8_t kDown = 0x28;

// Bitmaps: a bucket lists {char* name, u16 bitmap} until bitmap 0xFFFF
constexpr uint32_t kBucketCount = 0x50;
constexpr uint32_t kBuckets = 0x54;
constexpr uint32_t kEntrySize = 8;
constexpr uint32_t kEntryBitmap = 4;
constexpr uint16_t kListEnd = 0xFFFF;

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

std::string Upper(std::string s) {
    for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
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

// head then the text from after, in a copy; 0 when the copies are not there
uint32_t CopyWithHead(const std::string& head, uint32_t after) {
    if (!g_copies) g_copies = mem::AllocSystem(kCopies * kCopyChars * 2);
    if (!g_copies) return 0;
    uint32_t copy = g_copies + (g_next++ % kCopies) * kCopyChars * 2;
    uint32_t n = 0;
    for (char c : head) W16(copy + n++ * 2, uint8_t(c));
    for (uint16_t c; n + 1 < kCopyChars && (c = R16(after)); after += 2) W16(copy + n++ * 2, c);
    W16(copy + n * 2, 0);
    return copy;
}

// the slots' bitmap names and the buttons the tags call them by
struct IconName {
    std::string_view icon;
    std::string_view button;
};
constexpr IconName kIconNames[] = {
    {"a_button", "a"},      {"b_button", "b"},          {"x_button", "x"},
    {"y_button", "y"},      {"l_stick", "lthumb"},      {"r_stick", "rthumb"},
    {"control_dpad", "dpad"}, {"control_dpad_lr", "dpad_lr"}, {"control_dpad_ud", "dpad_ud"},
};

// the name the bitmap was loaded by, "" for none
std::string BitmapName(uint32_t bitmap) {
    uint32_t count = R32(SYM_Bitmaps + kBucketCount);
    uint32_t buckets = R32(SYM_Bitmaps + kBuckets);
    for (uint32_t b = 0; buckets && b < count; b++) {
        uint32_t entry = R32(buckets + b * 4);
        for (; entry && R16(entry + kEntryBitmap) != kListEnd; entry += kEntrySize)
            if (R16(entry + kEntryBitmap) == bitmap) return GuestString(R32(entry));
    }
    return {};
}

// the button a prompt bitmap shows, "" for none
std::string_view IconButton(uint32_t bitmap) {
    bool shown = false;
    for (int i = 0; i < kIconSlots; i++) shown |= R32(SYM_PromptIcons + uint32_t(i) * 4) == bitmap;
    if (bitmap == kNoIcon || !shown) return {};
    std::string name = Lower(BitmapName(bitmap));
    for (const IconName& n : kIconNames)
        if (n.icon == name) return n.button;
    return {};
}

// the menus take Enter as A and the pause key as B; the dpad is the arrow keys
std::string PromptKey(std::string_view button) {
    std::string key;
    if (button == "dpad") key = "Arrows";
    else if (button == "dpad_lr") key = K::KeyLabel(kLeft) + "/" + K::KeyLabel(kRight);
    else if (button == "dpad_ud") key = K::KeyLabel(kUp) + "/" + K::KeyLabel(kDown);
    else if (!sr::InPlay() && button == "a") key = K::KeyLabel(kEnter);
    else if (!sr::InPlay() && button == "b") key = K::KeyLabel(K::Key(K::kPause, 0));
    else key = KeyText(std::string(button));
    return key == "Escape" ? "ESC" : Upper(key);
}

// "(KEY) label" for a prompt showing bitmap, 0 to keep the icon
uint32_t PromptCopy(uint32_t text, uint32_t bitmap) {
    std::string_view button = K::KbmActive() && text ? IconButton(bitmap) : std::string_view();
    std::string key = button.empty() ? std::string() : PromptKey(button);
    return key.empty() ? 0 : CopyWithHead("(" + key + ") ", text);
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Prompt_Measure));
PPC_EXTERN_FUNC(GUEST_ORIG(Prompt_Draw));

PPC_FUNC(GUEST(Prompt_Measure)) {
    int32_t slot = int32_t(ctx.r[4]);
    uint32_t bitmap = slot >= 0 && slot < kIconSlots ? R32(SYM_PromptIcons + uint32_t(slot) * 4) : kNoIcon;
    uint32_t copy = PromptCopy(uint32_t(ctx.r[3]), bitmap);
    if (copy) {
        ctx.r[3] = copy;
        ctx.r[4] = kNoIcon;
    }
    GUEST_ORIG(Prompt_Measure)(ctx, base);
}

PPC_FUNC(GUEST(Prompt_Draw)) {
    uint32_t bitmap = uint32_t(ctx.r[6]) != kNoIcon ? uint32_t(ctx.r[6]) : uint32_t(ctx.r[7]);
    uint32_t copy = PromptCopy(uint32_t(ctx.r[5]), bitmap);
    if (copy) {
        ctx.r[5] = copy;
        ctx.r[6] = kNoIcon;
        ctx.r[7] = kNoIcon;
    }
    GUEST_ORIG(Prompt_Draw)(ctx, base);
}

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
    uint32_t copy = key.empty() ? 0 : CopyWithHead("(" + key + ")", end + 2);
    if (!copy) return GUEST_ORIG(Text_ButtonTag)(ctx, base);
    W32(at, copy);
    if (icon) W32(icon, 0xFFFFFFFFu);  // no icon: the loop goes on drawing the copy as text
    ctx.r[3] = 1;
}
