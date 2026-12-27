/*
 * drivers/usb/xhci.c - USB keyboards and mice on an xHCI controller. See
 * xhci.h.
 *
 * The controller and the driver talk through rings of 16-byte TRBs in
 * memory: one for commands, one for each endpoint in use, and one that the
 * controller fills with events. A cycle bit in each TRB tells new ones from
 * old. Register, TRB and context layouts are those of the eXtensible Host
 * Controller Interface specification 1.2; requests are those of USB 2.0
 * chapter 9 and HID 1.11 chapter 7.
 *
 * Everything but the interrupt handler, which only wakes it, runs in the
 * "usb" thread, so nothing here needs a lock.
 */
#include "drivers/usb/xhci.h"

#include "arch/x86_64/idt.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/lapic.h"
#include "drivers/input/keyboard.h"
#include "drivers/input/mouse.h"
#include "drivers/pci/pci.h"
#include "drivers/timer/pit.h"
#include "drivers/usb/hid.h"
#include "kernel/sched/sched.h"
#include "kernel/ui/console.h"
#include "lib/format.h"
#include "lib/string.h"
#include "mm/vmm.h"

#include <stddef.h>
#include <stdint.h>

/* Capability registers, from the BAR. */
#define CAP_LENGTH     0x00 /* the low byte: where the operational ones start */
#define CAP_PARAMS1    0x04
#define CAP_PARAMS2    0x08
#define CAP_CCPARAMS1  0x10
#define CAP_DOORBELLS  0x14
#define CAP_RUNTIME    0x18
#define CC_64BIT       (1u << 0)
#define CC_BIG_CONTEXT (1u << 2)

/* Operational registers. */
#define OP_COMMAND      0x00
#define OP_STATUS       0x04
#define OP_PAGE_SIZE    0x08
#define OP_RING_CONTROL 0x18 /* 64 bits */
#define OP_CONTEXTS     0x30 /* 64 bits */
#define OP_CONFIG       0x38
#define OP_PORT(port)   (0x400 + 16 * ((port) - 1)) /* ports count from 1 */

#define COMMAND_RUN        (1u << 0)
#define COMMAND_RESET      (1u << 1)
#define COMMAND_INTERRUPTS (1u << 2)
#define STATUS_HALTED      (1u << 0)
#define STATUS_FATAL       (1u << 2)
#define STATUS_INTERRUPT   (1u << 3)
#define STATUS_NOT_READY   (1u << 11)

#define PORT_CONNECTED      (1u << 0)
#define PORT_ENABLED        (1u << 1)
#define PORT_RESET          (1u << 4)
#define PORT_POWER          (1u << 9)
#define PORT_CHANGES        (0x7fu << 17) /* written 1 to clear */
#define PORT_CONNECT_CHANGE (1u << 17)
#define PORT_RESET_CHANGE   (1u << 21)
/* The bits that keep their value when written back; the others act. */
#define PORT_KEEP 0x0e00c3e0u

/* Runtime registers of interrupter 0. */
#define RT_MANAGEMENT 0x20
#define RT_MODERATION 0x24
#define RT_TABLE_SIZE 0x28
#define RT_TABLE      0x30 /* 64 bits */
#define RT_DEQUEUE    0x38 /* 64 bits */
#define DEQUEUE_BUSY  (1u << 3)

#define EXTENDED_LEGACY  1
#define LEGACY_FIRMWARE  (1u << 16)
#define LEGACY_SYSTEM    (1u << 24)
#define LEGACY_SMI_KEEP  0x000e1feeu /* reserved; the rest: SMIs off, changes cleared */
#define LEGACY_SMI_CLEAR 0xe0000000u

/* TRB types, in bits 10-15 of the control word. */
#define TRB_NORMAL             1
#define TRB_SETUP              2
#define TRB_DATA               3
#define TRB_STATUS             4
#define TRB_LINK               6
#define TRB_ENABLE_SLOT        9
#define TRB_DISABLE_SLOT       10
#define TRB_ADDRESS_DEVICE     11
#define TRB_CONFIGURE_ENDPOINT 12
#define TRB_EVALUATE_CONTEXT   13
#define TRB_RESET_ENDPOINT     14
#define TRB_SET_DEQUEUE        16
#define TRB_EVENT_TRANSFER     32
#define TRB_EVENT_COMMAND      33
#define TRB_TYPE(type)         ((uint32_t)(type) << 10)
#define TRB_TYPE_OF(control)   ((control) >> 10 & 0x3f)
#define TRB_CYCLE              (1u << 0)
#define TRB_LINK_TOGGLE        (1u << 1)
#define TRB_SHORT_PACKET       (1u << 2)
#define TRB_INTERRUPT          (1u << 5)
#define TRB_IMMEDIATE          (1u << 6)
#define TRB_DIRECTION_IN       (1u << 16)
#define SETUP_HAS_DATA_IN      (3u << 16)

