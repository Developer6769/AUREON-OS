#!/usr/bin/env python3
"""Write lib/font/fonts.c: the outlines of printable ASCII from TrueType fonts.

    make_fonts.py REGULAR.ttf SEMIBOLD.ttf MONO.ttf > lib/font/fonts.c

Only needed to change the fonts: fonts.c is kept in the repository. Needs
fontTools (pip install fonttools). The fonts are Selawik 1.01 (selawk.ttf,
selawksb.ttf) and Cascadia Mono 2407.24 (static/CascadiaMono-Regular.ttf).
"""

import sys

from fontTools.ttLib import TTFont

FIRST, LAST = 0x20, 0x7E
ON, END = 1, 2


def contours(glyphs, name):
    """Each contour as (x, y, on the curve), starting with one that is, and
    with the points between two that are not, which TrueType leaves out."""
    coordinates, ends, flags = glyphs[name].getCoordinates(glyphs)
    start = 0
    for end in ends:
        points = [(x, y, flags[start + i] & 1)
                  for i, (x, y) in enumerate(coordinates[start:end + 1])]
        start = end + 1
        full = []
        for i, point in enumerate(points):
            before = points[i - 1]
            if not point[2] and not before[2]:
                full.append(((before[0] + point[0]) // 2, (before[1] + point[1]) // 2, 1))
            full.append(point)
        first = next(i for i, point in enumerate(full) if point[2])
        yield full[first:] + full[:first]


def write_font(name, path):
    font = TTFont(path)
    glyphs, names = font["glyf"], font.getBestCmap()
    points, table = [], []
    for code in range(FIRST, LAST + 1):
        at = len(points)
        for contour in contours(glyphs, names[code]):
            for i, (x, y, on) in enumerate(contour):
                last = i == len(contour) - 1
                points.append((x, y, (ON if on else 0) | (END if last else 0)))
        table.append((at, len(points) - at, font["hmtx"][names[code]][0]))
    print(f"static const struct font_point {name}_points[] = {{")
    for i in range(0, len(points), 6):
        print("    " + " ".join(f"{{{x}, {y}, {f}}}," for x, y, f in points[i:i + 6]))
    print("};")
    print(f"static const struct font_glyph {name}_glyphs[FONT_CHARS] = {{")
    for i in range(0, len(table), 6):
        print("    " + " ".join(f"{{{a}, {n}, {w}}}," for a, n, w in table[i:i + 6]))
    print("};")
    # Selawik's own numbers leave out the ends of g, j and |.
    ascent = max(font["hhea"].ascent, max(y for _, y, _ in points))
    descent = max(-font["hhea"].descent, -min(y for _, y, _ in points))
    head = (f"{font['head'].unitsPerEm}, {ascent}, {descent}, "
            f"{name}_points, {name}_glyphs")
    print(f"const struct font {name} = {{{head}, 0}};\n")
    return head


print("""/*
 * lib/font/fonts.c - The outlines of the fonts. Written by tools/make_fonts.py;
 * do not edit.
 *
 * Derived from Selawik, Copyright 2015 Microsoft Corporation, and Cascadia
 * Mono, Copyright 2019 Microsoft Corporation, under the SIL Open Font License
 * 1.1 (lib/font/OFL.txt), as this file is.
 */
#include "lib/font/font.h"

/* clang-format off */
""")
heads = {}
for font_name, font_path in zip(("font_ui", "font_ui_bold", "font_mono"), sys.argv[1:], strict=True):
    heads[font_name] = write_font(font_name, font_path)
for font_name in ("font_ui", "font_ui_bold"):
    print(f"const struct font {font_name}_italic = {{{heads[font_name]}, 50}};")
