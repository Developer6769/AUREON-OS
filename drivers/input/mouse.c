/*
 * drivers/input/mouse.c - The PS/2 mouse. See mouse.h.
 *
 * Each packet is three bytes, four from a mouse with a wheel (the last is its
 * notches, 4 bits): buttons and signs, then the X and Y movement
 * (9-bit two's complement with the sign bits from the first byte; Y grows
 * upward). The first byte always has bit 3 set, which is how a lost byte is
 * noticed and the stream put back in step.
 *
 * In a virtual machine that offers it (QEMU, VMware), the "vmmouse" gives
 * the pointer's absolute position and the buttons through I/O port 0x5658,
 * so the pointer on screen sits exactly under the host's: the host need not
 * capture the mouse. It raises IRQ 12 with a PS/2 packet of its own
 * whenever it has something; the rest is read from the port.
 */
#include "drivers/input/mouse.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/interrupt_frame.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/spinlock.h"
#include "drivers/input/i8042.h"
#include "drivers/timer/pit.h"
#include "kernel/sched/waitq.h"

#define FIRST_ALWAYS_SET (1u << 3)
#define X_SIGN           (1u << 4)
#define Y_SIGN           (1u << 5)
#define X_OVERFLOW       (1u << 6)
#define Y_OVERFLOW       (1u << 7)
/* Read everything waiting: a byte left behind would keep the controller's
 * output full, and with no new edge on IRQ 12 the mouse would go quiet. The
 * bound only guards against a controller that never empties. */
#define BYTES_PER_IRQ 4096u

static uint8_t packet[4];
static unsigned int have;
static bool has_wheel;
static volatile int32_t moved_x, moved_y;
static volatile uint8_t held;
static volatile uint32_t clicks;
static volatile bool double_click;
static volatile int32_t wheel; /* notches, positive toward the user */
static uint64_t last_press;    /* in PIT ticks */
static bool ready;
static volatile bool usb_mouse;

/* ---- The vmmouse --------------------------------------------------------- */

#define VMPORT_MAGIC       0x564d5868u /* "VMXh" */
#define VMPORT_PORT        0x5658u
#define VMMOUSE_GETVERSION 10u
#define VMMOUSE_DATA       39u
#define VMMOUSE_STATUS     40u
#define VMMOUSE_COMMAND    41u
#define VMMOUSE_READ_ID    0x45414552u
#define VMMOUSE_ABSOLUTE   0x53424152u
#define VMMOUSE_VERSION_ID 0x3442554au
#define VMMOUSE_ERROR      0xffff0000u
#define VMMOUSE_LEFT       0x20u
#define VMMOUSE_RIGHT      0x10u
#define VMMOUSE_MIDDLE     0x08u

static bool absolute;
static volatile uint32_t absolute_x, absolute_y;
/* Guards the state above: the IRQ handler adds to it, readers on any CPU
 * take it. */
static struct spinlock mouse_lock = SPINLOCK_INIT("mouse: lock taken twice on one CPU");

struct vmport {
    uint32_t a, b, c, d;
};

static struct vmport vmport_call(uint32_t command, uint32_t argument)
{
    struct vmport r;
    __asm__ volatile("inl %%dx, %%eax"
                     : "=a"(r.a), "=b"(r.b), "=c"(r.c), "=d"(r.d)
                     : "a"(VMPORT_MAGIC), "b"(argument), "c"(command), "d"(VMPORT_PORT)
                     : "memory");
    return r;
}

static bool vmmouse_enable(void)
{
    /* Without the device the port answers nothing like this. */
    if (vmport_call(VMMOUSE_GETVERSION, 0).b != VMPORT_MAGIC) {
        return false;
    }
    vmport_call(VMMOUSE_COMMAND, VMMOUSE_READ_ID);
    const struct vmport status = vmport_call(VMMOUSE_STATUS, 0);
    if ((status.a & VMMOUSE_ERROR) == VMMOUSE_ERROR || (status.a & 0xffffu) == 0) {
        return false;
    }
    if (vmport_call(VMMOUSE_DATA, 1).a != VMMOUSE_VERSION_ID) {
        return false;
    }
    vmport_call(VMMOUSE_COMMAND, VMMOUSE_ABSOLUTE);
    return true;
}

/* A press of the left button, timed as it happens, not when someone gets
 * round to asking. */
static void press_left(void)
{
    const uint64_t now = pit_ticks();
    double_click = last_press != 0 &&
                   (now - last_press) * pit_tick_length_ns() < MOUSE_DOUBLE_CLICK_MS * 1000000ull;
    last_press = double_click ? 0 : now; /* a third press starts afresh */
    clicks = clicks + 1;
}

