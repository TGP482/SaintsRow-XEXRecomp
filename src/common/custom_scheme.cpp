// Custom, a fourth control scheme after Scheme C on foot and in a vehicle.
#include <algorithm>
#include <array>
#include <atomic>
#include <iterator>

#include "app/app.h"
#include "core/input.h"
#include "common/keys.h"
#include "common/mouse.h"
#include "common/pad_binds.h"
#include "common/settings.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

using namespace kernel;
namespace P = sr::pad;

namespace {

constexpr uint32_t kCustom = 3;
constexpr uint32_t kSchemes = 4;

// ControlScheme: per action {u32 button, u32 second button, ...}
constexpr uint32_t kSchemeEntry = 0x10;
constexpr uint32_t kSecondButton = 4;
constexpr int kBlock = 8;  // both punches held
constexpr int kFire = 4;
constexpr int kLeftPunch = 5;

// the scheme picker, a choice widget: +0x10 texts, +0x110 ids, +0x210 colours, +0x310 count, +0x314 shown
constexpr uint32_t kChoiceTexts = 0x10;
constexpr uint32_t kChoiceIds = 0x110;
constexpr uint32_t kChoiceColours = 0x210;
constexpr uint32_t kChoiceCount = 0x310;
constexpr uint32_t kChoiceShown = 0x314;

// SchemeLists: on foot A, vehicle A, on foot B and on, 0x324 apart; each up to 50 lines {text, mode, slot, second
// slot} with the count at +0x320 (82342690)
constexpr uint32_t kListBytes = 0x324;
constexpr uint32_t kListCount = 0x320;
constexpr uint32_t kLineBytes = 0x10;
constexpr uint32_t kLineSlots = 8;
constexpr uint32_t kMaxLines = 50;

// the picture's callout per button number (82038A70); 9 is the d-pad's left and right together
constexpr int kSlots[P::kButtonCount] = {15, 14, 16, 13, 2, 12, 1, 11, 8, 5, 6, 7, 10, 3, 4, 17};
constexpr int kDpadSides = 9;

std::array<std::atomic<bool>, P::kGroups> g_applied{};  // the binds are on the control scheme now
std::array<uint32_t, P::kGroups> g_applied_version{};
bool g_picking = false;  // inside the page's input, whose Left and Right step through Custom too
std::array<bool, P::kGroups> g_kept{};  // Scheme A's list slots kept since the page built its lists
std::array<std::array<uint32_t, kMaxLines * 2>, P::kGroups> g_slots{};
std::array<bool, P::kGroups> g_keyboard_scheme{};  // Scheme A on the control scheme for the keyboard now
std::array<uint32_t, P::kGroups> g_picked{};  // the player's scheme while the keyboard's stands in
bool g_syncing = false;  // the setters run for the keyboard, not a pick

bool& Chosen(P::Group g) { return g == P::kOnFoot ? sr::Get().custom_foot_scheme : sr::Get().custom_vehicle_scheme; }

uint32_t PickedAt(P::Group g) { return g == P::kOnFoot ? SYM_FootScheme : SYM_VehicleScheme; }

uint32_t SchemeOf(P::Group g) { return R32(PickedAt(g)); }

uint32_t SetterOf(P::Group g) {
    return g == P::kOnFoot ? SYM_Controls_SetFootScheme : SYM_Controls_SetVehicleScheme;
}

bool Active(P::Group g) { return Chosen(g) && SchemeOf(g) == 0; }

P::Group PageGroup() { return R32(SYM_SchemePageVehicle) ? P::kVehicle : P::kOnFoot; }

uint32_t Entry(int action) { return SYM_ControlScheme + uint32_t(action) * kSchemeEntry; }

// the button Y's own action is bound to
int YBound(P::Group g) {
    for (int a = 0; a < P::ActionCount(); a++) {
        if (P::ActionAt(a).group == g && P::ActionAt(a).game < 0) return P::Bound(a);
    }
    return P::kY;
}

// the button the scheme reads for a bound one: the pad swaps Y and Y's own action's button in play
int SchemeButton(P::Group g, int bound) {
    int y = YBound(g);
    if (bound == P::kY) return y;
    if (bound == y) return P::kY;
    return bound;
}

// the button of the scheme action as the binds or Scheme A give it
int ButtonFor(int game, bool custom) {
    for (int a = 0; a < P::ActionCount(); a++) {
        const P::Action& act = P::ActionAt(a);
        if (act.game == game) return custom ? SchemeButton(act.group, P::Bound(a)) : act.stock;
    }
    return -1;
}

void WriteButtons(P::Group g, bool custom) {
    for (int a = 0; a < P::ActionCount(); a++) {
        const P::Action& act = P::ActionAt(a);
        if (act.group != g || act.game < 0) continue;
        uint32_t button = uint32_t(custom ? SchemeButton(g, P::Bound(a)) : act.stock);
        W32(Entry(act.game), button);
        if (act.also >= 0) W32(Entry(act.also), button);
    }
    if (g != P::kOnFoot) return;
    W32(Entry(kBlock), uint32_t(ButtonFor(kLeftPunch, custom)));
    W32(Entry(kBlock) + kSecondButton, uint32_t(ButtonFor(kFire, custom)));
}

// The page's picture: Scheme A's lines remapped by the binds.

// where the action stock on the button sits now, the button itself when no action has it
int Moved(P::Group g, int button) {
    for (int a = 0; a < P::ActionCount(); a++) {
        const P::Action& act = P::ActionAt(a);
        if (act.group == g && act.stock == button) return P::Bound(a);
    }
    return button;
}

int ButtonAt(int slot) {
    for (int b = 0; b < P::kButtonCount; b++) {
        if (kSlots[b] == slot) return b;
    }
    return -1;
}

// a stick's own lines stay on it, only its click moves
int RemapSlot(P::Group g, int slot, bool click) {
    if (slot == kDpadSides) {
        int left = Moved(g, P::kLeft);
        bool sides = left == P::kLeft && Moved(g, P::kRight) == P::kRight;
        return sides ? slot : kSlots[left];
    }
    int button = ButtonAt(slot);
    bool stick = button == P::kLs || button == P::kRs;
    if (button < 0 || (stick && !click)) return slot;
    return kSlots[Moved(g, button)];
}

// a stick's last line of two or more is its click: Move, then (click) Crouch
std::array<int, P::kButtonCount> ClickLines(const std::array<uint32_t, kMaxLines * 2>& slots, uint32_t count) {
    std::array<int, P::kButtonCount> last;
    std::array<int, P::kButtonCount> seen{};
    last.fill(-1);
    for (uint32_t i = 0; i < count; i++) {
        int button = ButtonAt(int(slots[i * 2]));
        if (button != P::kLs && button != P::kRs) continue;
        seen[size_t(button)]++;
        last[size_t(button)] = int(i);
    }
    for (int b : {int(P::kLs), int(P::kRs)}) {
        if (seen[size_t(b)] < 2) last[size_t(b)] = -1;
    }
    return last;
}

// a list's slots in line order, two a line
uint32_t SlotAddress(uint32_t list, uint32_t slot) {
    return list + (slot / 2) * kLineBytes + kLineSlots + (slot % 2) * 4;
}

// Scheme A's list as the game built it, or remapped for Custom
void UpdateList(P::Group g) {
    uint32_t list = SYM_SchemeLists + uint32_t(g) * kListBytes;
    uint32_t count = std::min(R32(list + kListCount), kMaxLines);
    auto& slots = g_slots[size_t(g)];
    if (!g_kept[size_t(g)]) {
        for (uint32_t i = 0; i < count * 2; i++) slots[i] = R32(SlotAddress(list, i));
        g_kept[size_t(g)] = true;
    }
    bool custom = Active(g);
    std::array<int, P::kButtonCount> clicks = ClickLines(slots, count);
    for (uint32_t i = 0; i < count * 2; i++) {
        int slot = int(slots[i]);
        int button = ButtonAt(slot);
        bool click = button >= 0 && clicks[size_t(button)] == int(i / 2);
        W32(SlotAddress(list, i), custom ? uint32_t(RemapSlot(g, slot, click)) : slots[i]);
    }
}

uint32_t CustomText() {
    static const uint32_t text = [] {
        constexpr char16_t kText[] = u"Custom";
        uint32_t at = mem::AllocSystem(sizeof(kText));
        for (uint32_t i = 0; at && i < std::size(kText); i++) W16(at + i * 2, kText[i]);
        return at;
    }();
    return text;
}

void ShowChoice() {
    if (Active(PageGroup())) W32(SYM_SchemeChoice + kChoiceShown, kCustom);
}

// Custom after the game's three
void AddChoice() {
    uint32_t w = SYM_SchemeChoice;
    uint32_t n = R32(w + kChoiceCount);
    if (n != kCustom || !CustomText()) return;
    W32(w + kChoiceTexts + n * 4, CustomText());
    W32(w + kChoiceIds + n * 4, 0xFFFFFFFFu);
    W32(w + kChoiceColours + n * 4, R32(w + kChoiceColours));
    W32(w + kChoiceCount, n + 1);
    ShowChoice();
}

// r3 is the game's next of its three; the picker steps through four
void UpdatePick(PPCContext& ctx, P::Group g) {
    if (!g_picking) return;
    uint32_t current = SchemeOf(g);
    bool right = (uint32_t(ctx.r[3]) + 3 - current) % 3 == 1;
    uint32_t from = Active(g) ? kCustom : current;
    uint32_t to = (from + (right ? 1 : kSchemes - 1)) % kSchemes;
    Chosen(g) = to == kCustom;
    app::Save();
    ctx.r[3] = to == kCustom ? 0 : to;
}

// Scheme A for the keyboard, else the player's pick back
void UpdateKeyboardScheme(PPCContext& ctx, bool keyboard) {
    for (int i = 0; i < P::kGroups; i++) {
        P::Group g = P::Group(i);
        if (g_keyboard_scheme[size_t(i)] == keyboard) continue;
        if (keyboard) g_picked[size_t(i)] = SchemeOf(g);
        g_syncing = true;
        CallGuest(ctx, SetterOf(g), {keyboard ? 0u : g_picked[size_t(i)]});
        g_syncing = false;
        g_keyboard_scheme[size_t(i)] = keyboard;
    }
}

}  // namespace

