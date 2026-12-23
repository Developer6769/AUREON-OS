/*
 * drivers/storage/nvme.c - NVMe disks. See nvme.h.
 *
 * Register and command layouts are those of the NVM Express Base
 * Specification 1.4: a command is written to a submission queue and its
 * doorbell rung; the controller answers in the completion queue, whose
 * entries carry a phase bit that flips each time round the ring, so a new
 * one is told from an old one.
 */
#include "drivers/storage/nvme.h"

#include "drivers/pci/pci.h"
#include "drivers/timer/pit.h"
#include "kernel/block.h"
#include "kernel/console.h"
#include "kernel/sched.h"
#include "lib/format.h"
#include "lib/string.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#include <stddef.h>
#include <stdint.h>

#define REG_CAP  0x00 /* 64 bits */
#define REG_CC   0x14
#define REG_CSTS 0x1c
#define REG_AQA  0x24
#define REG_ASQ  0x28 /* 64 bits */
#define REG_ACQ  0x30 /* 64 bits */
#define DOORBELL 0x1000

#define CC_ENABLE      (1u << 0)
#define CC_ENTRY_SIZES (6u << 16 | 4u << 20) /* 64-byte commands, 16-byte completions */
#define CSTS_READY     (1u << 0)
#define CSTS_FATAL     (1u << 1)

#define ADMIN_CREATE_SQ 0x01
#define ADMIN_CREATE_CQ 0x05
#define ADMIN_IDENTIFY  0x06
#define NVM_FLUSH       0x00
#define NVM_WRITE       0x01
#define NVM_READ        0x02

#define IDENTIFY_NAMESPACE  0
#define IDENTIFY_CONTROLLER 1

#define STATUS_DO_NOT_RETRY (1u << 14)

#define ENTRIES             16 /* in each queue */
#define PAGE_BYTES          4096u
#define SECTORS_PER_BOUNCE  (PAGE_BYTES / BLOCK_SECTOR_SIZE)
#define TIMEOUT_TICKS       500  /* 5 s at 100 Hz */
#define FLUSH_TIMEOUT_TICKS 3000 /* 30 s */
/* shortcut: only namespace 1 is looked at; list them (Identify, CNS 2) once
 * a disk with several has to be used. */
#define NAMESPACE 1

struct command {
    uint32_t opcode; /* and the command id in the upper half */
    uint32_t namespace_id;
    uint32_t reserved[4];
    uint64_t data[2]; /* physical pages (PRP 1 and 2) */
    uint32_t dword10, dword11, dword12, dword13, dword14, dword15;
};
_Static_assert(sizeof(struct command) == 64, "an NVMe command is 64 bytes");

struct completion {
    uint32_t result, reserved;
    uint32_t queue; /* the submission queue's head and id */
    uint32_t id_and_status;
};

struct queue {
    struct command *commands;
    volatile struct completion *completions;
    uint64_t commands_phys, completions_phys;
    uint32_t tail, head;
    uint32_t phase; /* that a new completion carries */
};

static volatile uint8_t *registers;
static uint32_t doorbell_step;
static struct queue queues[2]; /* admin, I/O */
static uint16_t next_id;
static uint8_t *bounce;
static uint64_t bounce_phys;
static struct mutex nvme_mutex = MUTEX_INIT("nvme");
static bool lost; /* stopped answering: turned off, and never used again */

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

static bool wait_ready(bool ready, uint64_t ticks)
{
    const uint64_t deadline = pit_ticks() + ticks;
    for (;;) {
        const uint32_t status = read_reg(REG_CSTS);
        if (status == UINT32_MAX || (ready && (status & CSTS_FATAL) != 0)) {
            return false; /* gone from the bus, or failed */
        }
        if (((status & CSTS_READY) != 0) == ready) {
            return true;
        }
        if (pit_ticks() > deadline) {
            return false;
        }
        sched_yield();
    }
}

/* Run one command on queue `index` and wait for its answer: its status,
 * 0 for success, or UINT32_MAX if none came. */
