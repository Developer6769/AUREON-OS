/*
 * drivers/storage/ahci.c - SATA disks through AHCI. See ahci.h.
 *
 * Memory for one port, in one physical page: the command list (32 headers
 * of 32 bytes; only slot 0 is used) at 0, the received-FIS area (256
 * bytes) at 0x400, and slot 0's command table (a 64-byte command FIS, the
 * ATAPI command, reserved space, then one PRD entry) at 0x500. A second
 * page is the bounce buffer for data: 8 sectors per command.
 */
#include "drivers/storage/ahci.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/idt.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/lapic.h"
#include "drivers/pci/pci.h"
#include "drivers/timer/pit.h"
#include "kernel/block.h"
#include "kernel/console.h"
#include "kernel/sched.h"
#include "lib/format.h"
#include "lib/spinlock.h"
#include "lib/string.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Generic host control registers. */
#define HBA_CAP 0x00
#define HBA_GHC 0x04
#define HBA_IS  0x08
#define HBA_PI  0x0c

#define CAP_64BIT (1u << 31)

#define GHC_AHCI_ENABLE      (1u << 31)
#define GHC_INTERRUPT_ENABLE (1u << 1)

/* Port registers, at 0x100 + 0x80 * port. */
#define PORT_CLB  0x00
#define PORT_CLBU 0x04
#define PORT_FB   0x08
#define PORT_FBU  0x0c
#define PORT_IS   0x10
#define PORT_IE   0x14
#define PORT_CMD  0x18
#define PORT_TFD  0x20
#define PORT_SIG  0x24
#define PORT_SSTS 0x28
#define PORT_SCTL 0x2c
#define PORT_SERR 0x30
#define PORT_CI   0x38

#define CMD_ST  (1u << 0)
#define CMD_FRE (1u << 4)
#define CMD_FR  (1u << 14)
#define CMD_CR  (1u << 15)

#define TFD_ERR  (1u << 0)
#define TFD_DRQ  (1u << 3)
#define TFD_BUSY (1u << 7)

#define IS_TASK_FILE_ERROR (1u << 30)
/* A port's interrupts: a register FIS from the device (a command done),
 * PIO and DMA setup, set device bits, a task file error. */
#define IE_COMMANDS ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | IS_TASK_FILE_ERROR)

#define SIG_SATA_DISK 0x00000101u

#define FIS_REG_H2D 0x27

#define ATA_IDENTIFY        0xec
#define ATA_READ_DMA_EXT    0x25
#define ATA_WRITE_DMA_EXT   0x35
#define ATA_FLUSH_CACHE_EXT 0xea

#define SECTORS_PER_BOUNCE     (PAGING_PAGE_SIZE_BYTES / AHCI_SECTOR_SIZE)
#define PAGING_PAGE_SIZE_BYTES 4096u
#define TIMEOUT_TICKS          300  /* 3 s at 100 Hz */
#define FLUSH_TIMEOUT_TICKS    3000 /* 30 s: a full cache takes a hard disk that long */

struct command_header {
    uint16_t flags; /* FIS length in dwords (bits 0-4), W (bit 6) */
    uint16_t prd_count;
    volatile uint32_t bytes_done;
    uint32_t table_low, table_high;
    uint32_t reserved[4];
};
_Static_assert(sizeof(struct command_header) == 32, "AHCI command header is 32 bytes");

struct prd_entry {
    uint32_t data_low, data_high;
    uint32_t reserved;
    uint32_t byte_count; /* bytes - 1, bit 31: interrupt on completion */
};

static volatile uint8_t *hba;
static volatile uint8_t *port;
static uint8_t *memory; /* the port's page, through the HHDM */
static uint64_t memory_phys;
static uint8_t *bounce;
static uint64_t bounce_phys;
static struct ahci_disk_info disk;
static bool ready;
static const struct pci_function *controller;
static unsigned int port_index;
/* With MSI: a waiting command sleeps until the interrupt wakes it. */
static bool use_interrupts;
/* No thread waits (not 0: that is thread 0, the shell, which runs disk
 * commands too). */