void sr::pad::SyncScheme() {
    if (!SYM_FootScheme) return;
    for (int i = 0; i < P::kGroups; i++) {
        P::Group g = P::Group(i);
        bool want = Active(g) && !sr::keys::KbmActive();
        bool fresh = !want || g_applied_version[size_t(i)] == P::Version();
        if (want == g_applied[size_t(i)] && fresh) continue;
        // a scheme picked since wrote its own buttons
        if (want || SchemeOf(g) == 0) WriteButtons(g, want);
        g_applied[size_t(i)] = want;
        g_applied_version[size_t(i)] = P::Version();
    }
}

void sr::pad::SyncKeyboardScheme(PPCContext& ctx) {
    if (!SYM_Controls_SetFootScheme) return;
    // play reads the scheme number too (Scheme B's analog pedals), so menus and saves get the pick back
    UpdateKeyboardScheme(ctx, sr::keys::KbmActive() && sr::InPlay());
}

void sr::pad::SwapY(input::Pad& pad) {
    if (!SYM_FootScheme || !sr::InPlay() || sr::keys::KbmActive()) return;
    P::Group g = sr::OnFoot() ? P::kOnFoot : P::kVehicle;
    int other = YBound(g);
    if (!Active(g) || other == P::kY) return;
    bool y = P::Held(pad, P::kY);
    P::Press(pad, P::kY, P::Held(pad, other));
    P::Press(pad, other, y);
}

