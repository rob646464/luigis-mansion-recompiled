#pragma once
// Controller configuration (F1 > Controls, docs/CONTROLS.md): which device drives each
// GameCube port, per-device binding profiles for every GameCube input, stick/trigger
// shaping and rumble. Saved in settings.ini; applied to Aurora's PAD live.
#include <dolphin/types.h>

union SDL_Event;
struct PADStatus;

namespace recomp::controls {

// F1 menu tab (host thread). Returns true when a setting changed (the menu saves on close).
bool drawTab();
void selectSubTab(const char* name);  // "Ports", "Bindings", "Analog" or "DSU": selected on the next drawTab() (test aids)
// Host event loop, before the menu's own hotkeys. True: the event belongs to a "press a
// button to bind" capture and must not reach F1/Esc or other hotkeys.
bool handleEvent(const SDL_Event& ev);

// hle_pad.cpp, around Aurora's PADRead: beforeRead assigns devices to ports (hot-plug)
// and pushes changed bindings to Aurora; afterRead applies dead zones / sensitivity and
// records the values for the menu's input test.
void beforeRead();
void afterRead(PADStatus* status);
// PADControlMotor with the port's rumble setting applied.
void controlMotor(u32 chan, u32 cmd);

// Button prompts (button_prompts.cpp, docs/CONTROLS.md "Button prompts"): the controller family
// whose symbols the game's prompts show, and the gamepad input each GameCube control is bound to.
enum class PromptFamily { GameCube, Xbox, PlayStation, Nintendo };  // GameCube: the game's own prompts
enum PromptControl { pcA, pcB, pcX, pcY, pcZ, pcStart, pcL, pcR, pcStick, pcCStick, kPromptControls };
struct PromptPad {
    PromptFamily family = PromptFamily::GameCube;
    // Per control: the first gamepad binding as an SDL input id (kButtonIds / kAxisIds names, e.g.
    // "south", "lefttrigger", "lefty"), "" when the control has no gamepad binding.
    const char* input[kPromptControls] = {};
    bool operator==(const PromptPad&) const;
};
// Port 1's gamepad and its bindings. force: a family chosen in the menu (GameCube = automatic):
// its symbols for port 1's gamepad's bindings, or its default layout without a gamepad. Without
// a gamepad on port 1, automatic gives the game's own prompts. Any thread.
PromptPad promptPad(PromptFamily force);

}  // namespace recomp::controls
