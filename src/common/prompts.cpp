// PC prompts: a "<btn name>" tag in the game's text draws a pad icon. On keyboard and mouse the tag hands its text
// loop a copy of the rest of the string starting with the bound key, "Press (G) to recruit", so every draw, measure
// and wrap of it follows the device live. A tag with nothing bound keeps its icon. The menus' prompt bar draws its
// icons as bitmaps; there the label becomes "(ENTER) SELECT" with no icon, in both its measure and its draw.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <span>
#include <string>
#include <string_view>

#include "common/prompts.h"

#include "common/keys.h"
#include "common/mouse.h"
#include "common/options_menu.h"
#include "app/app.h"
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

// a key drawn in a bitmap's place: the tab text's scale, no wider than this many of the bitmap's widths
constexpr double kKeyTextScale = 0.85;
constexpr double kKeyFitWidths = 1.25;
constexpr uint32_t kBitmapEntry = 0x14;  // BitmapSizes: u32 width at +0, a bitmap apart

// the prompt bar's icon slots
constexpr int kIconSlots = 9;
constexpr uint32_t kNoIcon = 0xFFFFFFFFu;
constexpr uint8_t kEnter = 0x0D;  // VK_RETURN
constexpr uint8_t kLeft = 0x25;   // VK_LEFT, then up, right, down
constexpr uint8_t kUp = 0x26;
constexpr uint8_t kRight = 0x27;
constexpr uint8_t kDown = 0x28;
constexpr int kButtonA = 0;
constexpr int kButtonB = 1;

// the triggers step a tab bar drawn this recently, else they keep their play binds as help boxes name them
constexpr uint64_t kTabsFreshMs = 250;
std::atomic<uint64_t> g_tabs_ms{0};

uint64_t NowMs() {
    auto since = std::chrono::steady_clock::now().time_since_epoch();
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(since).count());
}

}  // namespace

bool sr::TabsShown() { return NowMs() - g_tabs_ms.load(std::memory_order_relaxed) < kTabsFreshMs; }