#define NO_WAITER UINT32_MAX
static volatile uint32_t waiter = NO_WAITER; /* the thread a command is waiting in */
static volatile uint32_t seen_status;        /* port IS bits the handler cleared */
static volatile uint64_t interrupts;
static uint64_t errors; /* commands that failed, second tries included */
static bool port_lost;  /* the port did not restart: its memory may be in use */
/* A thread is using the port. A mutex: waiters sleep, and sched_kill()
 * never ends its holder halfway through a command. */
static struct mutex port_mutex = MUTEX_INIT("ahci port");

static uint32_t read_reg(volatile uint8_t *base, uint32_t offset)
{
    return *(volatile uint32_t *)(volatile void *)(base + offset);
}

static void write_reg(volatile uint8_t *base, uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(volatile void *)(base + offset) = value;
}

/* Wait until (register & mask) == value, up to the timeout. */
static bool wait_for(uint32_t offset, uint32_t mask, uint32_t value)
{
    const uint64_t deadline = pit_ticks() + TIMEOUT_TICKS;
    while ((read_reg(port, offset) & mask) != value) {
        if (pit_ticks() > deadline) {
            return false;
        }
    }
    return true;
}

static bool stop_port(void)
{
    /* The command list first: FRE may only go off once it has stopped. */
    write_reg(port, PORT_CMD, read_reg(port, PORT_CMD) & ~CMD_ST);
    if (!wait_for(PORT_CMD, CMD_CR, 0)) {
        return false;
    }
    write_reg(port, PORT_CMD, read_reg(port, PORT_CMD) & ~CMD_FRE);
    return wait_for(PORT_CMD, CMD_FR, 0);
}

static void run_port(void)
{
    write_reg(port, PORT_SERR, 0xffffffffu);
    write_reg(port, PORT_IS, 0xffffffffu);
    write_reg(port, PORT_CMD, read_reg(port, PORT_CMD) | CMD_FRE);
    write_reg(port, PORT_CMD, read_reg(port, PORT_CMD) | CMD_ST);
}

/*
 * After a failed command the port takes no other until it is restarted, and
 * one that timed out may still be moving data through the bounce page.
 * Stopping the port ends both (AHCI 1.3.1, 6.2.2); a disk still busy then
 * has its link reset. False if it does not come back: the disk is lost.
 */
static bool recover_port(void)
{
    const bool stopped = stop_port();
    if (!stopped || (read_reg(port, PORT_TFD) & (TFD_BUSY | TFD_DRQ)) != 0) {
        const uint32_t control = read_reg(port, PORT_SCTL) & ~0xfu;
        write_reg(port, PORT_SCTL, control | 1); /* COMRESET, for 1 ms at least */
        const uint64_t until = pit_ticks() + 2;
        while (pit_ticks() < until) {
            cpu_pause();
        }
        write_reg(port, PORT_SCTL, control);
        if (!wait_for(PORT_SSTS, 0xf, 3) || !wait_for(PORT_CMD, CMD_CR, 0)) {
            return false;
        }
    }
    run_port();
    return wait_for(PORT_TFD, TFD_BUSY | TFD_DRQ, 0);
}

/*
 * Run one command from slot 0: `command` on `count` sectors at `lba`,
 * moving `bytes` through the bounce page (none if 0).
 */
