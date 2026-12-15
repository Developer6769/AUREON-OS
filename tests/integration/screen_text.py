"""Read the text the kernel's framebuffer console shows, from a screenshot.

The console (drivers/video/fb_console.c) draws each character from the
kernel font (drivers/video/font.c) at FB_CONSOLE_SCALE times its size, in a
cell with one blank column on the right and a blank row above and below the
glyph; the cursor is a bar in the bottom blank row. This module parses the
same font.c, renders every glyph the way the console does, and recognizes a
cell only if its pixels match one exactly, so a wrongly drawn pixel shows up
as an unrecognized cell rather than a plausible guess.
"""

from __future__ import annotations

import ast
import re
from dataclasses import dataclass
from pathlib import Path

GLYPH_WIDTH = 5
GLYPH_HEIGHT = 7
SCALE = 2
CELL_WIDTH = (GLYPH_WIDTH + 1) * SCALE
CELL_HEIGHT = (GLYPH_HEIGHT + 2) * SCALE
# The cursor bar: the bottom SCALE rows of a cell, all but the last SCALE
# columns (see draw_cursor_bar in fb_console.c).
CURSOR_TOP = CELL_HEIGHT - SCALE
CURSOR_WIDTH = CELL_WIDTH - SCALE

# A pixel is lit when any channel is brighter than this; the console draws
# light gray (0xd0) on black.
LIT_THRESHOLD = 0x80

UNRECOGNIZED = "�"

_GLYPH = re.compile(
    r"\[('(?:\\.|[^'\\])') - FONT_FIRST\] = \{\s*((?:\"[.#]{5}\",\s*){7})\}")
_FALLBACK = re.compile(r"fallback\[FONT_GLYPH_HEIGHT\] = \{\s*((?:\"[.#]{5}\",\s*){7})\}")
_ROW = re.compile(r"\"([.#]{5})\"")


def parse_font(font_c: Path) -> tuple[dict[str, list[str]], list[str]]:
    """The glyphs in font.c, as {character: 7 rows of '#'/'.'}, and the
    fallback glyph drawn for characters outside the font."""
    text = font_c.read_text(encoding="utf-8")
    glyphs = {}
    for literal, rows in _GLYPH.findall(text):
        glyphs[ast.literal_eval(literal)] = _ROW.findall(rows)
    fallback = _ROW.findall(_FALLBACK.search(text).group(1))
    if len(glyphs) != 0x7f - 0x20:
        raise ValueError(f"expected 95 glyphs in {font_c}, parsed {len(glyphs)}")
    return glyphs, fallback


def render_cell(rows: list[str]) -> tuple[bool, ...]:
    """The lit pixels of a cell showing the glyph `rows`, cursor area
    excluded, in row-major order."""
    pixels = []
    for y in range(CURSOR_TOP):
        glyph_row = y // SCALE - 1
        for x in range(CELL_WIDTH):
            glyph_column = x // SCALE
            pixels.append(0 <= glyph_row < GLYPH_HEIGHT and glyph_column < GLYPH_WIDTH
                          and rows[glyph_row][glyph_column] == "#")
    return tuple(pixels)


@dataclass
class Image:
    width: int
    height: int
    rgb: bytes

    def color(self, x: int, y: int) -> tuple[int, int, int]:
        offset = (y * self.width + x) * 3
        return tuple(self.rgb[offset:offset + 3])

    def lit(self, x: int, y: int) -> bool:
        return max(self.color(x, y)) > LIT_THRESHOLD


def read_ppm(path: Path) -> Image:
    """A binary PPM (P6) with 8-bit channels, as QEMU's `screendump` writes."""
    data = path.read_bytes()
    fields = []
    position = 0
    while len(fields) < 4:
        while data[position:position + 1].isspace():
            position += 1
        if data[position:position + 1] == b"#":
            position = data.index(b"\n", position) + 1
            continue
        end = position
        while not data[end:end + 1].isspace():
            end += 1
        fields.append(data[position:end])
        position = end
    position += 1  # the single whitespace byte before the pixels
    if fields[0] != b"P6" or fields[3] != b"255":
        raise ValueError(f"{path}: not an 8-bit binary PPM")
    width, height = int(fields[1]), int(fields[2])
    rgb = data[position:position + width * height * 3]
    if len(rgb) != width * height * 3:
        raise ValueError(f"{path}: truncated pixel data")
    return Image(width, height, rgb)