#define CODE_SUCCESS      1
#define CODE_SHORT_PACKET 13
#define CODE_NONE         0 /* no answer in time */

#define REQUEST_GET_DESCRIPTOR    0x80, 6
#define REQUEST_SET_CONFIGURATION 0x00, 9
#define REQUEST_SET_IDLE          0x21, 10
#define REQUEST_SET_PROTOCOL      0x21, 11
#define DESCRIPTOR_DEVICE         0x0100
#define DESCRIPTOR_CONFIGURATION  0x0200

#define SPEED_FULL 1
#define SPEED_LOW  2
#define SPEED_HIGH 3

#define PAGE          4096u
#define TRBS_PER_PAGE (PAGE / 16)
#define MMIO_PAGES    16
#define MAX_PORTS     64
#define MAX_DEVICES   8
#define MAX_HIDS      2 /* in one device: a keyboard with a pointer in it */
#define TICKS(ms)     ((ms) / 10 + 1)

/* A held key repeats, as a PS/2 keyboard's does: after 500 ms, 25 a second. */
#define REPEAT_DELAY_TICKS 50
#define REPEAT_TICKS       4

struct trb {
    uint32_t parameter_low, parameter_high;
    uint32_t status;
    uint32_t control;
};
_Static_assert(sizeof(struct trb) == 16, "a TRB is 16 bytes");

struct ring {
    volatile struct trb *trbs;
    uint64_t address;
    uint32_t count; /* TRBs, the last of which links back to the first */
    uint32_t next;
    uint32_t cycle;
};

/* A device's memory: one allocation, by page. */
enum { DEVICE_CONTEXT, INPUT_CONTEXT, CONTROL_RING, REPORT_RINGS, BUFFERS, DEVICE_PAGES };
#define REPORT_RING_TRBS (TRBS_PER_PAGE / MAX_HIDS)
#define CONTROL_BUFFER   2048 /* of the buffers' page; reports are after it */
#define REPORT_BUFFER    64

struct device {
    uint8_t slot; /* 0: this entry is free */
    uint8_t port, speed;
    uint8_t *memory;
    uint64_t address;
    struct ring control;
    size_t hid_count;
    struct {
        struct hid_interface about;
        struct ring ring;
        uint32_t length;               /* asked for in each transfer */
        uint8_t held[HID_REPORT_SIZE]; /* a keyboard's last report */
        uint64_t repeat_at;            /* 0: nothing held */
        unsigned int errors;           /* in a row */
    } hids[MAX_HIDS];
};

static const struct pci_function *controller;
static volatile uint8_t *registers;
static uint32_t operational, runtime, doorbells;
static uint32_t context_size;
static unsigned int port_count;
static uint64_t *contexts; /* the device context base address array */
static struct ring commands, events;
static struct device devices[MAX_DEVICES];
static bool port_tried[MAX_PORTS + 1]; /* what is there now was looked at */
static bool running;
static volatile uint32_t thread_id;
static volatile bool looked; /* at every port once */

/* What a caller of command() or control() waits for. */
static struct {
    uint64_t trb; /* its address; 0: nothing */
    uint32_t code;
    uint32_t left; /* bytes not transferred */
    uint8_t slot;
} awaited;

static uint32_t read_reg(uint32_t offset)
{
    return *(volatile uint32_t *)(volatile void *)(registers + offset);
}

static void write_reg(uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(volatile void *)(registers + offset) = value;
}

static void write_reg64(uint32_t offset, uint64_t value)
{
    write_reg(offset, (uint32_t)value);
    write_reg(offset + 4, (uint32_t)(value >> 32));
}

static void log_text(const char *text)
{
    console_write("[usb] ");
    console_write(text);
    console_putc('\n');
}

/* ---- Rings ---------------------------------------------------------------- */

/* `count` zeroed TRBs at `trbs`; the last becomes the link to the first. */
static void ring_init(struct ring *r, uint8_t *trbs, uint64_t address, uint32_t count)
{
    *r = (struct ring){.trbs = (volatile struct trb *)(volatile void *)trbs,
                       .address = address,
                       .count = count,
                       .cycle = 1};
    r->trbs[count - 1].parameter_low = (uint32_t)address;
    r->trbs[count - 1].parameter_high = (uint32_t)(address >> 32);
}

/* Add a TRB; its address. */
static uint64_t ring_put(struct ring *r, uint64_t parameter, uint32_t status, uint32_t control)
{
    volatile struct trb *t = &r->trbs[r->next];
    const uint64_t address = r->address + r->next * sizeof(struct trb);
    t->parameter_low = (uint32_t)parameter;
    t->parameter_high = (uint32_t)(parameter >> 32);
    t->status = status;
    __asm__ volatile("sfence" ::: "memory"); /* the cycle bit last */
    t->control = control | r->cycle;
    if (++r->next == r->count - 1) {
        __asm__ volatile("sfence" ::: "memory");
        r->trbs[r->next].control = TRB_TYPE(TRB_LINK) | TRB_LINK_TOGGLE | r->cycle;
        r->next = 0;
        r->cycle ^= 1;
    }
    return address;
}