PPC_EXTERN_FUNC(GUEST_ORIG(Controls_SetFootScheme));
PPC_EXTERN_FUNC(GUEST_ORIG(Controls_SetVehicleScheme));
PPC_EXTERN_FUNC(GUEST_ORIG(SchemePage_Build));
PPC_EXTERN_FUNC(GUEST_ORIG(SchemePage_Input));
PPC_EXTERN_FUNC(GUEST_ORIG(SchemePage_Show));
PPC_EXTERN_FUNC(GUEST_ORIG(Options_Snapshot));

PPC_FUNC(GUEST(Controls_SetFootScheme)) {
    UpdatePick(ctx, P::kOnFoot);
    GUEST_ORIG(Controls_SetFootScheme)(ctx, base);
    g_applied[P::kOnFoot] = false;
    if (!g_syncing) g_keyboard_scheme[P::kOnFoot] = false;
}

PPC_FUNC(GUEST(Controls_SetVehicleScheme)) {
    UpdatePick(ctx, P::kVehicle);
    GUEST_ORIG(Controls_SetVehicleScheme)(ctx, base);
    g_applied[P::kVehicle] = false;
    if (!g_syncing) g_keyboard_scheme[P::kVehicle] = false;
}

// the pause menu takes it the frame it opens, before SyncKeyboardScheme gives the pick back
PPC_FUNC(GUEST(Options_Snapshot)) {
    if (SYM_Controls_SetFootScheme) UpdateKeyboardScheme(ctx, false);
    GUEST_ORIG(Options_Snapshot)(ctx, base);
}

PPC_FUNC(GUEST(SchemePage_Build)) {
    g_kept = {};
    GUEST_ORIG(SchemePage_Build)(ctx, base);
    AddChoice();
}

PPC_FUNC(GUEST(SchemePage_Input)) {
    g_picking = true;
    GUEST_ORIG(SchemePage_Input)(ctx, base);
    g_picking = false;
    ShowChoice();
}

PPC_FUNC(GUEST(SchemePage_Show)) {
    UpdateList(PageGroup());
    GUEST_ORIG(SchemePage_Show)(ctx, base);
}
