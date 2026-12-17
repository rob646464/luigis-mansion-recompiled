# Mods

Mods replace files of the game: translations, textures, models, sounds, texts. They are read from
the data folder and never change your disc image. Nothing is patched while all mods are off.

## Installing a mod

F1 > **Mods** (or the setup screen) > **Add mod...** and pick the `.zip` or `.xdelta` file, then
**Restart now**. Or press **Open mods folder**, copy the mod there and press **Refresh**; mods found
that way start switched off. To remove a mod, delete it from the folder.

The folder is `%APPDATA%\Luigi's Mansion Recompiled\mods` (Linux:
`~/.local/share/Luigi's Mansion Recompiled/mods`; portable mode: `<program folder>/portable/mods`).

- **Order:** where two mods change the same thing, the upper one wins. "conflicts" under the list
  says which mod each of those files comes from (exact for a patch once the game has started with it).
- **Versions:** a mod for another release of the game (USA, European, Japanese) is greyed out.
- **Problems:** a mod that cannot be used is switched off, the list says why, and the game starts
  without it. After a crash with mods on, the next start offers **Start without mods**.
- **Saves** are shared with the unmodded game.

## Making a mod

A mod is one folder, one `.zip` of such a folder, or a single `.xdelta` file. Give the files the same
paths as on the disc, with or without `files/` in front (upper and lower case do not matter):

```
My mod/
  mod.ini                                        optional
  files/Iwamoto/map2/room_02.arc                 a whole file of the disc
  files/Event/event50.szp/message/message50.csv  one file inside an archive
```

- **Files inside archives** (`.szp`, `.arc`): name a folder after the archive and put only the changed
  files in it, under their path inside the archive (its root folder's name is left out). The rest
  stays as on the disc, so several mods can change the same archive.
- **Only existing files** can be replaced. Files that are not on the disc are ignored; a mod with none
  that are is refused. Loose files next to `files/` (a readme, pictures) are ignored.
- **Several releases:** put files for one release into a `GLME01/` (USA), `GLMP01/` (European) or
  `GLMJ01/` (Japanese) folder; files outside are for all of them.
- **`.xdelta`:** a patch of the whole unmodified disc image, one per mod. Each patch is applied to the
  original disc by itself; then the changed files are layered in the order of the list. Patches need
  checksums (the default) and no secondary compression (`-S none`).
- **`main.dol`** (or `sys/main.dol`): the changed program file, same size and layout. Changed data
  (texts, tables) is layered byte by byte.
- **Texts:** lines wider than the message box are wrapped or get narrower letters. The game's own
  lines are never touched.
- **Texture packs** for Dolphin (`tex1_...` files) are not mods: they go into the texture pack folder
  ([TEXTURE_PACKS.md](TEXTURE_PACKS.md)).

`mod.ini`, every line optional:

```ini
name = Blue foyer
author = Your name
version = 1.0
description = The foyer in blue.
link = https://example.com/my-mod
games = GLME01, GLMP01
```

`games` takes the IDs above or USA, EUR, JPN; without it the mod is for every release. `link` is
http(s) only, shown as text and opened only on a click.

Do not share files of the game itself: an `.xdelta` holds only differences, replacement files should
be your own work.

### Mods that change the game's code (experimental)

This port does not run the program on the disc; it translates it into a program for your computer. A
mod whose `main.dol` changes code is therefore compiled at the first start with it (about 20 seconds).
The list then marks it
"experimental". It is accepted only if the changes stay inside the game's own functions. Refused, with a message:

- changes to system functions (disc, sound, graphics, controllers), which this port replaces;
- changes to functions this port's own features change or rely on, or that call those;
- new code outside the existing functions (so most Gecko code handlers and code caves), and jumps
  into the middle of another function;
- changed jump tables and unknown instructions;
- two mods that change the same function.

About three quarters of the game's code can be changed. A code mod can still crash the game.

### Limits

Zips: 20000 files, 256 MB per file, 1 GB in total, no password, no zip64, no links. Absolute paths,
`..` and links that leave the mod are refused. Programs and scripts in a mod are never run or loaded.

## How it works

- `src/port/mods.cpp` reads the folder, `mod.ini` and `mods.ini` (order and switches, next to
  `settings.ini`); `src/port/zip.cpp` is our own checked zip reader, `src/port/vcdiff.cpp` the patch
  reader (RFC 3284; windows are decoded on demand, so no patched image is ever written).
- `src/setup/mods_build.cpp` builds `<data folder>/mods_cache` when the list changes: `overlay/` (the
  changed files, the changed bytes of `main.dol`, a manifest with hashes checked at every start),
  `hidden_mansion/` (those overlays again, if a mod changes a file they are made from), `module/` (the
  game module, if code changed), `changes/` (what each mod changes). The key covers the mods, their
  order, the discs and the program version.
- In the game (`src/recomp/mods.cpp`) changed files are served instead of the disc's; leftover rooms,
  unused content and the Hidden Mansion overlay win over them (`hle_dvd.cpp`). `main.dol` data is
  written to memory after the program is loaded. `src/recomp/text_fit.cpp` fits wide lines, only when
  a mod changes texts: limits 396.5 units (normal box) and 354.5 (Game Boy Horror calls), at least the
  widest line on any of the three discs. `LM_TEXT_FIT_LOG=1` lists the lines it changes.
- Code changes: `lmrc::checkCodeChanges` (`src/recompiler/recompiler.cpp`).
- `--mod <file>` adds a mod and switches it on. `[mods]` log lines list every mod and what it changed.

### The Brazilian Portuguese translation

JumpmanClub Brasil's patch v1.0 (https://www.jumpmanclubbrasil.com.br/post/luigi-mansion-gamecube) is an
ordinary `.xdelta` mod for the USA release. It is not shipped, and none of its text is in this
repository. The port knows its hash, so the list shows its name and credits, and offers **Accented
letters** (on by default): an addition of this port, not of the team, because the game's font has no
accents and the texts are written without them. `src/setup/translation_accents.cpp` draws the 24 letters
from the font's own over kanji the USA game never uses; `translation_accents.inc` holds positions,
letters and a CRC-32 per message, no text. A message that does not match is left alone.

Not translated by the patch: room names, the pause menu, the Game Boy Horror's item page, the mid-game
save screen, "PRESS START!". A disc image the player patched themselves is recognised
(`port::dol::translatedDol`) and runs as a USA disc, with the disc check's "modified" warning.
