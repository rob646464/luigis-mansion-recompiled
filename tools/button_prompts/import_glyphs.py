"""Imports the controller button icons used by src/recomp/button_prompts.cpp.

Source: Universal Dynamic Input by Venomalia and contributors (CC0 1.0),
https://github.com/Venomalia/UniversalDynamicInput, "Text-Outlines" style.
Writes data/button_prompts/<family>/<input>.png at 128x128, named after the SDL gamepad
input they show (kButtonIds / kAxisIds in src/recomp/controls.cpp).

Usage: python tools/button_prompts/import_glyphs.py <UniversalDynamicInput checkout>
Needs Pillow.
"""
import pathlib
import sys

from PIL import Image

SIZE = 128

# SDL input id -> source file name, per family. Face buttons are SDL positions
# (south/east/west/north), so each family names the symbol printed at that position.
FAMILIES = {
    "xbox": ("XBOX ONE", {
        "south": "Button A", "east": "Button B", "west": "Button X", "north": "Button Y",
        "back": "Back", "start": "Start", "leftstick": "Thumb L", "rightstick": "Thumb R",
        "leftshoulder": "Shoulder L", "rightshoulder": "Shoulder R",
        "lefttrigger": "Trigger L", "righttrigger": "Trigger R",
        "dpup": "Pad N", "dpdown": "Pad S", "dpleft": "Pad W", "dpright": "Pad E",
        "left_stick": "Left Stick", "right_stick": "Right Stick",
    }),
    "playstation": ("DualShock4", {
        "south": "Cross", "east": "Circle", "west": "Square", "north": "Triangle",
        "back": "Share", "start": "Options", "leftstick": "L3", "rightstick": "R3",
        "leftshoulder": "L1", "rightshoulder": "R1",
        "lefttrigger": "L2", "righttrigger": "R2",
        "dpup": "Pad N", "dpdown": "Pad S", "dpleft": "Pad W", "dpright": "Pad E",
        "left_stick": "Left Stick", "right_stick": "Right Stick",
    }),
    "nintendo": ("Switch_Pro Controller", {
        "south": "Button B", "east": "Button A", "west": "Button Y", "north": "Button X",
        "back": "Button -", "start": "Button +", "leftstick": "Thumb L", "rightstick": "Thumb R",
        "leftshoulder": "L", "rightshoulder": "R",
        "lefttrigger": "ZL", "righttrigger": "ZR",
        "dpup": "Pad N", "dpdown": "Pad S", "dpleft": "Pad W", "dpright": "Pad E",
        "left_stick": "Left Stick", "right_stick": "Right Stick",
    }),
}


def main() -> None:
    src = pathlib.Path(sys.argv[1]) / "#DefaultDevices"
    out = pathlib.Path(__file__).resolve().parents[2] / "data" / "button_prompts"
    for family, (folder, names) in FAMILIES.items():
        dest = out / family
        dest.mkdir(parents=True, exist_ok=True)
        for sdl_id, name in names.items():
            img = Image.open(src / folder / "Text-Outlines" / f"{name}.png").convert("RGBA")
            img.thumbnail((SIZE, SIZE), Image.LANCZOS)
            canvas = Image.new("RGBA", (SIZE, SIZE))
            canvas.alpha_composite(img, ((SIZE - img.width) // 2, (SIZE - img.height) // 2))
            canvas.save(dest / f"{sdl_id}.png", optimize=True)
    print(f"wrote {sum(len(n) for _, n in FAMILIES.values())} icons to {out}")


if __name__ == "__main__":
    main()