static void set_buttons(uint8_t buttons)
{
    if ((buttons & MOUSE_LEFT) && !(held & MOUSE_LEFT)) {
        press_left();
    }
    held = buttons;
}

/* Take everything the vmmouse has queued: 4 words for each event. */
static void vmmouse_drain(void)
{
    for (unsigned int i = 0; i < 256; i++) {
        const struct vmport status = vmport_call(VMMOUSE_STATUS, 0);
        if ((status.a & VMMOUSE_ERROR) == VMMOUSE_ERROR || (status.a & 0xffffu) < 4) {
            return;
        }
        const struct vmport data = vmport_call(VMMOUSE_DATA, 4);
        wheel = wheel + (int8_t)(uint8_t)data.d; /* QEMU: -1 a notch up */
        absolute_x = data.b;
        absolute_y = data.c;
        set_buttons((uint8_t)(((data.a & VMMOUSE_LEFT) ? MOUSE_LEFT : 0) |
                              ((data.a & VMMOUSE_RIGHT) ? MOUSE_RIGHT : 0) |
                              ((data.a & VMMOUSE_MIDDLE) ? MOUSE_MIDDLE : 0)));
    }
}

static void take_packet(void)
{
    const uint8_t flags = packet[0];
    if ((flags & (X_OVERFLOW | Y_OVERFLOW)) == 0) {
        const int32_t dx = (int32_t)packet[1] - ((flags & X_SIGN) ? 256 : 0);
        const int32_t dy = (int32_t)packet[2] - ((flags & Y_SIGN) ? 256 : 0);
        moved_x = moved_x + dx;
        moved_y = moved_y - dy; /* the screen's Y grows downward */
    }
    if (!absolute) { /* with the vmmouse, the buttons come from it */
        set_buttons(flags & (MOUSE_LEFT | MOUSE_RIGHT | MOUSE_MIDDLE));
        if (has_wheel) {
            wheel = wheel + (int32_t)(packet[3] & 7) - (int32_t)(packet[3] & 8);
        }
    }
}

static void mouse_irq_handler(struct interrupt_frame *frame)
{
    (void)frame;
    spin_lock_irqs_off(&mouse_lock);
    uint8_t byte;
    for (unsigned int i = 0; i < BYTES_PER_IRQ && i8042_read_mouse_byte(&byte); i++) {
        if (have == 0 && (byte & FIRST_ALWAYS_SET) == 0) {
            continue; /* out of step: wait for a first byte */
        }
        packet[have++] = byte;
        if (have == (has_wheel ? 4u : 3u)) {
            take_packet();
            have = 0;
        }
    }
    if (absolute) {
        vmmouse_drain();
    }
    spin_unlock_irqs_off(&mouse_lock);
    wait_wake_all(&input_wait);
}

bool mouse_init(void)
{
    if (ready) {
        return true;
    }
    const bool enabled = cpu_interrupts_save();
    ready = i8042_enable_mouse(&has_wheel);
    if (ready) {
        absolute = vmmouse_enable();
        irq_register(I8042_MOUSE_IRQ, mouse_irq_handler);
    }
    cpu_interrupts_restore(enabled);
    return ready || usb_mouse;
}

void mouse_usb_found(void)
{
    usb_mouse = true;
}

void mouse_feed(uint8_t buttons, int32_t dx, int32_t dy, int32_t notches_up)
{
    const bool enabled = spin_lock_irqsave(&mouse_lock);
    moved_x = moved_x + dx;
    moved_y = moved_y + dy;
    wheel = wheel - notches_up;
    set_buttons(buttons & (MOUSE_LEFT | MOUSE_RIGHT | MOUSE_MIDDLE));
    spin_unlock_irqrestore(&mouse_lock, enabled);
    wait_wake_all(&input_wait);
}

void mouse_take(struct mouse_state *state)
{
    const bool enabled = spin_lock_irqsave(&mouse_lock);
    if (absolute) {
        vmmouse_drain();
    }
    state->absolute = absolute;
    state->x = absolute_x;
    state->y = absolute_y;
    state->dx = moved_x;
    state->dy = moved_y;
    state->buttons = held;
    state->left_clicks = clicks;
    state->double_click = double_click;
    moved_x = moved_y = 0;
    clicks = 0;
    spin_unlock_irqrestore(&mouse_lock, enabled);
}

int32_t mouse_take_wheel(void)
{
    const bool enabled = spin_lock_irqsave(&mouse_lock);
    if (absolute) {
        vmmouse_drain();
    }
    const int32_t notches = wheel;
    wheel = 0;
    spin_unlock_irqrestore(&mouse_lock, enabled);
    return notches;
}
