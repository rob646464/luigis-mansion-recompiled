# Controls (F1 > Controls)

Controller configuration lives in the F1 menu's **Controls** tab
(`src/recomp/controls.cpp`, hooked into `menu.cpp` and `hle_pad.cpp`). Everything applies
live and is saved in `settings.ini` when the menu closes.

## Sub-tabs

**Ports**: what drives each GameCube port (Luigi's Mansion only reads port 1).

- *Auto (next free controller)*: the next connected gamepad that no other port has
  chosen, in connection order. This is the default for all four ports.
- *None*: the port reads as unplugged.
- *Keyboard only*: the keyboard and mouse profile, no gamepad.
- *A specific gamepad*: stays assigned to that controller. When it is unplugged, the port
  shows "Waiting for ..." and picks it up again on reconnect. Controllers of the same
  model, such as the four ports of a GameCube adapter, are told apart by their order.
- *+ Keyboard*: the keyboard and mouse also drive the port, together with its gamepad.
  This is on for port 1 by default.
- *Button prompts* (below the table): which controller's symbols the game's button
  pictures show. See [Button prompts](#button-prompts).

The status column follows hot-plugging. *Input test* shows a port's live values (buttons,
both sticks, both analog triggers) after bindings and stick shaping, which is what the
game receives before its own `PADClamp`. Keyboard keys reach the game, and this test,
only while the menu window does not have keyboard focus.

**Bindings**: one profile for the keyboard and mouse, and one for each gamepad model (by
SDL GUID). The first time a model is seen, its profile is created from the defaults for
its type. Every GameCube input has a *Primary* and an *Alternate* slot: A, B, X, Y, Z,
START, L and R clicks, the D-pad, the four directions of the control stick and the
C-stick, and analog L/R.

- Click a slot, then press a key or mouse button (keyboard profile), or press a button or
  move a stick or trigger past half way (gamepad profile). Esc or F1 cancels the capture,
  and so do 6 seconds of no input. These keys are never bound, and the key that ends a
  capture does not reach the menu or game hotkeys.
- Right-click a slot to clear it. *Reset bindings to defaults* and *Clear all* apply to
  the shown profile.
- A slot shown in red has an input that is also bound to another GameCube input (the
  tooltip names it). Binding the same trigger to both the L click and analog L, or the R
  click and analog R, is the normal pairing and is not marked.
- Any input can be bound to any GameCube input: a button to a stick direction or an
  analog trigger, or a stick or trigger direction to a button.

**Sticks, triggers & rumble** (gamepad profiles):

- *Dead zone* (control stick and C-stick, radial, 0 to 50%): tilt inside it reads as
  centred, and the rest is rescaled so full tilt is still reachable. The game also applies
  the GameCube's own small dead zone (`PADClamp`, 15/127) afterwards.
- *Sensitivity* (0.5x to 2x): multiplies the tilt after the dead zone.
- *Invert X / Invert Y* for each stick.
- *L / R click at*: how far an analog trigger bound to the L or R click must be pulled to
  press it (default 85%). A pressed L/R click also reads as a full analog press (180),
  like a GameCube trigger at its click.
- *Rumble* on or off, and *Strength* for controllers that support rumble intensity. A
  GameCube controller's motor is on/off only. *Test rumble* runs it for 0.6 s.

The game reads analog L and R as well as the click bits. Its generic pad axis reader
`fn_800807EC` returns `JUTGamePad` analog L/R (pad +0x26/+0x27, the `PADClamp`ed 0..150
range normalized), and other code reads pad +0x27 directly. So partial trigger pulls
matter, and analog triggers are bound by default.

## Default layouts

Keyboard and mouse:

| GameCube | Keys |
|---|---|
| Control stick | W A S D |
| C-stick | Arrow keys |
| A | E |
| B | Q |
| X | R |
| Y | F |
| Z | Left Ctrl, C |
| START | Enter |
| L | Left Shift, right mouse button |
| R | Space, left mouse button |
| D-pad up / down / left / right | 1 / 2 / 3 / 4 |
| Analog L / R | (none: the L/R clicks give a full press) |

Tab (fast-forward), F1 (menu), F3/F4 (debug overlays) and Esc are left free.

Gamepads (face buttons by position, except that Nintendo pads use their printed letters):

| GameCube | Xbox | PlayStation | Switch Pro / Joy-Con pair | GameCube controller (adapter / NSO) |
|---|---|---|---|---|
| A | A | Cross | A | A |
| B | X | Square | B | B |
| X | B | Circle | X | X |
| Y | Y | Triangle | Y | Y |
| Z | RB, LB | R1, L1 | R, L | Z |
| START | Menu, View | Options, Share | +, - | START |
| L / R click | LT / RT past 85% | L2 / R2 past 85% | ZL / ZR | L / R click |
| Analog L / R | LT / RT | L2 / R2 | ZL / ZR | L / R |
| Control stick | Left stick | Left stick | Left stick | Control stick |
| C-stick | Right stick | Right stick | Right stick | C-stick |
| D-pad | D-pad | D-pad | D-pad | D-pad |

Gamepads default to a 8% stick dead zone. A GameCube controller defaults to 0%, because
the game's `PADClamp` already provides the original dead zone. Rumble is on at 50%
strength, Aurora's default.

## settings.ini

```ini
[controls]
port1_device=auto              ; auto | none | keyboard | pad:<SDL GUID>#<n>
port1_device_name=...          ; for a chosen pad (shown while it is unplugged)
port1_keyboard=true
...
[controls.keyboard]
a=key:E                        ; key:<SDL scancode name> | mouse:<1-5>
a.2=                           ; alternate slot; empty = unbound
...
[controls.pad.<SDL GUID>]      ; only profiles that differ from their defaults
name=Xbox Series X Controller
type=3                         ; SDL_GamepadType; rebuilds the defaults when it comes first
a=button:south                 ; button:<south|east|west|north|leftshoulder|misc3|...>
l=axis:lefttrigger+            ; axis:<leftx|lefty|rightx|righty|lefttrigger|righttrigger><+|->
stick_deadzone=0.08
c_deadzone=0.08
stick_sensitivity=1
c_sensitivity=1
stick_invert_x=false
stick_invert_y=false
c_invert_x=false
c_invert_y=false
l_threshold=0.85
r_threshold=0.85
rumble=true
rumble_strength=0.5

[button_prompts]
mode=auto                      ; auto | gamecube | xbox | playstation | nintendo
```

Input keys: `a b x y z start l r dpad_up dpad_down dpad_left dpad_right stick_up
stick_down stick_left stick_right c_up c_down c_left c_right analog_l analog_r`, with `.2`
for the alternate slot. Keys left out keep their defaults. SDL axis directions are raw:
`lefty-` is up.

The ini sections are written through `port::addSettingsExtension` (`settings.h`), which
lets a module own its own sections of `settings.ini`.

## How it drives Aurora

- **Ports**: Aurora's PAD (`lib/dolphin/pad`) gives a port the gamepad whose SDL *player
  index* matches it. `controls::beforeRead` (before every `PADRead`) reassigns player
  indices whenever the connected pads or the settings change. Aurora's own port
  preferences (`controller_ports.dat`) are not used.
- **Bindings**: for each port, Aurora's per-controller button/axis mappings and keyboard
  bindings are emptied, and the profile bindings are handed to
  `aurora::pad::set_action_bindings` as `aurora::binding::Binding`s targeting the PAD
  controls (`aurora::pad::controls()`). This accepts any key, mouse button, gamepad
  button or axis direction for any button, stick axis or trigger. The changes are made in
  memory only: `PADSerializeMappings` is never called, so Aurora's `.controller` and
  `keyboard_bindings.dat` files are neither written nor needed.
- **Shaping**: the radial dead zone and sensitivity are applied to the `PADStatus` after
  `PADRead` (`controls::afterRead`). Inversion is a negative binding scale.
- **Rumble**: see the next section.
- **Capture**: `aurora::binding::capture_next` (a layer above ImGui), with
  `controls::handleEvent` hiding captured keys from `menu::handleEvent`'s F1/Esc and the
  debug hotkeys. While the menu is open, the game still gets neutral input (`hle_pad.cpp`).

## DSU controllers

**DSU** (F1 > Controls, `src/recomp/dsu.cpp`): a client for the DSU ("cemuhook") protocol,
the one Dolphin's DSU client reads, so a pad served by DS4Windows, BetterJoy, a Steam Deck
or phone app, or a macOS driver such as NSO GC Driver can play. Off by default.

- *Enable DSU client* and *Servers* (`host:port`, separated by `;`, up to 4; default
  `127.0.0.1:26760`). The status lists each server (connected / waiting / error) and its
  connected slots with connection, model, battery and packet rate.
- *Controller layout*: what the server's controllers are. DSU always reports a DS4's
  buttons, but servers for other pads fill them differently.
  - *GameCube controller* (default): a GameCube pad behind the server. NSO GC Driver sends
    A/B/X/Y as cross/circle/square/triangle, Z as R3, L/R as the analog L2/R2 with L1/R1 at
    the click (measured from the driver). The L/R click is L1/R1 only; the L2/R2 digital bits
    count (as click and full pull) only from a server that sends no analog trigger value, since
    servers with analog triggers may set them as soon as the trigger moves (then a half pull
    clicked). The virtual pad gets the GameCube adapter's ids
    (057e:0337), so its profile has the GameCube defaults (labels, Z on the right shoulder,
    L/R clicks on MISC3/MISC4, no extra dead zone), and the buttons are translated to match.
  - *PlayStation (DS4) or other pad*: DS4Windows, BetterJoy, phone apps. DualShock 4 ids
    (054c:09cc), PlayStation defaults, buttons by position.
  Each layout has its own binding profile; changing it plugs the pads in again as the other
  type.
- Each connected slot is an SDL virtual gamepad named `DSU slot <n>` (`DSU <server> slot
  <n>` with several servers), so it is assigned on the Ports tab (Auto picks it like a
  plugged-in pad), gets its own binding profile, and shows in the input test. It disappears
  2 s after the server stops reporting the slot. The pads differ only in the GUID's name CRC,
  and SDL falls back to a mapping that matches without the CRC, so each pad gets a gamepad
  mapping of its exact GUID and name when it is attached (otherwise slot 2 was called
  "DSU slot 1" by SDL, Aurora's log and the Ports tab).
- Security: the UDP socket is `connect()`ed to the resolved server address, so the system
  drops datagrams from anyone else (they could otherwise inject input by sending `DSUS`
  packets to the client's port); received datagrams' sources are compared again, and a
  loopback server's socket is bound to loopback. Server names are resolved outside the lock
  `update()` takes before every PADRead (a slow DNS lookup stalled the game).
- Protocol 1001: the client sends the port-info request (0x100001, slots 0-3) and the
  pad-data subscription for every slot (0x100002, flags 0) every second; replies are checked
  (magic `DSUS`, version, length, CRC32). Buttons, sticks (DSU Y up = SDL negative) and the
  analog L2/R2 bytes are used; touch, motion and the analog face buttons are not (the game has
  nothing for them), and DSU has no rumble.
- The network thread only stores the latest packet per slot; `dsu::update()` attaches,
  updates and detaches the virtual pads under controls' lock, before every PADRead and while
  the Controls tab is drawn.

```ini
[controls.dsu]
enabled=false
servers=127.0.0.1:26760
layout=gamecube               ; gamecube | playstation
```

Log lines: `[dsu] client for ...`, `[dsu] DSU slot 1 connected (virtual gamepad <id>)`,
`... disconnected`. Test aid `LM_DSU_LOG=1`: rejected datagrams (magic/version/length/CRC),
datagrams from other senders, every change of a slot's buttons (raw DSU bytes, sticks, L2/R2)
and each slot's packet rate once a second, plus each pad's own mapping. Tested against NSO GC
Driver on macOS (one slot, Bluetooth, ~33 packets/s): in the game's pad log A, B, X, Z, START,
L/R (analog + click) and both sticks arrive correctly; Y and the D-pad were not pressed in that
run. Windows (Winsock) checked with a local two-slot test server: both slots attach as
`DSU slot 1` / `DSU slot 2` (GameCube ids) on ports 1 and 2, ~33 packets/s each, and forged
pad data sent to the client's port from another socket never arrives (`other senders 0`; an
unconnected socket receives it). Automated runs keep SDL's background joystick events off, so
the pads' input itself was not seen by the game there.

## Rumble

The whole path, game to controller (issue #12, "no vibration with an Xbox Series X
controller on Windows 10"):

1. **Game.** The game's Options "Vibration" setting is on by default (a fresh save turns
   the motor on). It calls `JUTGamePad::CRumble::setEnable` with `0xF0000000` when it is on
   (`fn_800557F0`, option byte `0x803CFAA0 + 1`), 0 when off. Rumble events (`fn_800869F4`:
   event codes 42 start, 45 stop, 47 hard stop) call `CRumble::startMotor` /
   `stopMotor` / `stopMotorHard`, and `CRumble::update` (from `JUTGamePad::update`) plays
   bit patterns. Each is one `PADControlMotor(chan, 1|0|2)` per change, and only when the
   port is enabled. The game never calls `PADControlAllMotors`. Luigi's hits: on for about
   1 s, off, on again briefly, then a hard stop. Ghost fights: pulses of 10 retraces on and
   2 off.
2. **HLE.** `HLE(PADControlMotor)` (`hle_pad.cpp`) calls `controls::controlMotor`.
3. **Controls layer.** `controlMotor` sends the motor state to the gamepad that
   `controls::assign` put on that port (by SDL joystick ID, not via the player-index lookup).
   Profile *Rumble* (default on) and *Strength* (default 50%) apply. A GameCube controller
   (adapter) goes through Aurora's on/off path. Any other pad gets `SDL_RumbleGamepad(low =
   high = strength * 65535, 500 ms)`, re-sent every 100 ms while the motor is on (every 25 ms
   after a rejected request), and `SDL_RumbleGamepad(0, 0, 0)` when the motor stops.
4. **SDL.** With a non-zero duration, SDL stops the rumble itself when it runs out and
   re-sends it to the driver every 2 s (`SDL_RUMBLE_RESEND_MS`). A repeated request with the
   same values only extends the expiry.

Before this, rumble went through Aurora's `PADControlMotor`, which calls
`SDL_RumbleGamepad(..., duration 0)`. In SDL 3.4, duration 0 means "until changed": SDL
sets no expiry and clears `rumble_resend`. So the request was sent once. If the backend
rejected it (for example Windows raw input before the pad is correlated with its XInput
slot: "Controller isn't correlated yet"), or the controller stopped on its own (pads that
need SDL's resend), nothing re-sent it until the game changed the motor state. It also
depended on Aurora resolving the port's controller from the SDL player index at that
moment. Without hardware it is not confirmed which of these broke the user's Xbox pad. In
SDL 3.4 on Windows, Xbox pads use the XInput backend by default (raw input, WGI, GameInput
and HIDAPI Xbox are off), and XInput rumble persists, so the logging below exists to
confirm it from a user log.

Diagnostics, always logged: `[controls] port 1: <name> (..., vid/pid, wired|wireless,
rumble yes|not reported)` and `path <SDL device path>` (shows the backend: `XInput#0`,
`\\?\HID#...`). A rejected rumble request is logged once per failure streak with SDL's
reason. F1 > Controls > *Sticks, triggers & rumble* > *Test rumble* vibrates for 0.6 s and
shows "Sent to the controller." or "The controller refused rumble: <SDL error>" beside it.