namespace {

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

// a key as the prompts print it, Escape as ESC as in the other recomps
std::string Label(std::string key) {
    for (char& c : key) c = char(std::toupper(static_cast<unsigned char>(c)));
    return key == "ESCAPE" ? "ESC" : key;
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
    // the menus take Enter as A, the pause key as B and the tab keys as a tab bar's triggers
    bool tabs = !sr::InPlay() && sr::TabsShown();
    if (!sr::InPlay() && button == kButtonA) return K::KeyLabel(kEnter);
    if (!sr::InPlay() && button == kButtonB) return K::KeyLabel(K::Key(K::kPause, 0));
    if (tabs && button == kLeftTrigger) return K::KeyLabel(K::kTabLeft);
    if (tabs && button == kRightTrigger) return K::KeyLabel(K::kTabRight);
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

// the next copy slot, 0 when the copies are not there
uint32_t NextCopy() {
    if (!g_copies) g_copies = mem::AllocSystem(kCopies * kCopyChars * 2);
    if (!g_copies) return 0;
    return g_copies + (g_next++ % kCopies) * kCopyChars * 2;
}

// head then the text from after, in a copy; 0 when the copies are not there
uint32_t CopyWithHead(const std::string& head, uint32_t after) {
    uint32_t copy = NextCopy();
    if (!copy) return 0;
    uint32_t n = 0;
    for (char c : head) W16(copy + n++ * 2, uint8_t(c));
    for (uint16_t c; after && n + 1 < kCopyChars && (c = R16(after)); after += 2) W16(copy + n++ * 2, c);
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

// the combo minigames' A, B, X and Y bitmaps, as the safe's dial ends on
constexpr uint32_t kComboEntry = 0x18;
constexpr uint32_t kComboBitmap = 0x0C;
constexpr uint32_t kComboButtons = 4;
constexpr uint32_t kComboBase = 4;  // ComboBitmaps: the dark disc under a button and under the stick's knob
constexpr double kNormalTextScale = 1.0;

uint32_t ComboBitmap(uint32_t element) { return R32(SYM_ComboElements + element * kComboEntry + kComboBitmap); }

// the button a combo element's bitmap shows, "" for none
std::string_view ComboButton(uint32_t bitmap) {
    for (uint32_t i = 0; i < kComboButtons && bitmap != kNoIcon; i++) {
        if (ComboBitmap(i) == bitmap) return kButtonNames[i];
    }
    return {};
}

// drawing a combo button that shows as its key; render thread
thread_local bool g_combo_key = false;

// the dpad is the arrow keys
std::string PromptKey(std::string_view button) {
    if (button == "dpad") return "ARROWS";
    if (button == "dpad_lr") return Label(K::KeyLabel(kLeft) + "/" + K::KeyLabel(kRight));
    if (button == "dpad_ud") return Label(K::KeyLabel(kUp) + "/" + K::KeyLabel(kDown));
    std::string key = KeyText(std::string(button));
    return key.empty() ? key : Label(key);
}

// "(KEY) label" for a prompt showing bitmap, 0 to keep the icon
uint32_t PromptCopy(uint32_t text, uint32_t bitmap) {
    std::string_view button = K::KbmActive() && text ? IconButton(bitmap) : std::string_view();
    std::string key = button.empty() ? std::string() : PromptKey(button);
    return key.empty() ? 0 : CopyWithHead("(" + key + ") ", text);
}

// the key for a menu tab's trigger bitmap, "" for none
std::string TabKey(uint32_t bitmap) {
    uint32_t left = R32(SYM_TabIcons);
    uint32_t right = R32(SYM_TabIcons + 4);
    // both 0 until the menus load their bitmaps
    if (!K::KbmActive() || left == right) return {};
    std::string name;
    if (bitmap == left) name = "ltrig";
    if (bitmap == right) name = "rtrig";
    std::string key = name.empty() ? name : KeyText(name);
    return key.empty() ? key : "(" + Label(key) + ")";
}

// a tab trigger, a prompt icon drawn on its own as in the inventory, or a combo's button
std::string BitmapKey(uint32_t bitmap) {
    std::string key = TabKey(bitmap);
    if (!key.empty() || !K::KbmActive()) return key;
    std::string_view button = IconButton(bitmap);
    if (button.empty()) button = ComboButton(bitmap);
    key = button.empty() ? std::string() : PromptKey(button);
    return key.empty() ? key : "(" + key + ")";
}

bool IsLetter(char16_t c) { return (c | 0x20) >= 'a' && (c | 0x20) <= 'z'; }

// a tag or START may be in the text, read without copying it
bool MayChange(uint32_t text) {
    uint16_t last = 0;
    for (uint32_t n = 0; n < kCopyChars; n++) {
        uint16_t c = R16(text + n * 2);
        if (!c) return false;
        if ((last == '<' && c == 'b') || (last == 'S' && c == 'T')) return true;
        last = c;
    }
    return false;
}

std::u16string ReadText(uint32_t text) {
    std::u16string s;
    for (uint16_t c; s.size() + 1 < kCopyChars && (c = R16(text + uint32_t(s.size()) * 2));) s += char16_t(c);
    return s;
}

// the letters of the word ending before end, trailing spaces skipped
size_t WordStart(const std::u16string& s, size_t& end) {
    while (end && s[end - 1] == ' ') end--;
    size_t begin = end;
    while (begin && IsLetter(s[begin - 1])) begin--;
    return begin;
}

bool Is(const std::u16string& s, size_t begin, size_t end, std::string_view word) {
    if (end - begin != word.size()) return false;
    for (size_t i = 0; i < word.size(); i++) {
        if ((s[begin + i] | 0x20) != word[i]) return false;
    }
    return true;
}

bool IsMouse(const std::string& key) {
    return key == "LMB" || key == "RMB" || key == "MMB" || key == "MOUSE" || key.starts_with("Mouse") ||
           key.starts_with("Wheel");
}

// "Pull and hold the" before the key at end becomes "Click and hold the" or "Press and hold the", case kept
bool FixVerb(std::u16string& s, size_t end, bool mouse) {
    size_t begin = WordStart(s, end);
    if (Is(s, begin, end, "the") || Is(s, begin, end, "both")) {
        end = begin;
        begin = WordStart(s, end);
    }
    if (Is(s, begin, end, "hold") || Is(s, begin, end, "holding")) {
        end = begin;
        begin = WordStart(s, end);
        if (!Is(s, begin, end, "and")) return false;
        end = begin;
        begin = WordStart(s, end);
    }
    bool ing = Is(s, begin, end, "pulling") || Is(s, begin, end, "pressing") || Is(s, begin, end, "clicking");
    if (!ing && !Is(s, begin, end, "pull") && !Is(s, begin, end, "press") && !Is(s, begin, end, "click")) return false;
    std::string_view to = mouse ? (ing ? "clicking" : "click") : (ing ? "pressing" : "press");
    bool first_upper = s[begin] < 'a';
    bool all_upper = first_upper && s[begin + 1] < 'a';
    std::u16string word(to.begin(), to.end());
    for (size_t i = 0; i < word.size(); i++) {
        if (all_upper || (i == 0 && first_upper)) word[i] -= 0x20;
    }
    if (s.compare(begin, end - begin, word) == 0) return false;
    s.replace(begin, end - begin, word);
    return true;
}

// the other languages' press verbs right before a tag, or right after it in German, with their mouse forms; longest
// first, holds ("appuie longuement sur", "mantén presionado") left as they are
struct Verb {
    std::u16string_view from;
    std::u16string_view key;
    std::u16string_view mouse;
};

constexpr Verb kFrenchBefore[] = {
    {u"appuie encore sur", u"appuie encore sur", u"clique encore sur"},
    {u"appuyant sur", u"appuyant sur", u"cliquant sur"},
    {u"appuie sur", u"appuie sur", u"clique sur"},
};
constexpr Verb kGermanBefore[] = {
    {u"drücken von", u"drücken von", u"klicken von"},
    {u"ziehen von", u"drücken von", u"klicken von"},
    {u"drückst", u"drückst", u"klickst"},
    {u"drücke", u"drücke", u"klicke"},
};
constexpr Verb kGermanAfter[] = {
    {u"drückst", u"drückst", u"klickst"},
    {u"drücken", u"drücken", u"klicken"},
    {u"ziehst", u"drückst", u"klickst"},
    {u"ziehen", u"drücken", u"klicken"},
};
constexpr Verb kItalianBefore[] = {
    {u"premendo", u"premendo", u"cliccando"},
    {u"premi", u"premi", u"clicca"},
};
constexpr Verb kSpanishBefore[] = {
    {u"presionando", u"presionando", u"haciendo clic en"},
    {u"presionar", u"presionar", u"hacer clic en"},
    {u"presionas", u"presionas", u"haces clic en"},
    {u"presiona", u"presiona", u"haz clic en"},
};

struct Verbs {
    std::span<const Verb> before;
    std::span<const Verb> after;
};

// English has its own rule, FixVerb
Verbs LanguageVerbs() {
    switch (app::BootLanguage()) {
        case app::kFrench: return {kFrenchBefore, {}};
        case app::kGerman: return {kGermanBefore, kGermanAfter};
        case app::kItalian: return {kItalianBefore, {}};
        case app::kSpanish: return {kSpanishBefore, {}};
        default: return {};
    }
}

// Latin-1 letters lower case, enough for the accents these verbs carry
char16_t Lower16(char16_t c) {
    bool upper = (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7);
    return upper ? char16_t(c + 0x20) : c;
}

bool WordChar(char16_t c) { return IsLetter(c) || (c >= 0xC0 && c <= 0xFF && c != 0xD7 && c != 0xF7); }

bool SameWords(const std::u16string& s, size_t at, std::u16string_view words) {
    if (at + words.size() > s.size()) return false;
    for (size_t i = 0; i < words.size(); i++) {
        if (Lower16(s[at + i]) != words[i]) return false;
    }
    bool starts = at == 0 || !WordChar(s[at - 1]);
    bool ends = at + words.size() == s.size() || !WordChar(s[at + words.size()]);
    return starts && ends;
}

// the replacement in the case the text had it: all capitals, a capital first, or none
std::u16string CaseOf(const std::u16string& s, size_t at, std::u16string_view to) {
    std::u16string out(to);
    bool first_upper = Lower16(s[at]) != s[at];
    bool all_upper = first_upper && at + 1 < s.size() && Lower16(s[at + 1]) != s[at + 1];
    for (size_t i = 0; i < out.size(); i++) {
        bool upper = all_upper || (i == 0 && first_upper);
        bool lower = out[i] >= 'a' && out[i] <= 'z';
        if (upper && (lower || (out[i] >= 0xE0 && out[i] <= 0xFE && out[i] != 0xF7))) out[i] -= 0x20;
    }
    return out;
}

// a verb from the list ending at end (spaces before end skipped) or starting at start, swapped for its form
bool SwapVerb(std::u16string& s, size_t& end, std::span<const Verb> verbs, bool mouse, bool after) {
    size_t at = end;
    if (after) {
        while (at < s.size() && s[at] == ' ') at++;
    } else {
        while (at && s[at - 1] == ' ') at--;
    }
    for (const Verb& v : verbs) {
        if (!after && at < v.from.size()) continue;
        size_t from = after ? at : at - v.from.size();
        if (!SameWords(s, from, v.from)) continue;
        std::u16string to = CaseOf(s, from, mouse ? v.mouse : v.key);
        if (s.compare(from, v.from.size(), to) == 0) return false;
        s.replace(from, v.from.size(), to);
        if (!after) end = end + to.size() - v.from.size();
        return true;
    }
    return false;
}

// the verb before every bound tag; the tags stay for the text loop
bool FixVerbs(std::u16string& s) {
    constexpr std::u16string_view kTagText = u"<btn ";
    bool changed = false;
    for (size_t at = s.find(kTagText); at != std::u16string::npos; at = s.find(kTagText, at + kTagChars)) {
        size_t close = s.find(u'>', at);
        if (close == std::u16string::npos) break;
        std::string name;
        for (size_t i = at + kTagChars; i < close; i++) name += char(s[i]);
        std::string key = KeyText(Lower(name));
        if (key.empty()) continue;
        bool mouse = IsMouse(key);
        static const Verbs verbs = LanguageVerbs();
        if (verbs.before.empty()) {
            size_t before = s.size();
            if (!FixVerb(s, at, mouse)) continue;
            at = at + s.size() - before;
            changed = true;
            continue;
        }
        changed |= SwapVerb(s, at, verbs.before, mouse, false);
        size_t after = s.find(u'>', at) + 1;
        changed |= SwapVerb(s, after, verbs.after, mouse, true);
    }
    return changed;
}

// START as a word names the pause key
bool SwapStart(std::u16string& s) {
    constexpr size_t kLength = 5;
    std::string key = K::KeyLabel(K::Key(K::kPause, 0));
    for (size_t i = 0; !key.empty() && i + kLength <= s.size(); i++) {
        if (s.compare(i, kLength, u"START") != 0) continue;
        bool alone = (i == 0 || !IsLetter(s[i - 1])) && (i + kLength == s.size() || !IsLetter(s[i + kLength]));
        if (!alone) continue;
        std::string label = "(" + Label(key) + ")";
        s.replace(i, kLength, std::u16string(label.begin(), label.end()));
        return true;
    }
    return false;
}

}  // namespace

uint32_t sr::PcText(uint32_t text) {
    if (!K::KbmActive() || !text || !MayChange(text)) return 0;
    std::u16string s = ReadText(text);
    bool changed = FixVerbs(s);
    changed |= SwapStart(s);
    uint32_t copy = changed ? NextCopy() : 0;
    if (!copy) return 0;
    uint32_t n = 0;
    for (; n < s.size() && n + 1 < kCopyChars; n++) W16(copy + n * 2, uint16_t(s[n]));
    W16(copy + n * 2, 0);
    return copy;
}

PPC_EXTERN_FUNC(GUEST_ORIG(Text_Measure));
PPC_EXTERN_FUNC(GUEST_ORIG(Text_MeasureTagged));

PPC_FUNC(GUEST(Text_Measure)) {
    if (uint32_t copy = sr::PcText(uint32_t(ctx.r[5]))) ctx.r[5] = copy;
    GUEST_ORIG(Text_Measure)(ctx, base);
}

// a tagged line splits at its tags, so its verbs are fitted to the keys before
PPC_FUNC(GUEST(Text_MeasureTagged)) {
    if (uint32_t copy = sr::PcText(uint32_t(ctx.r[5]))) ctx.r[5] = copy;
    GUEST_ORIG(Text_MeasureTagged)(ctx, base);
}

namespace {

// the demo's confirm box (82279918) places its labels after the icons by BitmapSizes, both slots as wide as its no
// icon; the retail box draws tagged text instead
constexpr double kBoxTextScale = 0.87;  // the box labels' scale, of the menu scale
constexpr std::string_view kBoxButtons[] = {"a", "b"};

struct BoxIcon {
    uint32_t bitmap = kNoIcon;
    uint32_t width = 0;  // the game's own
};
BoxIcon g_box_icons[std::size(kBoxButtons)];
thread_local bool g_box_keys = false;

// the prompt icon showing button, kNoIcon for none
uint32_t IconFor(std::string_view button) {
    for (int i = 0; i < kIconSlots; i++) {
        uint32_t bitmap = R32(SYM_PromptIcons + uint32_t(i) * 4);
        if (IconButton(bitmap) == button) return bitmap;
    }
    return kNoIcon;
}

// a key and a space at the box's label scale, in icon pixels at the same menu scale
uint32_t BoxKeyWidth(PPCContext& ctx, const std::string& key) {
    static const uint32_t size = mem::AllocSystem(8);
    uint32_t text = size ? CopyWithHead(key + " ", 0) : 0;
    if (!text) return 0;
    CallGuest(ctx, SYM_Text_Measure, {size, size + 4, text, 0xFFFFFFFFu, R32(SYM_MenuFont)});
    return uint32_t(std::ceil(int32_t(R32(size)) * kBoxTextScale));
}

}  // namespace

void sr::ApplyBoxKeys(PPCContext& ctx) {
    if (!K::KbmActive()) return;
    uint32_t widest = 0;
    for (size_t i = 0; i < std::size(kBoxButtons); i++) {
        uint32_t bitmap = IconFor(kBoxButtons[i]);
        std::string key = bitmap == kNoIcon ? std::string() : BitmapKey(bitmap);
        if (key.empty()) continue;
        g_box_icons[i] = {bitmap, R32(SYM_BitmapSizes + bitmap * kBitmapEntry)};
        widest = std::max(widest, BoxKeyWidth(ctx, key));
    }
    for (const BoxIcon& icon : g_box_icons) {
        if (icon.bitmap != kNoIcon && widest) W32(SYM_BitmapSizes + icon.bitmap * kBitmapEntry, widest);
    }
    g_box_keys = true;
}

void sr::RestoreBoxKeys() {
    for (BoxIcon& icon : g_box_icons) {
        if (icon.bitmap != kNoIcon) W32(SYM_BitmapSizes + icon.bitmap * kBitmapEntry, icon.width);
        icon = {};
    }
    g_box_keys = false;
}

namespace {

// a button bitmap's key as text, centred where the bitmap goes, in the colour the game set for it; at the font's
// own size or fitted to the bitmap; false to draw the bitmap
bool DrawKey(PPCContext& ctx, uint32_t state, bool normal_size) {
    uint32_t bitmap = uint32_t(ctx.r[3]);
    std::string key = BitmapKey(bitmap);
    if (g_box_keys && !key.empty()) key += ' ';
    static const uint32_t size = mem::AllocSystem(8);
    uint32_t text = key.empty() || !size ? 0 : CopyWithHead(key, 0);
    if (!text) return false;
    double x = ctx.f[1];
    double y = ctx.f[2];
    double bitmap_scale = ctx.f[4];
    uint32_t font = R32(SYM_MenuFont);
    CallGuest(ctx, SYM_Text_Measure, {size, size + 4, text, 0xFFFFFFFFu, font});
    double width = std::max(1, int32_t(R32(size)));
    double slot = R32(SYM_BitmapSizes + bitmap * kBitmapEntry);
    double fit = slot * kKeyFitWidths / width;
    double scale = normal_size ? kNormalTextScale : bitmap_scale * std::min(kKeyTextScale, fit);
    double left_x = x - width * scale / 2;
    // a box key ends where its icon's slot does, so the label follows it
    if (g_box_keys) {
        scale = bitmap_scale * kBoxTextScale;
        left_x = x + slot * bitmap_scale / 2 - width * scale;
    }
    uint32_t left = uint32_t(int(left_x));
    uint32_t top = uint32_t(int(y - int32_t(R32(size + 4)) * scale / 2));
    ctx.f[1] = scale;
    CallGuest(ctx, SYM_Text_Draw, {left, top, text, 0, font, state});
    return true;
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Bitmap_Draw));
PPC_EXTERN_FUNC(GUEST_ORIG(Bitmap_DrawFlipped));
PPC_EXTERN_FUNC(GUEST_ORIG(Combo_DrawElement));

PPC_FUNC(GUEST(Bitmap_Draw)) {
    if (!DrawKey(ctx, uint32_t(ctx.r[8]), false)) GUEST_ORIG(Bitmap_Draw)(ctx, base);
}

// a combo button's key as plain text, without the disc under it
PPC_FUNC(GUEST(Bitmap_DrawFlipped)) {
    bool disc = g_combo_key && uint32_t(ctx.r[3]) == R32(SYM_ComboBitmaps + kComboBase);
    if (disc) return;
    if (!g_combo_key || !DrawKey(ctx, uint32_t(ctx.r[10]), true)) GUEST_ORIG(Bitmap_DrawFlipped)(ctx, base);
}

PPC_FUNC(GUEST(Combo_DrawElement)) {
    uint32_t element = uint32_t(ctx.r[3]);
    g_combo_key = element < kComboButtons && !BitmapKey(ComboBitmap(element)).empty();
    GUEST_ORIG(Combo_DrawElement)(ctx, base);
    g_combo_key = false;
}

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

namespace {

// Prompt_Draw's (f1 x, f2 y, f3 alpha, r5 text, r6 icon, r7 pressed icon, r8 align, r9 u8 greyed)
constexpr uint32_t kAlignLeft = 0;

void DrawPrompt(PPCContext& ctx, uint8_t* base) {
    uint32_t bitmap = uint32_t(ctx.r[6]) != kNoIcon ? uint32_t(ctx.r[6]) : uint32_t(ctx.r[7]);
    uint32_t copy = PromptCopy(uint32_t(ctx.r[5]), bitmap);
    if (copy) {
        ctx.r[5] = copy;
        ctx.r[6] = kNoIcon;
        ctx.r[7] = kNoIcon;
    }
    GUEST_ORIG(Prompt_Draw)(ctx, base);
}

int32_t IconSlot(uint32_t bitmap) {
    for (int32_t i = 0; i < kIconSlots; i++) {
        if (R32(SYM_PromptIcons + uint32_t(i) * 4) == bitmap) return i;
    }
    return -1;
}

// the key or icon alone as a greyed prompt draws it, then the text where Prompt_Measure puts it after them
void DrawKeyGreyed(PPCContext& ctx, uint8_t* base) {
    static const uint32_t empty = [] {
        uint32_t at = mem::AllocSystem(2);
        if (at) W16(at, 0);
        return at;
    }();
    if (!empty) return DrawPrompt(ctx, base);
    PPCContext args = ctx;
    uint32_t bitmap = uint32_t(args.r[6]) != kNoIcon ? uint32_t(args.r[6]) : uint32_t(args.r[7]);
    ctx.r[5] = empty;
    ctx.r[9] = 1;
    DrawPrompt(ctx, base);
    ctx = args;
    CallGuest(ctx, SYM_Prompt_Measure, {empty, uint32_t(IconSlot(bitmap))});
    double key_width = ctx.f[1];
    ctx = args;
    ctx.f[1] = args.f[1] + key_width;
    ctx.r[6] = kNoIcon;
    ctx.r[7] = kNoIcon;
    ctx.r[9] = 0;
    DrawPrompt(ctx, base);
}

}  // namespace

PPC_FUNC(GUEST(Prompt_Draw)) {
    bool split = sr::PromptKeyGreyed(uint32_t(ctx.r[5])) && uint32_t(ctx.r[8]) == kAlignLeft;
    if (split) DrawKeyGreyed(ctx, base);
    else DrawPrompt(ctx, base);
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
    uint32_t copy = key.empty() ? 0 : CopyWithHead("(" + Label(key) + ")", end + 2);
    if (!copy) return GUEST_ORIG(Text_ButtonTag)(ctx, base);
    W32(at, copy);
    if (icon) W32(icon, 0xFFFFFFFFu);  // no icon: the loop goes on drawing the copy as text
    ctx.r[3] = 1;
}

PPC_EXTERN_FUNC(GUEST_ORIG(Menu_DrawTabs));

PPC_FUNC(GUEST(Menu_DrawTabs)) {
    bool triggers = kernel::R8(SYM_TabsShown) && int32_t(kernel::R32(SYM_TabCount)) > 1;
    if (triggers) g_tabs_ms.store(NowMs(), std::memory_order_relaxed);
    GUEST_ORIG(Menu_DrawTabs)(ctx, base);
}