static uint32_t run_once(unsigned int index, struct command command)
{
    struct queue *q = &queues[index];
    const uint16_t id = next_id++;
    command.opcode |= (uint32_t)id << 16;
    q->commands[q->tail] = command;
    q->tail = (q->tail + 1) % ENTRIES;
    __asm__ volatile("sfence" ::: "memory"); /* the command before the doorbell */
    write_reg(DOORBELL + 2 * index * doorbell_step, q->tail);

    volatile struct completion *c = &q->completions[q->head];
    const bool flush = index == 1 && (command.opcode & 0xff) == NVM_FLUSH;
    const uint64_t deadline = pit_ticks() + (flush ? FLUSH_TIMEOUT_TICKS : TIMEOUT_TICKS);
    /* shortcut: polled, giving way to other threads; use an MSI-X interrupt
     * (pci_enable_msix) once the CPU time spent here matters. */
    while (((c->id_and_status >> 16) & 1) != q->phase) {
        if (pit_ticks() > deadline) {
            return UINT32_MAX;
        }
        sched_yield();
    }
    const uint32_t answer = c->id_and_status;
    q->head = (q->head + 1) % ENTRIES;
    if (q->head == 0) {
        q->phase ^= 1;
    }
    write_reg(DOORBELL + (2 * index + 1) * doorbell_step, q->head);
    return (uint16_t)answer == id ? answer >> 17 : UINT32_MAX;
}

/* The same, tried once more if the disk says that may help. After no answer
 * the controller is turned off: it might still write to the bounce page. */
static bool run(unsigned int index, const struct command *command)
{
    for (int attempt = 0; attempt < 2 && !lost; attempt++) {
        const uint32_t status = run_once(index, *command);
        if (status == 0) {
            return true;
        }
        if (status == UINT32_MAX) {
            lost = true;
            write_reg(REG_CC, 0);
            console_write("[nvme] the disk stopped answering; no more requests go to it\n");
        } else if ((status & STATUS_DO_NOT_RETRY) != 0) {
            return false;
        }
    }
    return false;
}

static bool transfer(uint64_t lba, uint32_t count, uint8_t *buffer, bool write)
{
    mutex_lock(&nvme_mutex);
    bool ok = true;
    while (ok && count > 0) {
        const uint32_t n = count < SECTORS_PER_BOUNCE ? count : SECTORS_PER_BOUNCE;
        const size_t bytes = (size_t)n * BLOCK_SECTOR_SIZE;
        if (write) {
            memcpy(bounce, buffer, bytes);
        }
        const struct command command = {.opcode = write ? NVM_WRITE : NVM_READ,
                                        .namespace_id = NAMESPACE,
                                        .data = {bounce_phys, 0},
                                        .dword10 = (uint32_t)lba,
                                        .dword11 = (uint32_t)(lba >> 32),
                                        .dword12 = n - 1};
        ok = run(1, &command);
        if (ok && !write) {
            memcpy(buffer, bounce, bytes);
        }
        lba += n;
        count -= n;
        buffer += bytes;
    }
    mutex_unlock(&nvme_mutex);
    return ok;
}

static bool nvme_read(void *context, uint64_t lba, uint32_t count, void *buffer)
{
    (void)context;
    return transfer(lba, count, buffer, false);
}

static bool nvme_write(void *context, uint64_t lba, uint32_t count, const void *buffer)
{
    (void)context;
    return transfer(lba, count, (uint8_t *)(uintptr_t)buffer, true);
}

static bool nvme_flush(void *context)
{
    (void)context;
    const struct command command = {.opcode = NVM_FLUSH, .namespace_id = NAMESPACE};
    mutex_lock(&nvme_mutex);
    const bool ok = run(1, &command);
    mutex_unlock(&nvme_mutex);
    return ok;
}

/* A zeroed page for the controller, or NULL. */
static void *new_page(uint64_t *physical)
{
    *physical = pmm_alloc_page();
    if (*physical == PMM_NO_PAGE) {
        return NULL;
    }
    void *page = pmm_physical_to_virtual(*physical);
    memset(page, 0, PAGE_BYTES);
    return page;
}

/* Their pages are kept if a later step fails: the controller may have been
 * told of them. */
static bool make_queue(struct queue *q)
{
    q->commands = new_page(&q->commands_phys);
    q->completions = new_page(&q->completions_phys);
    q->tail = q->head = 0;
    q->phase = 1;
    return q->commands != NULL && q->completions != NULL;
}

static bool identify(uint32_t what, uint32_t namespace_id)
{
    const struct command command = {.opcode = ADMIN_IDENTIFY,
                                    .namespace_id = namespace_id,
                                    .data = {bounce_phys, 0},
                                    .dword10 = what};
    return run(0, &command);
}

