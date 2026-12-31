#!/usr/bin/env python3
"""Draws the Switch buttons shown in place of the Wii ones and writes runtime/nWiiRuntime/src/hle/button_icons.h.

Own drawings, nothing from the game. Needs Pillow and a bold sans font.   make_icons.py [preview.png]
The letters are the buttons of platform/switch/switch_input.cpp: change both together."""
import subprocess
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

OUT = Path(__file__).resolve().parents[2] / "runtime/nWiiRuntime/src/hle/button_icons.h"
# index in the game's picture font, button of the Wii, letter, round or shoulder button
ICONS = [(2, "A", "L", False), (3, "B", "ZL", False), (7, "1", "X", True), (8, "2", "A", True)]
LOOSE = ("2", "A", 40)  # the same button as a loose picture, os_2btn_00.tpl
K = 8  # drawn 8 times larger, then reduced


def draw(text, is_round, font, side=32):
    size = 32 * K
    shape = Image.new("L", (size, size))
    inner = Image.new("L", (size, size))
    outer_box = (2, 2, 30, 30) if is_round else (1, 6, 31, 26)
    for im, grow in ((shape, 0), (inner, 2)):
        box = [v * K for v in (outer_box[0] + grow, outer_box[1] + grow, outer_box[2] - grow, outer_box[3] - grow)]
        d = ImageDraw.Draw(im)
        d.ellipse(box, fill=255) if is_round else d.rounded_rectangle(box, radius=(7 - grow // 2) * K, fill=255)
    face = Image.linear_gradient("L").resize((size, size)).point(lambda v: 250 - v * 60 // 255)
    icon = Image.new("L", (size, size), 16)
    icon.paste(face, mask=inner)
    ImageDraw.Draw(icon).text((size // 2, size // 2), text, font=ImageFont.truetype(font, (18 if is_round else 15) * K), fill=36, anchor="mm")
    return icon.resize((side, side), Image.LANCZOS), shape.resize((side, side), Image.LANCZOS)


def rgb5a3(grey, alpha):
    if alpha >= 240:
        v = grey * 31 // 255
        return 0x8000 | v << 10 | v << 5 | v
    v = grey * 15 // 255
    return (alpha * 7 // 255) << 12 | v << 8 | v << 4 | v


def main():
    font = subprocess.run(["fc-match", "-f", "%{file}", "sans:bold"], capture_output=True, text=True, check=True).stdout
    lines = ["// Made by tools/button_icons/make_icons.py: the Switch buttons shown in place of the Wii ones. Own drawings.",
             "#pragma once", "#include <cstdint>", "namespace nwii::runtime {",
             "struct ButtonIcon { int glyph; uint16_t px[32 * 32]; };  // glyph: index in the picture font; px: RGB5A3, by rows",
             "inline constexpr ButtonIcon kButtonIcons[] = {"]
    preview = Image.new("RGB", (4 * 136, 136), (60, 90, 140))
    for n, (glyph, wii, text, is_round) in enumerate(ICONS):
        grey, alpha = draw(text, is_round, font)
        px = [rgb5a3(g, a) for g, a in zip(grey.tobytes(), alpha.tobytes())]
        lines.append(f"  {{{glyph}, {{  // {wii} -> {text}")
        lines += ["    " + ",".join(f"0x{v:x}" for v in px[i:i + 32]) + "," for i in range(0, 1024, 32)]
        lines.append("  }},")
        preview.paste(grey.convert("RGB").resize((128, 128)), (n * 136 + 4, 4), alpha.resize((128, 128)))
    wii, text, side = LOOSE
    grey, alpha = draw(text, True, font, side)
    px = [rgb5a3(g, a) for g, a in zip(grey.tobytes(), alpha.tobytes())]
    lines += ["};", f"inline constexpr uint16_t kButtonLoose[{side} * {side}] = {{  // {wii} -> {text}"]
    lines += ["  " + ",".join(f"0x{v:x}" for v in px[i:i + side]) + "," for i in range(0, side * side, side)]
    OUT.write_text("\n".join(lines + ["};", "}  // namespace nwii::runtime", ""]))
    if len(sys.argv) > 1:
        preview.save(sys.argv[1])


main()
