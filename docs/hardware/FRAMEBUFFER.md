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
| `kernel/ui/console.c` | Sends each character to the serial port and the screen |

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
[VIRTUAL_MEMORY.md](../memory/VIRTUAL_MEMORY.md)).

It runs right after the virtual memory setup and before bootloader memory
is reclaimed, because Limine's response lives in that memory. A machine
without a usable framebuffer still boots: the reason is logged and the shell
uses the serial port only.

```
[fb] 1280x800, 32 bpp: text console of 104x41 cells, 12x18 pixels each, at (12, 36)
```

1280x800 is the resolution OVMF picks under QEMU; the grid follows from it.

## Layout

The console fills the screen with a dark blue-gray background
(`0x141822`) and draws:

- **A title bar**, 28 pixels high (`FB_CONSOLE_TITLE_HEIGHT`), in
  `0x222e44` with a 2-pixel blue accent line (`0x60b0ff`) along its bottom.
  The OS's name and version are at its left; once the shell runs, the date
  and time from the CMOS clock are at its right, redrawn each second while
  the shell waits for a key. `fb_console_set_title()` sets either side.
- **The text grid**, 8 pixels below the bar, with 12-pixel margins left,
  right and below (`FB_CONSOLE_GAP`, `FB_CONSOLE_MARGIN`). The `[fb]` line
  gives its top left pixel. At 1280x800 that leaves 104x41 cells.

The title's characters use the grid's cells, so they line up with its
columns: the boot test reads them back the same way as the grid.

## Scrollback

The text grid keeps the last 500 rows that scrolled off the top
(`FB_CONSOLE_SCROLLBACK_ROWS`) in a ring. PageUp and PageDown move the view
back and forward half a screen over them, stopping at the oldest row and at
the bottom; no cursor is drawn while the view is moved back. The next
character written returns the view to the bottom, and a clear empties the
ring. The ring takes 104 KiB of heap at 1280x800; without the memory the
console works without it.

Unit tests (`test_scrollback`, `test_random_scrollback` in
`tests/unit/test_text_grid.c`) check the ring, the clamping and that every
view change is redrawn; keeping no rows caused 15 failures. The boot test
presses PageUp twice, PageDown once and PageUp again mid-session and
checks the screen against the serial log replayed with the same limits;
with the keys doing nothing it fails.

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
- **Attributes:** each cell also has an attribute byte, which the console
  uses for its color. A character takes the current attribute when stored
  and keeps it when the grid scrolls.

`tests/unit/test_text_grid.c` plays the owner. It keeps its own "screen"
built only from the draw and redraw requests, and after every character
checks that it matches the grid. That catches a change the grid forgot to
report. Removing the redraw after a scroll caused 19981 failures; wrapping
right away instead of deferring caused 5.

## Drawing

`fb_console.c` draws each glyph at twice its size in a 12x18 pixel cell: 5
glyph columns plus one blank, 7 glyph rows plus one blank above and below,
each doubled, on black. The console picks the color (see below).

The cursor is a bar in the blank row under the glyph, so it never covers a
character. It moves after every character. While a wrap is pending the
cursor is past the last column, and no bar is drawn.

A scroll redraws every cell from the grid. The framebuffer is never read
back, since reads from video memory are slow on real hardware.

## The console

`kernel/ui/console.c` writes each character to the serial port and, once
`fb_console_init()` has succeeded, to the screen. All kernel messages go
through it: the boot log from the `[fb]` line on, the shell, exception
reports and panics. Messages from before the framebuffer is mapped reach
the serial port only. The serial log stays the complete record.

## Colors

The console chooses each character's color as it writes it; the serial
output has no colors.

| Color | Used for |
|-------|----------|
| Red `0xff5050` | Everything after `console_set_alert(true)`: exception reports and panics |
| Green `0x60e080` | The shell's prompt, `aureon> `, also when Tab completion draws it again |
| Blue `0x60b0ff` | The tag that starts a kernel message, such as `[pci]`: a `[` at the start of a line, through the next `]` (`lib/text/line_style.c`) |
| Light gray `0xd0d0d0` | Everything else |

The boot test checks the color of every character on screen against these
rules. Drawing tags gray made the fault cases fail, whose last screen still
shows the boot log; not coloring the redrawn prompt made the normal case
fail. The rule for tags is unit-tested in `tests/unit/test_line_style.c`.