static bool create_io_queues(void)
{
    const uint32_t size_and_id = (ENTRIES - 1) << 16 | 1;
    const struct command completions = {.opcode = ADMIN_CREATE_CQ,
                                        .data = {queues[1].completions_phys, 0},
                                        .dword10 = size_and_id,
                                        .dword11 = 1}; /* contiguous, no interrupt */
    const struct command commands = {.opcode = ADMIN_CREATE_SQ,
                                     .data = {queues[1].commands_phys, 0},
                                     .dword10 = size_and_id,
                                     .dword11 = 1u << 16 | 1}; /* answers in queue 1 */
    return run(0, &completions) && run(0, &commands);
}

static uint64_t get64(const uint8_t *p)
{
    uint64_t value;
    memcpy(&value, p, sizeof value);
    return value;
}

static bool give_up(const char *why)
{
    console_write("[nvme] ");
    console_write(why);
    console_putc('\n');
    return false;
}

bool nvme_init(void)
{
    const struct pci_function *controller = pci_find_class(0x01, 0x08, 0x02);
    if (controller == NULL) {
        return false; /* nothing to say: most machines the tests use have none */
    }
    const uint64_t bar = pci_memory_bar(controller, 0);
    if (bar == 0) {
        return give_up("BAR0 is not a memory BAR");
    }
    pci_write32(controller, PCI_REG_COMMAND,
                (pci_read32(controller, PCI_REG_COMMAND) & 0xffffu) | PCI_COMMAND_MEMORY |
                    PCI_COMMAND_BUS_MASTER | PCI_COMMAND_NO_INTERRUPTS);
    registers = (volatile uint8_t *)(uintptr_t)vmm_map_mmio(bar, 1);
    const uint32_t cap_low = read_reg(REG_CAP), cap_high = read_reg(REG_CAP + 4);
    doorbell_step = 4u << (cap_high & 0xf);
    if ((cap_low & 0xffff) + 1 < ENTRIES || ((cap_high >> 16) & 0xf) != 0) {
        return give_up("the controller's queues or pages are of a size not supported");
    }
    /* The registers, then the doorbells of two pairs of queues. */
    const uint32_t bytes = DOORBELL + 4 * doorbell_step;
    registers =
        (volatile uint8_t *)(uintptr_t)vmm_map_mmio(bar, (bytes + PAGE_BYTES - 1) / PAGE_BYTES);
    /* How long it may take to start or stop: in units of 500 ms. */
    const uint64_t start_ticks = (((uint64_t)cap_low >> 24) + 1) * 50;
    write_reg(REG_CC, 0); /* off, whatever the firmware left running */
    if (!wait_ready(false, start_ticks)) {
        return give_up("the controller does not stop");
    }
    bounce = new_page(&bounce_phys);
    if (bounce == NULL || !make_queue(&queues[0]) || !make_queue(&queues[1])) {
        return give_up("out of memory");
    }
    write_reg(REG_AQA, (ENTRIES - 1) << 16 | (ENTRIES - 1));
    write_reg64(REG_ASQ, queues[0].commands_phys);
    write_reg64(REG_ACQ, queues[0].completions_phys);
    write_reg(REG_CC, CC_ENABLE | CC_ENTRY_SIZES);
    if (!wait_ready(true, start_ticks)) {
        return give_up("the controller does not start");
    }

    struct block_device device = {.name = "nvme0",
                                  .sector_size = BLOCK_SECTOR_SIZE,
                                  .read = nvme_read,
                                  .write = nvme_write,
                                  .flush = nvme_flush};
    if (!identify(IDENTIFY_CONTROLLER, 0)) {
        return give_up("the controller did not answer IDENTIFY");
    }
    memcpy(device.model, bounce + 24, 40); /* space-padded */
    for (size_t n = 40; n > 0 && device.model[n - 1] == ' '; n--) {
        device.model[n - 1] = '\0';
    }
    if (!identify(IDENTIFY_NAMESPACE, NAMESPACE)) {
        return give_up("no namespace 1");
    }
    device.sectors = get64(bounce);
    const uint8_t *format = bounce + 128 + 4 * (bounce[26] & 0xf); /* the one in use */
    if (device.sectors == 0) {
        return give_up("namespace 1 is empty");
    }
    if (format[2] != 9 || format[0] != 0 || format[1] != 0) {
        return give_up("the disk's sectors are not 512 bytes without metadata");
    }
    if (!create_io_queues()) {
        return give_up("cannot make the I/O queues");
    }
    if (!block_register(&device)) {
        return give_up("the disk could not be registered as a block device");
    }
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    console_write("[block] nvme0: \"");
    console_write(device.model);
    console_write("\", ");
    format_dec_u64(number, sizeof number, device.sectors / 2048);
    console_write(number);
    console_write(" MiB\n");
    return true;
}