`LM_RUMBLE_LOG=1` logs every game call (`[rumble] game PADControlMotor(chan 0, cmd 1) from
801D7D08`) and every request sent (`[rumble] port 1 rumble -> '<pad>' low=high=32768 for
500 ms (request n, ...): ok`).

Verified with the virtual pad (no hardware): Luigi's hits (`LM_TEST_HIT=2600,200`), a gold
ghost fight (`LM_GHOST_HUNT`, docs/RENDERING.md), and the menu's Test rumble
(`LM_MENU_CLICK="300:open=Controls/Analog;330:Test rumble;420:close"`) all reach the
virtual pad's rumble callback with 32768/32768 and stop with 0/0. With
`LM_VIRTUAL_PAD_RUMBLE_FAIL=3` the first three requests are rejected and the refresh gets
the rumble through 25 ms later.

## Button prompts

F1 > Controls > Ports > **Button prompts** (`[button_prompts] mode`, default `auto`;
`src/recomp/button_prompts.cpp`). The game's button pictures show the symbols of the
controller in use:

- **Automatic**: port 1's gamepad decides. Xbox pads and every pad SDL has no type for
  show Xbox symbols (SDL's standard layout is Xbox's), PlayStation 3/4/5 pads show
  PlayStation symbols, Switch Pro and Joy-Cons show Nintendo symbols. A GameCube controller,
  or no gamepad on port 1 (keyboard only), keeps the game's own pictures.