static bool try_command(uint8_t command, uint64_t lba, uint32_t count, uint32_t bytes, bool write)
{
    if (!wait_for(PORT_TFD, TFD_BUSY | TFD_DRQ, 0)) {
        return false;
    }
    struct command_header *header = (struct command_header *)(void *)memory;
    *header = (struct command_header){
        .flags = (uint16_t)(5 | (write ? 1u << 6 : 0)), /* a 20-byte FIS */
        .prd_count = bytes > 0 ? 1 : 0,
        .table_low = (uint32_t)(memory_phys + 0x500),
        .table_high = (uint32_t)((memory_phys + 0x500) >> 32),
    };
    uint8_t *table = memory + 0x500;
    for (size_t i = 0; i < 0x80 + sizeof(struct prd_entry); i++) {
        table[i] = 0;
    }
    uint8_t *fis = table;
    fis[0] = FIS_REG_H2D;
    fis[1] = 1u << 7; /* a command, not device control */
    fis[2] = command;
    fis[4] = (uint8_t)lba;
    fis[5] = (uint8_t)(lba >> 8);
    fis[6] = (uint8_t)(lba >> 16);
    fis[7] = 1u << 6; /* LBA mode */
    fis[8] = (uint8_t)(lba >> 24);
    fis[9] = (uint8_t)(lba >> 32);
    fis[10] = (uint8_t)(lba >> 40);
    fis[12] = (uint8_t)count;
    fis[13] = (uint8_t)(count >> 8);
    if (bytes > 0) {
        struct prd_entry *prd = (struct prd_entry *)(void *)(table + 0x80);
        prd->data_low = (uint32_t)bounce_phys;
        prd->data_high = (uint32_t)(bounce_phys >> 32);
        prd->byte_count = bytes - 1;
    }
    write_reg(port, PORT_IS, 0xffffffffu);
    seen_status = 0;
    /* Sleep only where interrupts are on (not in a panic or at shutdown). */
    const bool sleep = use_interrupts && (cpu_read_rflags() & (1u << 9)) != 0;
    waiter = sleep ? sched_current_id() : NO_WAITER;
    if (sleep) {
        sched_wait_prepare(); /* the completion interrupt may come before the sleep */
    }
    write_reg(port, PORT_CI, 1);
    const uint64_t deadline =
        pit_ticks() + (command == ATA_FLUSH_CACHE_EXT ? FLUSH_TIMEOUT_TICKS : TIMEOUT_TICKS);
    bool ok = true;
    for (;;) {
        if (((read_reg(port, PORT_IS) | seen_status) & IS_TASK_FILE_ERROR) != 0) {
            ok = false;
            break;
        }
        if ((read_reg(port, PORT_CI) & 1) == 0) {
            break;
        }
        if (pit_ticks() > deadline) {
            ok = false;
            break;
        }
        if (sleep) {
            /* Until the interrupt (sched_wake() notes it even if it came
             * after the check above), or the deadline's tick. */
            const uint64_t now = pit_ticks();
            sched_sleep_unless_woken(now < deadline ? deadline - now + 1 : 1);
            sched_wait_prepare();
        }
    }
    waiter = NO_WAITER;
    return ok && (read_reg(port, PORT_TFD) & TFD_ERR) == 0;
}

/* The same, with the port restarted after a failure and the command tried
 * once more (reading, writing or flushing twice does no harm). */
static bool run_command(uint8_t command, uint64_t lba, uint32_t count, uint32_t bytes, bool write)
{
    for (int attempt = 0; attempt < 2 && !port_lost; attempt++) {
        if (try_command(command, lba, count, bytes, write)) {
            return true;
        }
        errors++;
        if (!recover_port()) {
            port_lost = true;
            console_write("[ahci] the disk stopped answering; no more requests go to it\n");
        }
    }
    return false;
}

static void write_hex32(const char *label, uint32_t value)
{
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];
    format_hex_u64(hex, sizeof hex, value, 8);
    console_write(label);
    console_write(hex);
}

/* Start port `index` and IDENTIFY its disk. */
static bool start_port(unsigned int index)
{
    port = hba + 0x100 + 0x80 * index;
    port_index = index;
    if (!stop_port()) {
        return false;
    }
    for (size_t i = 0; i < PAGING_PAGE_SIZE_BYTES; i++) {
        memory[i] = 0;
    }
    write_reg(port, PORT_CLB, (uint32_t)memory_phys);
    write_reg(port, PORT_CLBU, (uint32_t)(memory_phys >> 32));
    write_reg(port, PORT_FB, (uint32_t)(memory_phys + 0x400));
    write_reg(port, PORT_FBU, (uint32_t)((memory_phys + 0x400) >> 32));
    write_reg(port, PORT_IE, 0);
    port_lost = false;
    run_port();

    if (!run_command(ATA_IDENTIFY, 0, 0, AHCI_SECTOR_SIZE, false)) {
        return false;
    }
    const uint16_t *words = (const uint16_t *)(const void *)bounce;
    disk.sectors = (uint64_t)words[100] | (uint64_t)words[101] << 16 | (uint64_t)words[102] << 32 |
                   (uint64_t)words[103] << 48;
    if (disk.sectors == 0) {
        disk.sectors = (uint64_t)words[60] | (uint64_t)words[61] << 16;
    }
    /* The model: words 27-46, two characters each, high byte first. */
    for (unsigned int i = 0; i < 20; i++) {
        disk.model[2 * i] = (char)(words[27 + i] >> 8);
        disk.model[2 * i + 1] = (char)words[27 + i];
    }
    size_t length = 40;
    while (length > 0 && disk.model[length - 1] == ' ') {
        length--;
    }
    disk.model[length] = '\0';
    disk.port = index;
    return true;
}

