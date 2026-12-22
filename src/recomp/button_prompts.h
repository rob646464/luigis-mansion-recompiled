#pragma once
// Button prompts (F1 > Controls > Ports, docs/CONTROLS.md "Button prompts"): the game's button
// pictures (file select's Copy/Erase lines, the A/B/X/Y/Z/L/R and stick icons) show the symbols
// of port 1's controller family (Xbox, PlayStation, Nintendo) and of the buttons the GameCube
// controls are bound to, through Aurora texture replacements. A GameCube controller, the
// keyboard alone or "GameCube" in the menu keep the game's own pictures.
#include <dolphin/types.h>

namespace recomp::prompts {

void init(const char* gameId);  // after the settings are loaded: loads the icons
void shutdown();                // before aurora_shutdown: drops the replacements
void hostFrame();               // host thread, every frame: follows the controller and bindings
// GXInitTexObj HLE (guest thread): a texture the game sets up. Text pictures with a button in
// them are built from the game's own texels, so their first sight is noted here.
void noteTexture(const void* image, u32 width, u32 height, u32 gxFormat);
bool drawMenu();                // the "Button prompts" option; true when the saved setting changed

}  // namespace recomp::prompts