- **Xbox / PlayStation / Nintendo Switch**: that family's symbols whatever the pad reports,
  for a pad with those markings that SDL does not recognise. With no gamepad on port 1
  they show that family's default layout.
- **GameCube (the game's own)**: nothing is replaced.

Each picture shows the symbol of the input the GameCube control is **bound** to in that
pad's profile (its first gamepad binding), not a fixed layout: binding A to Circle shows
Circle. Stick bindings show the stick, trigger bindings the trigger. Changes of
controller, binding or setting apply at the next frame.

What is replaced (25 textures, the same on the USA and European discs):

| Pictures | Texture | How |
|---|---|---|
| A, B, X, Y, Z, L, R icons | 32x40 I4 | the symbol alone |
| A, B, X, Y, Z, C-stick icons | 32x32 IA4 | the symbol alone |
| Control stick / C-stick icons | 40x40 I4 | the symbol alone |
| File select's "X Button ... Erase" and "Y Button ... Copy" in English, French, German, Spanish, Italian | 240x40 IA4 | the game's own line with the button letter replaced |

How it works:

- Replacements go through Aurora's texture replacement with Dolphin's texture keys (XXH64
  of the texels as stored, size, format; docs/TEXTURE_PACKS.md "How a texture is matched"),
  at 4x the game's size, ranked above every texture pack. Nothing is registered while the
  game's own pictures are shown, so Aurora does exactly what it did before the feature.
- Which textures hold a button, and the button's box, come from Universal Dynamic Input's
  Luigi's Mansion entry (CC0 1.0, NOTICE.md); its Dolphin hashes match the port's.
- The text lines contain game graphics, so none ship with the port: the GXInitTexObj HLE
  hands every 240x40 IA4 texture to `prompts::noteTexture`, which hashes it once and
  decodes the ten known ones. The replacement is that line scaled 4x with the button letter
  cleared (the box, plus the letter's strokes and outline found in it: the box misses a
  texel where the letter touches the next character, as in "X-Knopf" or "Botón X...") and
  the symbol drawn in its place. The first frame a line is on screen it is still the game's.
- The symbols are `data/button_prompts/<xbox|playstation|nintendo>/<SDL input>.png` (128x128,
  copied next to the executable), imported from Universal Dynamic Input's "Text-Outlines"
  style by `tools/button_prompts/import_glyphs.py`.

Not covered: button names written out in the game's text, such as "Use the Control Stick
to change settings." on the options screen (the font draws them), and the Japanese game's
file select lines (other textures; whether its icons match is not checked).

Test aids: `LM_PROMPTS=auto|gamecube|xbox|playstation|nintendo` overrides the setting
(not saved). `LM_PROMPTS_LOG=1` logs each rebuild (`[prompts] PlayStation symbols, 25 of
25 pictures replaced (10 of 10 text lines seen; inputs south west east north ...)`) and
each text line first seen. `LM_PROMPTS_DUMP=<dir>` writes every picture built
(`<family>_<hash>.png`) and the game's text lines (`game_<hash>.png`).

Verified (European disc, Linux): automatic mode with a DualSense (PlayStation), Xbox,
PlayStation and Nintendo forced, and keyboard only (0 pictures replaced). File select
frame dumps show the replaced lines; the 75 pictures built were checked in the dumps.
The icons were not seen on screen in a scripted run (they appear in E. Gadd's lab and on
the Game Boy Horror); their keys come from the same pack as the text lines' keys, which
matched.

## Test aids

- `LM_RUMBLE_LOG=1`: the rumble log above. `LM_VIRTUAL_PAD_RUMBLE_FAIL=<n>`: the virtual
  pad rejects its first n non-zero rumble requests.
- `LM_PAD_LOG=1`: logs every change of each port's status as the game receives it
  (`[pad] port 1 retrace N: err 0 buttons 0100 stick 0,127 C 0,0 L 0 R 180`), the
  port/device assignments, every SDL joystick (and whether it has a gamepad mapping), and
  each assigned pad's SDL mapping string.
- `LM_VIRTUAL_PAD="40:attach,100:south=1,105:south=0,170:lefttrigger=0.9,195:leftx=-1,270:motor=1,280:motor=0,300:detach"`:
  a scripted SDL virtual Xbox 360 pad, timed in `PADRead` calls. It uses raw axis values
  (triggers go from -1 released to 1), and `motor=1|0` calls the game's rumble path on
  port 1. Its rumble output is logged (`virtual pad rumble low .. high ..`). This tests
  assignment, hot-plug, default and custom bindings, shaping and rumble without real
  hardware.
- Scripted input (`--input "600:START*10,1000:A*6"`, `<frame>:<buttons>[*<frames>]`, buttons
  joined with `+`): items prefixed `P2:` (or `P3:`/`P4:`) drive that port instead of port 1,
  e.g. `--input "1000:A,P2:2600:STICKLEFT*200,P2:3000:R*60"`. A port the script uses reads as
  connected for the whole run, so the game sees a pad plugged in (used for the 2-player
  mode, docs/UNUSED_CONTENT.md). With the 2-player "Co-op improvements" the game ignores port 2's
  X, Y and D-pad (player 2 has no Game Boy Horror) and all of port 2 while an event has set
  player 2 aside (hle_pad.cpp).
- `LM_MENU=Controls` opens the menu on this tab. `LM_CONTROLS_TAB=Ports|Bindings|Analog`
  selects a sub-tab (also `LM_MENU_CLICK` `open=Controls/Analog`).
- `LM_CONTROLS_CAPTURE=<keyboard|pad>:<input key>:<1|2>` starts a binding capture when the
  tab opens. This capture has no timeout. For example, `keyboard:a:1` and then pressing K
  binds A to K.

Verified this way: every default keyboard binding (real key events into the window), the
default Xbox layout, a custom pad profile from `settings.ini` (rebinding, unbinding,
inverted Y, 2x sensitivity, rumble off), the dead zone rescale, the trigger click
threshold, hot-plug in and out, F1 during a capture (it cancels and the menu stays open),
and saving to `settings.ini`.

## Known issues

- The Switch 2 NSO GameCube controller (USB 057E:2073) is not always recognised by SDL
  3.4.10 on Windows. On some runs, SDL's HIDAPI driver handles it ("Nintendo GameCube
  Controller", GameCube layout, L/R clicks on `misc3`/`misc4`). On other runs, opening its
  HID interface through libusb fails, and it is only a raw joystick "If_Hid" without a
  gamepad mapping, which Aurora does not use. `LM_PAD_LOG=1` shows which happened. The
  official GameCube adapter (057E:0337) needs the WinUSB driver (Zadig) for SDL to see it.
- Keyboard input is ignored by the game while the F1 window has keyboard focus. This is
  intended: the menu owns input.