static bool transfer(uint64_t lba, uint32_t count, uint8_t *buffer, bool write);

static bool block_read_ahci(void *context, uint64_t lba, uint32_t count, void *buffer)
{
    (void)context;
    return transfer(lba, count, buffer, false);
}

static bool block_write_ahci(void *context, uint64_t lba, uint32_t count, const void *buffer)
{
    (void)context;
    return transfer(lba, count, (uint8_t *)(uintptr_t)buffer, true);
}

static void lock(void);
static void unlock(void);

static bool block_flush_ahci(void *context)
{
    (void)context;
    lock();
    const bool ok = run_command(ATA_FLUSH_CACHE_EXT, 0, 0, 0, false);
    unlock();
    return ok;
}

/* The disk, for the VFS: block device ahci0. */
static void register_disk(void)
{
    struct block_device device = {.name = "ahci0",
                                  .sector_size = AHCI_SECTOR_SIZE,
                                  .sectors = disk.sectors,
                                  .read = block_read_ahci,
                                  .write = block_write_ahci,
                                  .flush = block_flush_ahci};
    for (size_t i = 0; i < BLOCK_MODEL_MAX && disk.model[i] != '\0'; i++) {
        device.model[i] = disk.model[i];
    }
    if (!block_register(&device)) {
        console_write("[ahci] the disk could not be registered as a block device\n");
        return;
    }
    console_write("[block] ahci0: the AHCI disk, 512-byte sectors\n");
}

bool ahci_init(void)
{
    controller = pci_find_class(0x01, 0x06, 0x01);
    if (controller == NULL) {
        console_write("[ahci] no AHCI controller\n");
        return false;
    }
    const uint32_t bar = pci_read32(controller, PCI_REG_BAR(5));
    if ((bar & 1) != 0 || (bar & ~0xfffu) == 0) {
        console_write("[ahci] BAR5 is not a memory BAR\n");
        return false;
    }
    /* Memory space and bus mastering on, the legacy interrupt off. */
    pci_write32(controller, PCI_REG_COMMAND,
                (pci_read32(controller, PCI_REG_COMMAND) & 0xffffu) | PCI_COMMAND_MEMORY |
                    PCI_COMMAND_BUS_MASTER | PCI_COMMAND_NO_INTERRUPTS);
    hba = (volatile uint8_t *)(uintptr_t)vmm_map_mmio(bar & ~0xfffu, 2);
    write_reg(hba, HBA_GHC, read_reg(hba, HBA_GHC) | GHC_AHCI_ENABLE);

    memory_phys = pmm_alloc_page();
    bounce_phys = pmm_alloc_page();
    if (memory_phys == PMM_NO_PAGE || bounce_phys == PMM_NO_PAGE) {
        console_write("[ahci] out of memory\n");
        return false;
    }
    if ((read_reg(hba, HBA_CAP) & CAP_64BIT) == 0 && ((memory_phys | bounce_phys) >> 32) != 0) {
        /* shortcut: the page allocator cannot be asked for low memory; give
         * it a limit once such a controller turns up. */
        console_write("[ahci] the controller cannot reach memory above 4 GiB\n");
        pmm_free_page(memory_phys);
        pmm_free_page(bounce_phys);
        return false;
    }
    memory = pmm_physical_to_virtual(memory_phys);
    bounce = pmm_physical_to_virtual(bounce_phys);

    const uint32_t implemented = read_reg(hba, HBA_PI);
    write_hex32("[ahci] controller at ", bar & ~0xfffu);
    write_hex32(", ports implemented ", implemented);
    console_write("\n");
    for (unsigned int i = 0; i < 32; i++) {
        if ((implemented & (1u << i)) == 0) {
            continue;
        }
        volatile uint8_t *p = hba + 0x100 + 0x80 * i;
        const uint32_t status = read_reg(p, PORT_SSTS);
        /* A device present with the link up, and a disk, not a CD drive. */
        if ((status & 0xf) != 3 || read_reg(p, PORT_SIG) != SIG_SATA_DISK) {
            continue;
        }
        if (start_port(i)) {
            char number[FORMAT_DEC_U64_BUFFER_SIZE];
            console_write("[ahci] port ");
            format_dec_u64(number, sizeof number, i);
            console_write(number);
            console_write(": \"");
            console_write(disk.model);
            console_write("\", ");
            format_dec_u64(number, sizeof number, disk.sectors * AHCI_SECTOR_SIZE / 1024 / 1024);
            console_write(number);
            console_write(" MiB\n");
            ready = true;
            register_disk();
            return true;
        }
        console_write("[ahci] a disk did not answer IDENTIFY\n");
    }
    console_write("[ahci] no SATA disk attached\n");
    return false;
}

