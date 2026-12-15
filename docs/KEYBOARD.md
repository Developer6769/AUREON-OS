# Keyboard

Milestone 0.6 gives the kernel its first input: the PS/2 keyboard, on
IRQ 1.

| Component | Status |
|-----------|--------|
| Scancode set 1 decoder, US layout (`drivers/input/scancode.c`) | **Implemented and unit-tested** |
| Interrupt-safe byte queue (`lib/ring_buffer.h`) | **Implemented and unit-tested** |
| i8042 controller setup (`drivers/input/i8042.c`) | **Implemented and verified at boot** |
| Keyboard driver on IRQ 1 (`drivers/input/keyboard.c`) | **Implemented and verified by typing in QEMU** |
| Keyboard LEDs, other layouts, key repeat settings | Planned |
| USB keyboards | Not planned yet (need USB host controller drivers) |

## The path of a key press

```
key ─▶ keyboard ─▶ i8042 (translates to set 1) ─▶ IRQ 1 ─▶ PIC ─▶ LAPIC ─▶ CPU
      ─▶ keyboard_irq_handler: read byte, decode ─▶ ring buffer ─▶ keyboard_read_char()
```

## The i8042 controller (`drivers/input/i8042.c`)

The keyboard talks to the CPU through the i8042 PS/2 controller (on q35,
chipset logic that behaves like one), at I/O ports `0x60` (data) and `0x64`
(status and commands). `i8042_init()`:

1. disables both ports (`0xad`, `0xa7`), so no device sends while the
   controller is set up, and reads away any bytes still waiting;
2. reads the configuration byte (`0x20`), sets *port 1 interrupt*,
   *translation* and *port 2 clock off*, clears *port 2 interrupt* and *port
   1 clock off*, writes it back (`0x60`) and reads it again: a byte that
   differs fails the setup;
3. enables port 1 (`0xae`) and sends the keyboard *enable scanning*
   (`0xf4`), which must be acknowledged with `0xfa`, resending up to three
   times if the keyboard answers `0xfe`.

**Translation** makes the controller convert whatever the keyboard sends
(scancode set 2 by default) into set 1, so the decoder only needs set 1.

Every wait for the controller polls its status at most 100000 times, on the
order of 100 ms. A missing controller or keyboard therefore fails the setup
with a reason instead of hanging the boot, and the kernel boots on without
a keyboard:

```
[kbd] not available: no PS/2 keyboard acknowledged
```

The mouse port stays disabled; a byte from it would be read and dropped.

## Decoding (`drivers/input/scancode.c`)

In set 1 a key press is one byte below `0x80` (A is `0x1e`); its release is
the same byte with bit 7 set (`0x9e`). Keys added after the original PC
keyboard (right Ctrl, arrows, keypad Enter, ...) are prefixed with `0xe0`.
`scancode_decode()` takes one byte at a time and returns a `key_event` when
a key is complete:

- **Key codes** are the make code, plus `0x80` for `0xe0`-prefixed keys,
  so every key has its own code. That also keeps the "fake Shift" bytes
  some keyboards send around Print Screen (`E0 2A`) from counting as Shift.
- **Modifiers** (both Shifts, both Ctrls, both Alts) are tracked
  separately, so releasing one Shift while the other is held keeps Shift
  in effect. **Caps Lock** toggles on the first press only: a held key
  repeats its make code with no release in between.
- **Characters** use the US layout. Shift selects the upper symbol, Caps
  Lock inverts Shift for letters only, and Ctrl+letter gives the control
  character (Ctrl+C is `0x03`). Enter is `\n`, Backspace `\b`.
- **Pause** sends `E1 1D 45 E1 9D C5`; the decoder skips the whole
  sequence and reports one Pause press, so its `1D` does not press Ctrl.
- **Controller replies** (`0xfa`, `0xfe`, `0xee`, `0x00`, `0xff`) are not
  keys and are ignored.

`tests/unit/test_scancode.c` covers every printable key with and without
Shift, both Shifts together, Caps Lock with and without Shift and while
held, Ctrl and Alt, extended keys and their releases, the fake Shift, Pause,
controller replies, and every byte in every state under the sanitizers
(1183 checks). Two deliberate bugs were caught: toggling Caps Lock on every
repeated make (1 failure once the test used an even number of repeats;
with three, the bug ended in the right state and went unnoticed), and
dropping the extended-key bit (7 failures).

## The driver (`drivers/input/keyboard.c`)

The IRQ 1 handler reads every byte the controller holds (at most 16 per
interrupt) and decodes them. For each key press that types a character or
is an editing key it puts one byte into a 256-byte ring buffer: the
character, or for an editing key a code from `lib/key_codes.h`, 0x80 and
up. Other keys, such as Shift, queue nothing.

| Key | Code |
|-----|------|
| Up, Down, Left, Right | `0x80`-`0x83` |
| Home, End | `0x84`, `0x85` |
| Delete | `0x86` |

Only the `0xe0`-prefixed keys count; their keypad twins still type nothing.
`scancode_typed_byte()` chooses the byte, and `tests/unit/test_scancode.c`
checks each code, its release, the keypad twins, and that no character byte
is 0x80 or above. `keyboard_read_char()` takes the oldest byte, without
waiting. The shell's line editor uses the codes (see [SHELL.md](SHELL.md)).

The ring buffer (`lib/ring_buffer.h`) needs no lock: the handler only
writes its `head` and the reader only its `tail`, both free-running 32-bit
counters, and each side updates its counter only after the byte itself. A
full buffer drops the new byte and counts it. `tests/unit/test_ring_buffer.c`
checks order, the full case, counters wrapping past 2³², and interleaved
use (4146 checks); making the full test off by one made 521 of them fail.

A stray IRQ 1 is harmless: the handler checks the controller's status and
returns if no byte is waiting.

## At boot

After the timer, boot sets up the keyboard and checks that IRQ 0 and 1 are
the only unmasked PIC lines (masks `0xfffc`):

```
[kbd] PS/2 keyboard on IRQ 1: scanning enabled, scancode set 1, US layout
```

Boot then ends in the shell, which reads lines from the keyboard (see
[SHELL.md](SHELL.md)). Between keys the CPU sleeps: the shell checks the
queue with interrupts disabled and, if it is empty, runs `sti; hlt`. `STI`
takes effect only after the next instruction, so a key cannot arrive
between the check and the `HLT` and sit unnoticed until the next one.

## Verification

`make test` types on the virtual keyboard. QEMU's monitor is on a Unix
socket, and the test sends keys with its `sendkey` command, for example:

```
e c h o spc shift-h e l l p backspace o comma spc shift-w o r l d shift-1 ret
```

and expects `Hello, World!` back from the shell. Each key goes through
QEMU's emulated keyboard and controller, IRQ 1, the decoder, the ring
buffer and the shell's line editing. The whole session is in
[SHELL.md](SHELL.md). Before the shell existed, boot ended in a loop that
echoed each typed line; breaking Backspace in that loop on purpose made the
test fail with `Hellpo, World!`.

## Known limitations

- **US layout only.** No other layouts, no dead keys, no AltGr.
- **No keyboard LEDs.** Caps Lock works but its light is not set.
- **Keypad digits type nothing.** Num Lock is not tracked.
- **Key repeat uses the keyboard's defaults.**
- **PS/2 only.** Machines with only USB keyboards rely on firmware PS/2
  emulation, which may be turned off once the OS takes over.