static void ring_doorbell(uint8_t slot, uint32_t endpoint)
{
    __asm__ volatile("sfence" ::: "memory");
    write_reg(doorbells + 4u * slot, endpoint);
}

/* ---- Events --------------------------------------------------------------- */

/* The index of an endpoint's context: 1 is the control endpoint. */
static uint32_t endpoint_index(const struct hid_interface *hid)
{
    return 2u * hid->endpoint + 1; /* IN */
}

static void ask_for_report(struct device *d, size_t h)
{
    const uint64_t buffer =
        d->address + (uint64_t)BUFFERS * PAGE + CONTROL_BUFFER + h * REPORT_BUFFER;
    ring_put(&d->hids[h].ring, buffer, d->hids[h].length, TRB_TYPE(TRB_NORMAL) | TRB_INTERRUPT);
    ring_doorbell(d->slot, endpoint_index(&d->hids[h].about));
}

static void feed_keyboard(const uint8_t *codes, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        keyboard_feed(codes[i]);
    }
}

/* A report from a device: at most REPORT_BUFFER bytes, the device's own. */
static void take_report(struct device *d, size_t h, size_t size)
{
    const uint8_t *report = d->memory + (size_t)BUFFERS * PAGE + CONTROL_BUFFER + h * REPORT_BUFFER;
    if (!d->hids[h].about.keyboard) {
        if (size >= 3) {
            mouse_feed(report[0], (int8_t)report[1], (int8_t)report[2],
                       size >= 4 ? (int8_t)report[3] : 0);
        }
    } else if (size >= HID_REPORT_SIZE) {
        uint8_t now[HID_REPORT_SIZE], codes[HID_SCANCODES_MAX];
        memcpy(now, report, sizeof now);
        const size_t n = hid_keyboard_scancodes(d->hids[h].held, now, codes);
        feed_keyboard(codes, n);
        if (n > 0) {
            d->hids[h].repeat_at =
                hid_keyboard_repeat(now, codes) != 0 ? pit_ticks() + REPEAT_DELAY_TICKS : 0;
        }
    }
}

/* Endpoints that stopped on an error, to be started again outside the event
 * loop, since that takes commands: bit (device * MAX_HIDS + interface). */
static uint32_t stopped_endpoints;
_Static_assert(MAX_DEVICES *MAX_HIDS <= 32, "a bit for every endpoint");

static void transfer_event(const struct trb *event)
{
    const uint32_t code = event->status >> 24;
    const uint32_t left = event->status & 0xffffff;
    const uint8_t slot = (uint8_t)(event->control >> 24);
    const uint32_t endpoint = event->control >> 16 & 0x1f;
    if (endpoint == 1) {
        /* A control transfer: its last TRB, or whichever one failed. */
        const uint64_t trb = event->parameter_low | (uint64_t)event->parameter_high << 32;
        if (awaited.trb != 0 && slot == awaited.slot) {
            if (code == CODE_SHORT_PACKET || trb != awaited.trb) {
                awaited.left = left;
            }
            if (trb == awaited.trb || (code != CODE_SUCCESS && code != CODE_SHORT_PACKET)) {
                awaited.trb = 0;
                awaited.code = code;
            }
        }
        return;
    }
    for (size_t i = 0; i < MAX_DEVICES; i++) {
        struct device *d = &devices[i];
        for (size_t h = 0; d->slot == slot && slot != 0 && h < d->hid_count; h++) {
            if (endpoint_index(&d->hids[h].about) != endpoint) {
                continue;
            }
            if (code == CODE_SUCCESS || code == CODE_SHORT_PACKET) {
                d->hids[h].errors = 0;
                if (left <= d->hids[h].length) {
                    take_report(d, h, d->hids[h].length - left);
                }
                ask_for_report(d, h);
            } else {
                stopped_endpoints |= 1u << (i * MAX_HIDS + h);
            }
        }
    }
}

/* Take every event that has come. Changes of ports only wake the thread,
 * which looks at the ports itself. */
static void take_events(void)
{
    bool any = false;
    for (;;) {
        const volatile struct trb *next = &events.trbs[events.next];
        if ((next->control & TRB_CYCLE) != events.cycle) {
            break;
        }
        __asm__ volatile("lfence" ::: "memory"); /* the rest after the cycle bit */
        const struct trb event = {next->parameter_low, next->parameter_high, next->status,
                                  next->control};
        any = true;
        if (++events.next == events.count) {
            events.next = 0;
            events.cycle ^= 1;
        }
        if (TRB_TYPE_OF(event.control) == TRB_EVENT_TRANSFER) {
            transfer_event(&event);
        } else if (TRB_TYPE_OF(event.control) == TRB_EVENT_COMMAND &&
                   (event.parameter_low | (uint64_t)event.parameter_high << 32) == awaited.trb) {
            awaited.trb = 0;
            awaited.code = event.status >> 24;
            awaited.slot = (uint8_t)(event.control >> 24);
        }
    }
    if (any) {
        write_reg64(runtime + RT_DEQUEUE,
                    (events.address + events.next * sizeof(struct trb)) | DEQUEUE_BUSY);
    }
}

