/*
 * drivers/input/mouse.h - The PS/2 mouse: movement and buttons, from the
 * 3-byte packets it sends on IRQ 12.
 */
#ifndef AUREON_DRIVERS_INPUT_MOUSE_H
#define AUREON_DRIVERS_INPUT_MOUSE_H

#include <stdbool.h>
#include <stdint.h>

#define MOUSE_LEFT   (1u << 0)
#define MOUSE_RIGHT  (1u << 1)
#define MOUSE_MIDDLE (1u << 2)

/* Turn the mouse on (once; later calls only report). False if none. */
bool mouse_init(void);

struct mouse_state {
    int32_t dx, dy;       /* moved since the last mouse_take(); y grows downward */
    uint8_t buttons;      /* held now: MOUSE_* */
    uint32_t left_clicks; /* presses of the left button since the last take */
    bool double_click;    /* the last press came soon after the one before */
    bool absolute;        /* x and y below are where the pointer is */
    uint32_t x, y;        /* 0-65535 across and down the screen, if absolute */
};

#define MOUSE_DOUBLE_CLICK_MS 500

/* What happened since the last call. */
void mouse_take(struct mouse_state *state);

/* Wheel notches turned since the last call: positive toward the user
 * (down), negative away (up). Kept apart from mouse_take(), so the shell can
 * read the wheel without taking the desktop's movement and clicks.
 * shortcut: from the vmmouse only (QEMU, VMware); a plain PS/2 mouse needs
 * the IntelliMouse 4-byte packets for a wheel. */
int32_t mouse_take_wheel(void);

#endif /* AUREON_DRIVERS_INPUT_MOUSE_H */
