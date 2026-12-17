/*
 * kernel/battery.c - The battery's charge, where it can be read. See
 * battery.h.
 */
#include "kernel/battery.h"

#include "arch/x86_64/io.h"
#include "kernel/console.h"
#include "lib/string.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#include <stddef.h>

/* VirtualBox's ACPI battery: an index register and a data register; its
 * DSDT reads them as a dword IndexField, so the index is a byte offset. */
#define VBOX_BAT_INDEX 0x4040
#define VBOX_BAT_DATA  0x4044
enum {
    BAT_STATUS_STATE = 0x00, /* _BST: bit 0 discharging, 1 charging */
    BAT_STATUS_REMAINING_CAPACITY = 0x02,
    BAT_INFO_LAST_FULL_CHARGE_CAPACITY = 0x06,
    BAT_DEVICE_STATUS = 0x0d, /* _STA */
    BAT_POWER_SOURCE = 0x0e,  /* 1: on AC */
};
#define STA_BATTERY_PRESENT 0x10
#define STATE_CHARGING      0x02

static bool vbox;

static uint32_t vbox_read(uint32_t index)
{
    outl(VBOX_BAT_INDEX, index << 2);
    return inl(VBOX_BAT_DATA);
}

void battery_init(uint64_t rsdp_address)
{
    if (rsdp_address == 0) {
        return;
    }
    /* Physical, or (from some Limine versions) through the HHDM. */
    const uint64_t hhdm = (uint64_t)(uintptr_t)pmm_physical_to_virtual(0);
    const uint64_t rsdp_physical = rsdp_address >= hhdm ? rsdp_address - hhdm : rsdp_address;
    /* The RSDP: "RSD PTR ", checksum, then the 6-byte OEM ID. */
    const uint64_t page = rsdp_physical & ~(uint64_t)0xfff;
    uint64_t base = (uint64_t)(uintptr_t)pmm_physical_to_virtual(page);
    uint64_t physical, flags;
    if (!vmm_translate(base, &physical, &flags) ||
        !vmm_translate(base + 0x1000, &physical, &flags)) {
        base = vmm_map_mmio(page, 2); /* the BIOS area, which the HHDM leaves out */
    }
    const char *rsdp = (const char *)(uintptr_t)(base + (rsdp_physical - page));
    if (memcmp(rsdp, "RSD PTR ", 8) == 0 && memcmp(rsdp + 9, "VBOX  ", 6) == 0) {
        vbox = true;
        console_write("[battery] VirtualBox ACPI battery\n");
    }
}

void battery_read(struct battery_state *out)
{
    out->present = false;
    out->percent = 0;
    out->charging = false;
    out->on_ac = true;
    if (!vbox) {
        return;
    }
    out->on_ac = vbox_read(BAT_POWER_SOURCE) == 1;
    const uint32_t device = vbox_read(BAT_DEVICE_STATUS);
    if (device == 0xffffffffu || !(device & STA_BATTERY_PRESENT)) {
        return;
    }
    const uint32_t state = vbox_read(BAT_STATUS_STATE);
    const uint32_t remaining = vbox_read(BAT_STATUS_REMAINING_CAPACITY);
    const uint32_t full = vbox_read(BAT_INFO_LAST_FULL_CHARGE_CAPACITY);
    if (full == 0 || full == 0xffffffffu || remaining == 0xffffffffu) {
        return;
    }
    const uint64_t percent = ((uint64_t)remaining * 100 + full / 2) / full;
    out->present = true;
    out->percent = percent > 100 ? 100 : (unsigned int)percent;
    out->charging = (state & STATE_CHARGING) != 0;
}