## Fatal errors on screen

An exception report and a panic call `console_set_alert(true)` first, so
they are drawn in red (`0xff5050`); the serial output is unchanged. A
divide error, for example, ends the screen like this, with every
`[exception]` and `[panic]` line in red:

```
[selftest] triggering fault-de

[exception] #DE Divide Error (vector 0x00)
[exception] error=0x0000000000000000
[exception] rip=0xffffffff80002476 cs=0x0000000000000008 rflags=0x0000000000000046
...
[exception] r13=0x0000000000000000 r14=0xffffffff8000a128 r15=0x0000000000000000

[panic] KERNEL PANIC: unhandled CPU exception
[panic] system halted
```

The color is stored per cell, in the text grid's attribute byte, and moves
with the text when it scrolls. A scroll during a report leaves the gray
lines above it gray.

### A fault in the drawing code

If drawing itself faults, the exception report goes back into the console
that just faulted. `fb_console_putc()` counts how many calls are running:

- **One nested call is allowed.** On one CPU a nested call can only come
  from an exception or interrupt inside a draw, and the grid stays in bounds
  however a draw is interrupted. This is how a report of a fault elsewhere
  in the drawing path still reaches the screen.
- **A call two deep gives up the screen.** If the nested call faults too,
  the report of that fault finds the console two calls deep. The console
  marks itself unavailable and returns, so that report and the panic go to
  the serial port only.

The `fb-fault` self-test case checks this. It points the framebuffer at an
unmapped address and prints. The serial port gets the first character, one
complete `#PF` report (error `0x2`: write to a page not present) and the
panic. The screen still shows the log up to the start of the case. With the
depth limit removed on purpose, no report reached the serial port at all
and the test timed out.

## Verification

`make test` and `make test-faults` check the screen at the end of every
boot (see [TESTING.md](../TESTING.md)):

1. They ask the QEMU monitor for a `screendump`, a PPM image of the
   display.
2. `tests/integration/screen_text.py` parses `font.c`, renders every glyph
   the way the console draws it, and reads each cell of the image by exact
   pixel match. A cell that matches no glyph, or that mixes colors, is an
   error, not a guess.
3. The text must equal the end of the serial output from the `[fb]` line
   on, laid out as the console wraps and scrolls it. It must end with the
   shell prompt in a normal boot and with the panic in the fault cases. In
   a normal boot the output scrolls well past the 41 rows, so the top of
   the log must have gone off the screen.
4. Exactly one cursor bar must be drawn: after the prompt, or at the start
   of the line after the panic.
5. Lines starting with `[exception]` or `[panic]` must be red, and all
   other text light gray.

Each of these deliberate breakages made the test fail:

| Breakage | Failure |
|---|---|
| Glyphs drawn one row too high | `cell (0, 0) matches no glyph` |
| Backspace not passed to the screen | `screen row 8 is 'aureon> echo Hellp o, World!'` |
| The cursor never moved | `the cursor is at None` |
| No redraw after a scroll | `screen row 0 is "[shell] AUREON OS shell; ..."` |
| A panic drawn in gray | `screen row 10 ('[panic] KERNEL PANIC: kfree: double free') is drawn in [(208, 208, 208)]` |
| An exception report drawn in gray | `screen row 10 ('[exception] #DE Divide Error (vector 0x00)') is drawn in ...` |
| A panic written to serial only | `the screen has 9 rows of text, serial says 12` |

(The row numbers in the first four failures come from before the boot log
was shown on screen.)

## Known limitations

- **Uncached.** The framebuffer is mapped uncached, like device registers.
  Write-combining would make drawing much faster on real hardware, but it
  needs the PAT set up.
- **Full redraw on scroll.** Every cell is redrawn, over a million pixel
  writes at 1280x800. That is fast enough under QEMU, but copying rows would
  be cheaper.
- **Two colors, no escape sequences.** Text is light gray or red. ANSI
  escape sequences would be drawn as boxes.
- **No early boot log on screen.** Messages from before the framebuffer is
  mapped are not replayed onto it.
- **One CPU.** The re-entry count assumes a single CPU; with more, the
  console needs a lock, and a panic must stop the other CPUs drawing.
- **One framebuffer, fixed scale.** Only Limine's first framebuffer is used,
  always at twice the glyph size.
