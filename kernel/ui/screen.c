/*
 * kernel/ui/screen.c - Who draws on the screen. See screen.h.
 */
#include "kernel/ui/screen.h"

#include "arch/x86_64/spinlock.h"
#include "drivers/input/keyboard.h"
#include "drivers/input/mouse.h"
#include "drivers/video/fb_console.h"
#include "drivers/video/framebuffer.h"
#include "kernel/process/usercopy.h"
#include "kernel/sched/sched.h"
#include "kernel/sched/waitq.h"

#include <stddef.h>

static struct spinlock owner_lock = SPINLOCK_INIT("screen: lock taken twice on one CPU");
/* The thread's id. The shell, which runs the kernel's desktop, is thread 0. */
#define NOBODY  UINT32_MAX       /* the console has the screen */
#define LEAVING (UINT32_MAX - 1) /* taken away, and the console not back yet */
static uint32_t owner = NOBODY;
static bool in_use; /* between screen_begin() and screen_end() */

/* The rest is the owner's. */
static uint32_t pointer_x, pointer_y; /* kept from one owner to the next */
static uint32_t seen_x, seen_y;       /* the absolute position last reported */
static uint32_t buttons;
static bool have_mouse;

bool screen_mine(void)
{
    return __atomic_load_n(&owner, __ATOMIC_ACQUIRE) == sched_current_id();
}

bool screen_take(void)
{
    if (framebuffer_get() == NULL || !fb_console_ready()) {
        return false;
    }
    const bool enabled = spin_lock_irqsave(&owner_lock);
    const bool taken = owner == NOBODY;
    if (taken) {
        __atomic_store_n(&owner, sched_current_id(), __ATOMIC_RELEASE);
    }
    spin_unlock_irqrestore(&owner_lock, enabled);
    if (!taken) {
        return false;
    }
    fb_console_set_hidden(true);
    have_mouse = mouse_init();
    if (have_mouse) { /* what it did before was not for the owner */
        struct mouse_state m;
        mouse_take(&m);
        (void)mouse_take_wheel();
        seen_x = m.x;
        seen_y = m.y;
        buttons = m.buttons;
    }
    return true;
}

/* The console back: from thread `id`, or from any with NOBODY. */
static void take_back(uint32_t id)
{
    const bool enabled = spin_lock_irqsave(&owner_lock);
    const bool had = owner != NOBODY && owner != LEAVING && (id == NOBODY || owner == id);
    if (had) {
        __atomic_store_n(&owner, LEAVING, __ATOMIC_RELEASE);
    }
    spin_unlock_irqrestore(&owner_lock, enabled);
    if (!had) {
        return;
    }
    while (__atomic_load_n(&in_use, __ATOMIC_ACQUIRE)) {
        sched_sleep(1);
    }
    keyboard_set_interrupt(KEYBOARD_INTERRUPT_ENDS);
    fb_console_set_hidden(false); /* before another can take it */
    __atomic_store_n(&owner, NOBODY, __ATOMIC_RELEASE);
    wait_wake_all(&input_wait); /* one waiting for an event learns of it */
}

void screen_give(uint32_t id)
{
    if (id != NOBODY) {
        take_back(id);
    }
}

void screen_take_away(void)
{
    take_back(NOBODY);
}

bool screen_begin(void)
{
    const bool enabled = spin_lock_irqsave(&owner_lock);
    const bool mine = screen_mine();
    if (mine) {
        __atomic_store_n(&in_use, true, __ATOMIC_RELEASE);
    }
    spin_unlock_irqrestore(&owner_lock, enabled);
    return mine;
}

void screen_end(void)
{
    __atomic_store_n(&in_use, false, __ATOMIC_RELEASE);
}

static bool copy_picture(uint64_t pixels, uint64_t stride, uint32_t x, uint32_t y, uint32_t width,
                         uint32_t height)
{
    const struct framebuffer_info *fb = framebuffer_get();
    const bool native = framebuffer_color(0x12, 0x34, 0x56) == 0x123456u;
    uint32_t run[128]; /* a row, some pixels at a time */
    for (uint32_t row = 0; row < height && screen_mine(); row++) {
        volatile uint32_t *to =
            (volatile uint32_t *)(fb->virtual_address + (uint64_t)(y + row) * fb->pitch) + x;
        for (uint32_t done = 0; done < width;) {
            const uint32_t left = width - done;
            const uint32_t n = left < 128 ? left : 128;
            if (!copy_from_user(run, pixels + (row * stride + done) * sizeof *run,
                                n * sizeof *run)) {
                return false;
            }
            for (uint32_t i = 0; i < n; i++) {
                const uint32_t c = run[i];
                to[done + i] =
                    native ? c & 0xffffffu
                           : framebuffer_color((uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c);
            }
            done += n;
        }
    }
    return true;
}

bool screen_draw(uint64_t pixels, uint64_t stride, uint32_t x, uint32_t y, uint32_t width,
                 uint32_t height)
{
    if (!screen_begin()) {
        return true;
    }
    const bool ok = copy_picture(pixels, stride, x, y, width, height);
    screen_end();
    return ok;
}

static uint32_t moved(uint32_t from, int32_t by, uint32_t size)
{
    const int64_t to = (int64_t)from + by;
    return to < 0 ? 0 : to >= size ? size - 1 : (uint32_t)to;
}

bool screen_mouse_take(struct screen_mouse *mouse)
{
    const struct framebuffer_info *fb = framebuffer_get();
    struct mouse_state m = {0};
    int32_t wheel = 0;
    if (have_mouse) {
        mouse_take(&m);
        wheel = mouse_take_wheel();
    }
    const uint32_t old_x = pointer_x, old_y = pointer_y, old_buttons = buttons;
    if (m.absolute && (m.x != seen_x || m.y != seen_y)) {
        seen_x = m.x;
        seen_y = m.y;
        pointer_x = (uint32_t)((uint64_t)m.x * fb->width / 65536u);
        pointer_y = (uint32_t)((uint64_t)m.y * fb->height / 65536u);
        m.dx = m.dy = 0;
    }
    pointer_x = moved(pointer_x, m.dx, fb->width);
    pointer_y = moved(pointer_y, m.dy, fb->height);
    buttons = m.buttons;
    *mouse = (struct screen_mouse){pointer_x, pointer_y, buttons, m.left_clicks, wheel};
    return pointer_x != old_x || pointer_y != old_y || buttons != old_buttons ||
           m.left_clicks != 0 || wheel != 0;
}