@dataclass
class Screen:
    rows: list[str]  # each exactly `columns` characters
    # The color of each cell's lit pixels, row by row; None for a blank cell.
    colors: list[list[tuple[int, int, int] | None]]
    cursor: tuple[int, int] | None  # (column, row) of the cursor bar
    problems: list[str]  # anything that does not look like the console


def cell_color(image: Image, left: int, top: int, problems: list[str], column: int,
               row: int) -> tuple[int, int, int] | None:
    """The one color of the lit pixels in a cell's glyph area, or None if
    none are lit. Text of one cell is drawn in a single color."""
    colors = {image.color(left + x, top + y)
              for y in range(CURSOR_TOP) for x in range(CELL_WIDTH)
              if image.lit(left + x, top + y)}
    if len(colors) > 1:
        problems.append(f"cell ({column}, {row}) mixes colors {sorted(colors)}")
    return next(iter(colors)) if colors else None


def read_cells(image: Image, left: int, top: int, count: int, font_c: Path) -> str:
    """The characters in a row of `count` cells from pixel (left, top), as
    read_screen recognizes them; UNRECOGNIZED for any cell that matches no
    glyph. For text outside the grid, such as the title bar."""
    glyphs, _fallback = parse_font(font_c)
    by_pixels = {render_cell(glyph): c for c, glyph in glyphs.items()}
    text = []
    for column in range(count):
        x0 = left + column * CELL_WIDTH
        pixels = tuple(image.lit(x0 + x, top + y)
                       for y in range(CURSOR_TOP) for x in range(CELL_WIDTH))
        text.append(by_pixels.get(pixels, UNRECOGNIZED))
    return "".join(text)


def read_screen(image: Image, columns: int, rows: int, font_c: Path, origin_x: int = 0,
                origin_y: int = 0) -> Screen:
    glyphs, fallback = parse_font(font_c)
    by_pixels = {render_cell(glyph): c for c, glyph in glyphs.items()}
    fallback_pixels = render_cell(fallback)
    problems = []
    if (image.width < origin_x + columns * CELL_WIDTH
            or image.height < origin_y + rows * CELL_HEIGHT):
        problems.append(f"screenshot is {image.width}x{image.height}, too small for "
                        f"{columns}x{rows} cells")
        return Screen([], [], None, problems)

    text_rows = []
    color_rows = []
    cursors = []
    for row in range(rows):
        text = []
        colors = []
        for column in range(columns):
            left, top = origin_x + column * CELL_WIDTH, origin_y + row * CELL_HEIGHT
            pixels = tuple(image.lit(left + x, top + y)
                           for y in range(CURSOR_TOP) for x in range(CELL_WIDTH))
            c = by_pixels.get(pixels)
            if c is None:
                c = UNRECOGNIZED
                kind = "the fallback box" if pixels == fallback_pixels else "no glyph"
                problems.append(f"cell ({column}, {row}) matches {kind}")
            text.append(c)
            colors.append(cell_color(image, left, top, problems, column, row))
            bar = [image.lit(left + x, top + y)
                   for y in range(CURSOR_TOP, CELL_HEIGHT) for x in range(CELL_WIDTH)]
            expected_bar = [x < CURSOR_WIDTH
                            for _y in range(CURSOR_TOP, CELL_HEIGHT) for x in range(CELL_WIDTH)]
            if bar == expected_bar:
                cursors.append((column, row))
            elif any(bar):
                problems.append(f"cell ({column}, {row}) has stray pixels in its cursor row")
        text_rows.append("".join(text))
        color_rows.append(colors)
    if len(cursors) > 1:
        problems.append(f"{len(cursors)} cursor bars drawn: {cursors}")
    return Screen(text_rows, color_rows, cursors[0] if len(cursors) == 1 else None, problems)


def wrap_lines(lines: list[str], columns: int) -> list[str]:
    """The screen rows that `lines` take up on a console `columns` wide, with
    deferred wrapping: a line exactly `columns` long takes a single row."""
    rows = []
    for line in lines:
        if line == "":
            rows.append("")
            continue
        for start in range(0, len(line), columns):
            rows.append(line[start:start + columns])
    return rows
