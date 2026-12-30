/*
 * kernel/power/battery.c - The battery's charge, from ACPI. See battery.h.
 */
#include "kernel/power/battery.h"

#include "drivers/timer/pit.h"
#include "kernel/power/acpi.h"
#include "kernel/sched/sched.h"
#include "kernel/ui/console.h"
#include "lib/acpi/aml.h"

#include <stdint.h>

#define UNKNOWN        0xffffffffu
#define STA_BATTERY_IN 0x10
#define BST_CHARGING   0x02
#define REREAD_NS      (5ull * 1000 * 1000 * 1000)

static struct aml_node *battery, *adapter;
static struct mutex reading = MUTEX_INIT("battery"); /* the interpreter runs once at a time */
static struct battery_state cached;
static uint64_t cached_at; /* in PIT ticks; 0: never read */

static bool find(struct aml_node *device, void *context)
{
    (void)context;
    if (battery == NULL && aml_device_is(device, "PNP0C0A")) {
        battery = device;
    } else if (adapter == NULL && aml_device_is(device, "ACPI0003")) {
        adapter = device;
    }
    return battery == NULL || adapter == NULL;
}

void battery_init(void)
{
    if (!acpi_ready()) {
        return;
    }
    aml_for_each_device(find, NULL);
    aml_release();
    if (battery != NULL) {
        char path[64];
        battery_name(path, sizeof path);
        console_write("[battery] ");
        console_write(path);
        console_write("\n");
    }
}

bool battery_name(char *out, size_t size)
{
    if (battery == NULL) {
        return false;
    }
    aml_path(battery, out, size);
    return true;
}

/* Item `i` of a package that `path` returns, as an integer. */
static bool package_item(const struct aml_value *package, uint32_t i, uint64_t *out)
{
    return package->type == AML_PACKAGE && i < package->length &&
           aml_integer(&package->items[i], out);
}

static bool known(uint64_t v)
{
    return v != UNKNOWN && v != 0;
}

static void read_battery(struct battery_state *out)
{
    out->present = false;
    out->percent = 0;
    out->charging = false;
    out->on_ac = true;
    uint64_t v;
    if (adapter != NULL && aml_eval_integer(adapter, "_PSR", &v)) {
        out->on_ac = v != 0;
    }
    if (battery == NULL) {
        return;
    }
    if (aml_find(battery, "_STA") != NULL &&
        (!aml_eval_integer(battery, "_STA", &v) || !(v & STA_BATTERY_IN))) {
        return;
    }
    /* Full: the last full charge, or else the design capacity. */
    struct aml_value info;
    uint64_t full = 0, design = 0;
    if (aml_find(battery, "_BIX") != NULL && aml_eval(battery, "_BIX", NULL, 0, &info)) {
        package_item(&info, 3, &full);
        package_item(&info, 2, &design);
    } else if (aml_eval(battery, "_BIF", NULL, 0, &info)) {
        package_item(&info, 2, &full);
        package_item(&info, 1, &design);
    }
    if (!known(full)) {
        full = design;
    }
    struct aml_value status;
    uint64_t state, remaining;
    if (!known(full) || !aml_eval(battery, "_BST", NULL, 0, &status) ||
        !package_item(&status, 0, &state) || !package_item(&status, 2, &remaining) ||
        remaining == UNKNOWN) {
        return;
    }
    const uint64_t percent = (remaining * 100 + full / 2) / full;
    out->present = true;
    out->percent = percent > 100 ? 100 : (unsigned int)percent;
    out->charging = (state & BST_CHARGING) != 0;
    if (adapter == NULL) {
        out->on_ac = out->charging || !(state & 1);
    }
}

static void refresh(struct battery_state *out)
{
    read_battery(&cached);
    aml_release();
    cached_at = pit_ticks() | 1;
    *out = cached;
}

void battery_refresh(struct battery_state *out)
{
    mutex_lock(&reading);
    refresh(out);
    mutex_unlock(&reading);
}

void battery_read(struct battery_state *out)
{
    const uint64_t tick = pit_tick_length_ns();
    mutex_lock(&reading);
    if (cached_at == 0 || (pit_ticks() - cached_at) * tick >= REREAD_NS) {
        refresh(out);
    } else {
        *out = cached;
    }
    mutex_unlock(&reading);
}
