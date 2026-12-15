# Framebuffer text output

The shell's text appears on screen as well as on the serial port. This page
covers how the kernel gets a framebuffer, how text is drawn on it, and how
the boot test checks what is on screen.

## The pieces

| File | Role |
|---|---|
| `drivers/video/framebuffer.c` | Takes the framebuffer from Limine, maps it, fills rectangles |
| `drivers/video/font.c` | The kernel font: 95 glyphs, 5x7 pixels, drawn in the source |
| `drivers/video/text_grid.c` | Character cells, cursor, wrapping and scrolling; no drawing |
| `drivers/video/fb_console.c` | Draws the text grid with the font, and the cursor |
| `kernel/console.c` | Sends each character to the serial port and the screen |

`font.c` and `text_grid.c` do no hardware access, so they are unit tested on
the host. `fb_console.c` joins them to the framebuffer.

## Getting the framebuffer

UEFI firmware leaves the display in a graphics mode whose pixels are
ordinary memory: pixel (x, y) is the 32-bit word at byte
`y * pitch + x * 4`. Limine reports it through a framebuffer request in
`kernel/main.c`.

`framebuffer_init()` accepts only 32-bit pixels with 8-bit red, green and
blue fields, which is what UEFI's graphics output gives in practice, and
reads the field positions from Limine instead of assuming an order. It
turns Limine's address, which is in Limine's direct map, into a physical
address and maps it with `vmm_map_mmio()` (see
[VIRTUAL_MEMORY.md](VIRTUAL_MEMORY.md)). Then it clears the screen to black.

It runs right after the virtual memory setup and before bootloader memory
is reclaimed, because Limine's response lives in that memory. A machine
without a usable framebuffer still boots: the reason is logged and the shell
uses serial only.

```
[fb] 1280x800, 32 bpp: text console of 106x44 cells, 12x18 pixels each
```

1280x800 is the resolution OVMF picks under QEMU; the grid follows from it.

## The font

`font.c` draws every glyph as 7 strings of 5 characters, `#` for a lit pixel
and `.` for a blank one:

```
['A' - FONT_FIRST] = {
    ".###.",
    "#...#",
    "#...#",
    "#####",
    "#...#",
    "#...#",
    "#...#",
},
```

The glyphs were drawn for this project. `font_glyph_row()` turns a row into
5 bits, leftmost pixel in bit 4. Characters outside printable ASCII
(0x20-0x7e) are drawn as a box.

`tests/unit/test_font.c` checks that every row is 5 characters of `#` and
`.`, that only the space is blank, that no two glyphs are the same, and the
bit order. Drawing `O` the same as `0` on purpose made it fail.

## The text grid

`text_grid.c` keeps the characters, one byte per cell, and the cursor. It
does not draw: after storing a character it asks its owner to draw that
cell, and after a scroll it asks for a full redraw. It handles:

- **Printable characters:** stored at the cursor, which moves right.
- **Deferred wrap:** after the last column the cursor waits past the edge,
  and only the next character starts a new line. A line exactly as wide as
  the screen, then `\n`, does not leave a blank line. Most terminals work
  this way.
- **`\n`, `\r` and `\t`:** start of the next line; start of this line;
  spaces up to the next multiple of 8 columns.
- **`\b`:** moves the cursor left without erasing; the shell erases with
  `\b \b`. At the start of a line it moves to the end of the line above, so
  erasing works back across a wrapped line.
- **Scrolling:** moving below the last row moves every row up and clears
  the last one.

`tests/unit/test_text_grid.c` plays the owner. It keeps its own "screen"
built only from the draw and redraw requests, and after every character
checks that it matches the grid. That catches a change the grid forgot to
report. Removing the redraw after a scroll caused 19981 failures; wrapping
right away instead of deferring caused 5.

## Drawing

`fb_console.c` draws each glyph at twice its size in a 12x18 pixel cell: 5
glyph columns plus one blank, 7 glyph rows plus one blank above and below,
each doubled. Text is light gray (`0xd0d0d0`) on black.

The cursor is a bar in the blank row under the glyph, so it never covers a
character. It moves after every character. While a wrap is pending the
cursor is past the last column, and no bar is drawn.

A scroll redraws every cell from the grid. The framebuffer is never read
back, since reads from video memory are slow on real hardware.

## The console

`kernel/console.c` writes each character to the serial port and, once
`fb_console_init()` has succeeded, to the screen. The shell writes only
through it, so the serial log stays a complete record of a session and the
screen shows the same text.

Boot messages still go to the serial port only. Most of them come before
the framebuffer is mapped.

## Verification

`make test` checks the screen after typing the shell session (see
[TESTING.md](TESTING.md)):

1. It asks the QEMU monitor for a `screendump`, a PPM image of the display.
2. `tests/integration/screen_text.py` parses `font.c`, renders every glyph
   the way the console draws it, and reads each cell of the image by exact
   pixel match. A cell that matches no glyph is an error, not a guess.
3. The text must equal the serial output from the shell banner on, laid
   out as the console wraps it, followed by the prompt the shell is waiting
   at. The session is long enough to scroll the 44-row screen by one row,
   so the banner must have gone off the top.
4. Exactly one cursor bar must be drawn, right after that prompt.

Each of these deliberate breakages made the test fail:

| Breakage | Failure |
|---|---|
| Glyphs drawn one row too high | `cell (0, 0) matches no glyph` |
| Backspace not passed to the screen | `screen row 8 is 'aureon> echo Hellp o, World!'` |
| The cursor never moved | `the cursor is at None` |
| No redraw after a scroll | `screen row 0 is "[shell] AUREON OS shell; ..."` |

## Known limitations

- **Uncached.** The framebuffer is mapped uncached, like device registers.
  Write-combining would make drawing much faster on real hardware, but it
  needs the PAT set up.
- **Full redraw on scroll.** Every cell is redrawn, over a million pixel
  writes at 1280x800. That is fast enough under QEMU, but copying rows would
  be cheaper.
- **No colors or escape sequences.** Text is one color, and ANSI escape
  sequences would be drawn as boxes.
- **Boot log and panics are serial only.** A panic is not shown on screen
  yet.
- **One framebuffer, fixed scale.** Only Limine's first framebuffer is used,
  always at twice the glyph size.
