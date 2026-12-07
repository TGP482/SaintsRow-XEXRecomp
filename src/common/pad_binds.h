// controller binds for the game's Custom control scheme: each action holds one button, and binding a button another
// action of the same group holds swaps the two
#pragma once
#include <cstdint>
#include <string>

struct PPCContext;

namespace input {
struct Pad;
}

namespace sr::pad {

enum Group : int { kOnFoot, kVehicle, kGroups };

// the game's button numbers, as its control schemes give them (827B0398)
enum Button : int {
    kA, kB, kX, kY, kLb, kRb, kLt, kRt, kRight, kUp, kLeft, kDown, kStart, kBack, kLs, kRs, kButtonCount
};

struct Action {
    const char* key;  // settings file name
    const char* label;
    Group group;
    int stock;  // its button in Scheme A
    int game;  // its action in the control scheme, -1 for Y's own, which the game reads off the pad
    int also;  // a second scheme action that goes with it, -1 for none
};

int ActionCount();
const Action& ActionAt(int action);
int Bound(int action);  // its button now
std::string ButtonName(int button);
bool Bindable(int button);  // START and BACK keep what the game gives them
bool Held(const input::Pad& pad, int button);
void Press(input::Pad& pad, int button, bool down);
void Bind(int action, int button);
void ResetBinds();
uint32_t Version();  // counts the changes; any thread

// a button held on any controller, -1 for none; any thread
int HeldButton();

// custom_scheme.cpp: the binds onto the control scheme while Custom is picked and a controller plays; each poll
void SyncScheme();
// custom_scheme.cpp, game thread each frame: Scheme A while the keyboard plays, as the keys press Scheme A's
// buttons, and the picked scheme again in menus or once a controller plays
void SyncKeyboardScheme(PPCContext& ctx);
// custom_scheme.cpp: player 1's pad in play, Y swapped with the button Y's own action is bound to
void SwapY(input::Pad& pad);

void Load(const void* table);
void Save(void* table);

}  // namespace sr::pad