/* Wait for the answer to the TRB in `awaited`: its completion code. */
static uint32_t await(uint64_t ms)
{
    const uint64_t deadline = pit_ticks() + TICKS(ms);
    for (;;) {
        sched_wait_prepare();
        take_events();
        if (awaited.trb == 0) {
            return awaited.code;
        }
        if (pit_ticks() > deadline || sched_exit_requested()) {
            awaited.trb = 0;
            return CODE_NONE;
        }
        sched_sleep_unless_woken(1);
    }
}

static uint32_t command(uint64_t parameter, uint32_t control)
{
    awaited.trb = ring_put(&commands, parameter, 0, control);
    ring_doorbell(0, 0);
    const uint32_t code = await(2000);
    if (code == CODE_NONE && running) {
        running = false; /* a command ring that stops answering stays that way */
        log_text("the controller stopped answering");
    }
    return code;
}

/* ---- Contexts and control transfers --------------------------------------- */

/* Context `index` of a device's page: 0 the slot's, then the endpoints'. In
 * an input context, a control context stands before them. */
static uint32_t *context(struct device *d, unsigned int page, uint32_t index)
{
    return (uint32_t *)(void *)(d->memory + (size_t)page * PAGE +
                                (size_t)context_size * (index + (page == INPUT_CONTEXT)));
}

/* Start an input context that adds the contexts in `add`, bit by index. */
static void input_begin(struct device *d, uint32_t add)
{
    uint8_t *page = d->memory + (size_t)INPUT_CONTEXT * PAGE;
    memset(page, 0, PAGE);
    ((uint32_t *)(void *)page)[1] = add;
}

static uint64_t input_address(const struct device *d)
{
    return d->address + (uint64_t)INPUT_CONTEXT * PAGE;
}

static void fill_endpoint(uint32_t *c, uint32_t type, uint32_t packet_size, uint32_t interval,
                          const struct ring *ring, uint32_t average)
{
    c[0] = interval << 16;
    c[1] = 3u << 1 | type << 3 | packet_size << 16; /* up to three tries */
    c[2] = (uint32_t)ring->address | ring->cycle;
    c[3] = (uint32_t)(ring->address >> 32);
    c[4] = average | (type == 7 ? packet_size << 16 : 0);
}

/* Start an endpoint again that an error stopped, with an empty ring. */
static bool restart_endpoint(struct device *d, uint32_t endpoint, struct ring *ring)
{
    const uint32_t where = (uint32_t)d->slot << 24 | endpoint << 16;
    command(0, TRB_TYPE(TRB_RESET_ENDPOINT) | where);
    const uint64_t next = ring->address + ring->next * sizeof(struct trb);
    return command(next | ring->cycle, TRB_TYPE(TRB_SET_DEQUEUE) | where) == CODE_SUCCESS;
}

/* A request to the device's control endpoint: at most CONTROL_BUFFER bytes
 * back, at control_data(). The number received, or -1. */
static int control(struct device *d, uint8_t type, uint8_t request, uint16_t value, uint16_t index,
                   uint16_t length)
{
    const uint64_t setup = type | (uint64_t)request << 8 | (uint64_t)value << 16 |
                           (uint64_t)index << 32 | (uint64_t)length << 48;
    ring_put(&d->control, setup, 8,
             TRB_TYPE(TRB_SETUP) | TRB_IMMEDIATE | (length > 0 ? SETUP_HAS_DATA_IN : 0));
    if (length > 0) {
        ring_put(&d->control, d->address + (uint64_t)BUFFERS * PAGE, length,
                 TRB_TYPE(TRB_DATA) | TRB_DIRECTION_IN | TRB_SHORT_PACKET | TRB_INTERRUPT);
    }
    awaited.left = 0;
    awaited.slot = d->slot;
    awaited.trb =
        ring_put(&d->control, 0, 0,
                 TRB_TYPE(TRB_STATUS) | TRB_INTERRUPT | (length > 0 ? 0 : TRB_DIRECTION_IN));
    ring_doorbell(d->slot, 1);
    const uint32_t code = await(1000);
    if (code != CODE_SUCCESS) {
        if (code != CODE_NONE && running) {
            restart_endpoint(d, 1, &d->control); /* a refused request stops it */
        }
        return -1;
    }
    return awaited.left <= length ? (int)(length - awaited.left) : -1;
}

static const uint8_t *control_data(const struct device *d)
{
    return d->memory + (size_t)BUFFERS * PAGE;
}

/* ---- Devices -------------------------------------------------------------- */