bool ahci_disk(struct ahci_disk_info *info)
{
    if (ready) {
        *info = disk;
    }
    return ready;
}

/* One thread at a time, whichever CPU it runs on. */
static void lock(void)
{
    mutex_lock(&port_mutex);
}

static void unlock(void)
{
    mutex_unlock(&port_mutex);
}

static bool transfer(uint64_t lba, uint32_t count, uint8_t *buffer, bool write)
{
    if (!ready || lba > disk.sectors || count > disk.sectors - lba) {
        return false;
    }
    lock();
    bool ok = true;
    while (ok && count > 0) {
        const uint32_t n = count < SECTORS_PER_BOUNCE ? count : SECTORS_PER_BOUNCE;
        const uint32_t bytes = n * AHCI_SECTOR_SIZE;
        if (write) {
            memcpy(bounce, buffer, bytes);
        }
        ok = run_command(write ? ATA_WRITE_DMA_EXT : ATA_READ_DMA_EXT, lba, n, bytes, write);
        if (ok && !write) {
            memcpy(buffer, bounce, bytes);
        }
        lba += n;
        count -= n;
        buffer += bytes;
    }
    unlock();
    return ok;
}

/* The controller's MSI: note and clear what the port reports, and wake
 * the thread waiting for its command. */
static void disk_interrupt(struct interrupt_frame *frame)
{
    (void)frame;
    interrupts++;
    const uint32_t status = read_reg(port, PORT_IS);
    seen_status |= status;
    write_reg(port, PORT_IS, status);
    write_reg(hba, HBA_IS, 1u << port_index);
    if (waiter != NO_WAITER) {
        sched_wake(waiter);
    }
}

void ahci_use_interrupts(void)
{
    if (!ready) {
        return;
    }
    irq_register(IDT_IRQ_DISK, disk_interrupt);
    if (!pci_enable_msi(controller, lapic_id(), IDT_IRQ_BASE + IDT_IRQ_DISK)) {
        console_write("[ahci] no MSI: commands are polled\n");
        return;
    }
    write_reg(port, PORT_IS, 0xffffffffu);
    write_reg(hba, HBA_IS, 0xffffffffu);
    write_reg(port, PORT_IE, IE_COMMANDS);
    write_reg(hba, HBA_GHC, read_reg(hba, HBA_GHC) | GHC_INTERRUPT_ENABLE);
    use_interrupts = true;
    console_write("[ahci] commands complete by interrupt (MSI, vector 0x32)\n");
}

uint64_t ahci_error_count(void)
{
    return errors;
}

uint64_t ahci_interrupt_count(void)
{
    return interrupts;
}