static void write_dec(uint64_t n)
{
    char text[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(text, sizeof text, n);
    console_write(text);
}

/* What a port has, from here on nothing. */
static void remove_device(struct device *d)
{
    for (size_t h = 0; h < d->hid_count; h++) {
        if (d->hids[h].about.keyboard) { /* let go of what was held */
            static const uint8_t none[HID_REPORT_SIZE];
            uint8_t codes[HID_SCANCODES_MAX];
            feed_keyboard(codes, hid_keyboard_scancodes(d->hids[h].held, none, codes));
        } else {
            mouse_feed(0, 0, 0, 0);
        }
    }
    const uint32_t code = command(0, TRB_TYPE(TRB_DISABLE_SLOT) | (uint32_t)d->slot << 24);
    contexts[d->slot] = 0;
    if (code == CODE_SUCCESS) {
        dma_free(controller, DEVICE_PAGES, d->address);
    } /* else the controller may still use it: leave it be */
    d->slot = 0;
    d->hid_count = 0;
}

static bool address_device(struct device *d)
{
    const uint32_t packet_size = d->speed == SPEED_LOW || d->speed == SPEED_FULL ? 8
                                 : d->speed == SPEED_HIGH                        ? 64
                                                                                 : 512;
    input_begin(d, 3);
    uint32_t *slot = context(d, INPUT_CONTEXT, 0);
    slot[0] = 1u << 27 | (uint32_t)d->speed << 20;
    slot[1] = (uint32_t)d->port << 16;
    fill_endpoint(context(d, INPUT_CONTEXT, 1), 4, packet_size, 0, &d->control, 8);
    contexts[d->slot] = d->address + (uint64_t)DEVICE_CONTEXT * PAGE;
    if (command(input_address(d), TRB_TYPE(TRB_ADDRESS_DEVICE) | (uint32_t)d->slot << 24) !=
        CODE_SUCCESS) {
        return false;
    }
    sched_sleep(1); /* it may take 2 ms to answer at its new address */
    /* A full-speed device's packet size is in its descriptor's first bytes. */
    if (control(d, REQUEST_GET_DESCRIPTOR, DESCRIPTOR_DEVICE, 0, 8) != 8) {
        return false;
    }
    const uint8_t real = control_data(d)[7];
    if (d->speed == SPEED_FULL && real != packet_size) {
        if (real != 16 && real != 32 && real != 64) {
            return false;
        }
        input_begin(d, 2);
        fill_endpoint(context(d, INPUT_CONTEXT, 1), 4, real, 0, &d->control, 8);
        return command(input_address(d),
                       TRB_TYPE(TRB_EVALUATE_CONTEXT) | (uint32_t)d->slot << 24) == CODE_SUCCESS;
    }
    return true;
}

/* An endpoint's polling interval as the controller wants it: 2^n * 125 us. */
static uint32_t interval_of(const struct device *d, uint8_t interval)
{
    if (d->speed == SPEED_LOW || d->speed == SPEED_FULL) { /* in ms */
        uint32_t n = 3;
        while (n < 10 && (1u << (n + 1)) <= 8u * interval) {
            n++;
        }
        return n;
    }
    return interval == 0 ? 0 : interval > 16 ? 15 : interval - 1u;
}

/* Turn on the device's keyboards and mice. */
static bool configure(struct device *d)
{
    const int size =
        control(d, REQUEST_GET_DESCRIPTOR, DESCRIPTOR_CONFIGURATION, 0, CONTROL_BUFFER);
    struct hid_interface found[MAX_HIDS];
    uint8_t configuration;
    const size_t count =
        size < 0 ? 0 : hid_find(control_data(d), (size_t)size, found, MAX_HIDS, &configuration);
    if (count == 0) {
        return false;
    }
    uint32_t add = 1, last = 1;
    for (size_t h = 0; h < count; h++) {
        add |= 1u << endpoint_index(&found[h]);
        last = endpoint_index(&found[h]) > last ? endpoint_index(&found[h]) : last;
    }
    input_begin(d, add);
    uint32_t *slot = context(d, INPUT_CONTEXT, 0);
    memcpy(slot, context(d, DEVICE_CONTEXT, 0), 16);
    slot[0] = (slot[0] & ~(0x1fu << 27)) | last << 27;
    for (size_t h = 0; h < count; h++) {
        d->hids[h].about = found[h];
        d->hids[h].errors = 0;
        d->hids[h].repeat_at = 0;
        memset(d->hids[h].held, 0, HID_REPORT_SIZE);
        d->hids[h].length =
            found[h].packet_size < REPORT_BUFFER ? found[h].packet_size : REPORT_BUFFER;
        const size_t offset = (size_t)REPORT_RINGS * PAGE + h * REPORT_RING_TRBS * 16;
        ring_init(&d->hids[h].ring, d->memory + offset, d->address + offset, REPORT_RING_TRBS);
        fill_endpoint(context(d, INPUT_CONTEXT, endpoint_index(&found[h])), 7, found[h].packet_size,
                      interval_of(d, found[h].interval), &d->hids[h].ring, d->hids[h].length);
    }
    if (command(input_address(d), TRB_TYPE(TRB_CONFIGURE_ENDPOINT) | (uint32_t)d->slot << 24) !=
            CODE_SUCCESS ||
        control(d, REQUEST_SET_CONFIGURATION, configuration, 0, 0) < 0) {
        return false;
    }
    for (size_t h = 0; h < count; h++) {
        /* The boot protocol, and a report only when something changes. Some
         * devices refuse the second, and do it anyway. */
        if (control(d, REQUEST_SET_PROTOCOL, 0, found[h].interface, 0) < 0 && !running) {
            return false;
        }
        control(d, REQUEST_SET_IDLE, 0, found[h].interface, 0);
    }
    d->hid_count = count;
    return running;
}

static void add_device(uint8_t port, uint8_t speed)
{
    struct device *d = NULL;
    for (size_t i = 0; i < MAX_DEVICES && d == NULL; i++) {
        d = devices[i].slot == 0 ? &devices[i] : NULL;
    }
    if (d == NULL) {
        log_text("too many devices");
        return;
    }
    uint64_t address;
    uint8_t *memory = dma_alloc(controller, DEVICE_PAGES, &address);
    if (memory == NULL) {
        log_text("out of memory");
        return;
    }
    if (command(0, TRB_TYPE(TRB_ENABLE_SLOT)) != CODE_SUCCESS || awaited.slot == 0) {
        dma_free(controller, DEVICE_PAGES, address);
        return;
    }
    *d = (struct device){
        .slot = awaited.slot, .port = port, .speed = speed, .memory = memory, .address = address};
    ring_init(&d->control, memory + (size_t)CONTROL_RING * PAGE,
              address + (uint64_t)CONTROL_RING * PAGE, TRBS_PER_PAGE);

    console_write("[usb] port ");
    write_dec(port);
    if (!address_device(d)) {
        console_write(": the device does not answer\n");
    } else if (!configure(d)) {
        console_write(": not a keyboard or mouse: not used\n");
    } else {
        for (size_t h = 0; h < d->hid_count; h++) {
            console_write(h == 0 ? ": " : " and ");
            console_write(d->hids[h].about.keyboard ? "keyboard" : "mouse");
            if (!d->hids[h].about.keyboard) {
                mouse_usb_found();
            }
            ask_for_report(d, h);
        }
        console_putc('\n');
        return;
    }
    if (running) {
        remove_device(d);
    }
}

/* ---- Ports ---------------------------------------------------------------- */

/* Write a port's register: `act` besides the bits that keep their value. */
static void write_port(uint32_t port, uint32_t act)
{
    const uint32_t at = operational + OP_PORT(port);
    write_reg(at, (read_reg(at) & PORT_KEEP) | act);
}

/* A device is there: reset the port, which turns it on. False if it left. */
static bool enable_port(uint32_t port)
{
    const uint32_t at = operational + OP_PORT(port);
    sched_sleep(TICKS(100)); /* its power has to settle */
    if ((read_reg(at) & PORT_CONNECTED) == 0) {
        return false;
    }
    if ((read_reg(at) & PORT_ENABLED) == 0) { /* USB 3 ports turn on alone */
        write_port(port, PORT_RESET);
        const uint64_t deadline = pit_ticks() + TICKS(500);
        while ((read_reg(at) & PORT_RESET_CHANGE) == 0 && pit_ticks() < deadline) {
            sched_sleep(1);
        }
        write_port(port, PORT_RESET_CHANGE);
        sched_sleep(TICKS(10));
    }
    return (read_reg(at) & PORT_ENABLED) != 0;
}

static void look_at_ports(void)
{
    for (uint32_t port = 1; port <= port_count && running; port++) {
        const uint32_t at = operational + OP_PORT(port);
        const uint32_t status = read_reg(at);
        const bool replaced = (status & PORT_CONNECT_CHANGE) != 0;
        if ((status & PORT_CHANGES) != 0) {
            write_port(port, status & PORT_CHANGES);
        }
        if (replaced || (status & PORT_CONNECTED) == 0) {
            port_tried[port] = false;
            for (size_t i = 0; i < MAX_DEVICES; i++) {
                if (devices[i].slot != 0 && devices[i].port == port) {
                    remove_device(&devices[i]);
                    console_write("[usb] port ");
                    write_dec(port);
                    console_write(": unplugged\n");
                }
            }
        }
        if ((status & PORT_CONNECTED) != 0 && !port_tried[port]) {
            port_tried[port] = true;
            if (enable_port(port)) {
                add_device((uint8_t)port, (uint8_t)(read_reg(at) >> 10 & 0xf));
            }
        }
    }
}

static void repeat_keys(void)
{
    const uint64_t now = pit_ticks();
    for (size_t i = 0; i < MAX_DEVICES; i++) {
        struct device *d = &devices[i];
        for (size_t h = 0; d->slot != 0 && h < d->hid_count; h++) {
            if (d->hids[h].repeat_at != 0 && now >= d->hids[h].repeat_at) {
                uint8_t codes[2];
                feed_keyboard(codes, hid_keyboard_repeat(d->hids[h].held, codes));
                d->hids[h].repeat_at = now + REPEAT_TICKS;
            }
        }
    }
}

static void restart_endpoints(void)
{
    const uint32_t stopped = stopped_endpoints;
    stopped_endpoints = 0;
    for (size_t i = 0; i < MAX_DEVICES * MAX_HIDS; i++) {
        struct device *d = &devices[i / MAX_HIDS];
        const size_t h = i % MAX_HIDS;
        /* A device that was just unplugged fails too: its port says so. */
        if ((stopped >> i & 1) != 0 && d->slot != 0 && h < d->hid_count &&
            ++d->hids[h].errors <= 10 &&
            restart_endpoint(d, endpoint_index(&d->hids[h].about), &d->hids[h].ring)) {
            ask_for_report(d, h);
        }
    }
}

/* Ticks until a held key repeats, at most a second. */
static uint64_t sleep_ticks(bool interrupts)
{
    uint64_t ticks = interrupts ? 100 : 1;
    const uint64_t now = pit_ticks();
    for (size_t i = 0; i < MAX_DEVICES; i++) {
        for (size_t h = 0; devices[i].slot != 0 && h < devices[i].hid_count; h++) {
            const uint64_t at = devices[i].hids[h].repeat_at;
            if (at != 0 && at < now + ticks) {
                ticks = at > now ? at - now : 1;
            }
        }
    }
    return ticks;
}

static void usb_interrupt(struct interrupt_frame *frame)
{
    (void)frame;
    write_reg(operational + OP_STATUS, STATUS_INTERRUPT);
    write_reg(runtime + RT_MANAGEMENT, 3); /* enabled, and the pending bit cleared */
    if (thread_id != 0) {
        sched_wake(thread_id);
    }
}

static void usb_thread(void *argument)
{
    (void)argument;
    thread_id = sched_current_id();
    irq_register(IDT_IRQ_USB, usb_interrupt);
    const uint8_t vector = IDT_IRQ_BASE + IDT_IRQ_USB;
    const bool interrupts = pci_enable_msi(controller, lapic_id(), vector) ||
                            pci_enable_msix(controller, lapic_id(), vector);
    write_reg(operational + OP_COMMAND, COMMAND_RUN | (interrupts ? COMMAND_INTERRUPTS : 0));
    while (running && !sched_exit_requested()) {
        sched_wait_prepare();
        take_events();
        restart_endpoints();
        look_at_ports();
        looked = true;
        repeat_keys();
        if ((read_reg(operational + OP_STATUS) & (STATUS_FATAL | STATUS_HALTED)) != 0) {
            log_text("the controller failed; its devices are gone");
            break;
        }
        sched_sleep_unless_woken(sleep_ticks(interrupts));
    }
    running = false;
    write_reg(operational + OP_COMMAND, 0); /* its memory is never freed */
    thread_id = 0;
}

/* ---- The controller ------------------------------------------------------- */

/* Wait for a register's bits; firmware and hardware both may take a while. */
static bool wait_for(uint32_t offset, uint32_t bits, bool set, uint64_t ms)
{
    const uint64_t deadline = pit_ticks() + TICKS(ms);
    while (((read_reg(offset) & bits) != 0) != set) {
        if (pit_ticks() > deadline) {
            return false;
        }
        __asm__ volatile("pause");
    }
    return true;
}

/* Firmware that drives the controller itself, to make a USB keyboard look
 * like a PS/2 one, has to be told to stop. */
static void take_from_firmware(void)
{
    uint32_t at = (read_reg(CAP_CCPARAMS1) >> 16) * 4;
    for (int seen = 0; at != 0 && at < MMIO_PAGES * PAGE - 8 && seen < 64; seen++) {
        const uint32_t head = read_reg(at);
        if ((head & 0xff) == EXTENDED_LEGACY) {
            write_reg(at, head | LEGACY_SYSTEM);
            if (!wait_for(at, LEGACY_FIRMWARE, false, 1000)) {
                write_reg(at, (read_reg(at) & ~LEGACY_FIRMWARE) | LEGACY_SYSTEM);
            }
            write_reg(at + 4, (read_reg(at + 4) & LEGACY_SMI_KEEP) | LEGACY_SMI_CLEAR);
            return;
        }
        const uint32_t next = (head >> 8 & 0xff) * 4;
        at = next == 0 ? 0 : at + next;
    }
}

static bool refuse(const char *why)
{
    log_text(why);
    return false;
}

/* Pages the controller wants for itself. */
static bool give_scratchpads(uint32_t count)
{
    uint64_t address;
    if (count == 0) {
        return true;
    }
    uint64_t *list = dma_alloc(controller, 2, &address); /* up to 1023 entries */
    if (list == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (dma_alloc(controller, 1, &list[i]) == NULL) {
            return false;
        }
    }
    contexts[0] = address;
    return true;
}

static bool attach(const struct pci_function *function)
{
    if (controller != NULL) {
        return false; /* one controller */
    }
    const uint64_t bar = pci_memory_bar(function, 0);
    if (bar == 0) {
        return refuse("BAR0 is not a memory BAR");
    }
    controller = function;
    pci_enable(function, PCI_COMMAND_MEMORY | PCI_COMMAND_BUS_MASTER);
    registers = (volatile uint8_t *)(uintptr_t)vmm_map_mmio(bar, MMIO_PAGES);
    operational = read_reg(CAP_LENGTH) & 0xff;
    runtime = read_reg(CAP_RUNTIME) & ~0x1fu;
    doorbells = read_reg(CAP_DOORBELLS) & ~3u;
    const uint32_t params1 = read_reg(CAP_PARAMS1), params2 = read_reg(CAP_PARAMS2);
    const uint32_t features = read_reg(CAP_CCPARAMS1);
    context_size = (features & CC_BIG_CONTEXT) != 0 ? 64 : 32;
    port_count = params1 >> 24 < MAX_PORTS ? params1 >> 24 : MAX_PORTS;
    const uint32_t slots = params1 & 0xff;
    if (port_count == 0 || slots == 0 || runtime > MMIO_PAGES * PAGE - 0x40 ||
        doorbells > MMIO_PAGES * PAGE - 4 * 256) {
        return refuse("the controller's registers make no sense");
    }
    take_from_firmware();
    write_reg(operational + OP_COMMAND, 0);
    if (!wait_for(operational + OP_STATUS, STATUS_HALTED, true, 100)) {
        return refuse("the controller does not stop");
    }
    write_reg(operational + OP_COMMAND, COMMAND_RESET);
    if (!wait_for(operational + OP_COMMAND, COMMAND_RESET, false, 1000) ||
        !wait_for(operational + OP_STATUS, STATUS_NOT_READY, false, 1000)) {
        return refuse("the controller does not come out of reset");
    }
    if ((read_reg(operational + OP_PAGE_SIZE) & 1) == 0) {
        return refuse("the controller does not use 4 KiB pages");
    }

    uint64_t contexts_address, commands_address, events_address, table_address;
    contexts = dma_alloc(function, 1, &contexts_address);
    uint8_t *command_trbs = dma_alloc(function, 1, &commands_address);
    uint8_t *event_trbs = dma_alloc(function, 1, &events_address);
    uint64_t *table = dma_alloc(function, 1, &table_address);
    if (contexts == NULL || command_trbs == NULL || event_trbs == NULL || table == NULL ||
        !give_scratchpads((params2 >> 21 & 0x1f) << 5 | params2 >> 27)) {
        return refuse("out of memory");
    }
    if ((features & CC_64BIT) == 0 &&
        ((contexts_address | commands_address | events_address | table_address) >> 32) != 0) {
        return refuse("the controller cannot reach memory above 4 GiB");
    }
    ring_init(&commands, command_trbs, commands_address, TRBS_PER_PAGE);
    events = (struct ring){.trbs = (volatile struct trb *)(volatile void *)event_trbs,
                           .address = events_address,
                           .count = TRBS_PER_PAGE,
                           .cycle = 1};
    table[0] = events_address; /* one segment */
    table[1] = TRBS_PER_PAGE;
    write_reg(operational + OP_CONFIG, slots);
    write_reg64(operational + OP_CONTEXTS, contexts_address);
    write_reg64(operational + OP_RING_CONTROL, commands_address | 1);
    write_reg(runtime + RT_TABLE_SIZE, 1);
    write_reg64(runtime + RT_DEQUEUE, events_address);
    write_reg64(runtime + RT_TABLE, table_address);
    write_reg(runtime + RT_MODERATION, 4000); /* at most one a millisecond */
    write_reg(runtime + RT_MANAGEMENT, 2);
    for (uint32_t port = 1; port <= port_count; port++) {
        if ((read_reg(operational + OP_PORT(port)) & PORT_POWER) == 0) {
            write_port(port, PORT_POWER);
        }
    }
    running = true;
    console_write("[usb] xHCI controller, ");
    write_dec(port_count);
    console_write(" ports\n");
    return true;
}

bool xhci_present(void)
{
    return running;
}

void xhci_start(void)
{
    if (!running) {
        return;
    }
    if (sched_spawn("usb", usb_thread, NULL) == 0) {
        log_text("cannot start the thread for the ports");
        return;
    }
    const uint64_t deadline = pit_ticks() + TICKS(3000);
    while (!looked && running && pit_ticks() < deadline) {
        sched_sleep(1);
    }
}

static const struct pci_match xhci_matches[] = {PCI_MATCH_CLASS(0x0c, 0x03, 0x30)};
const struct pci_driver xhci_driver = {"xhci", xhci_matches, 1, attach};
