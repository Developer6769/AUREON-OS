/*
 * tests/unit/test_block.c - Block devices (kernel/fs/block.c): registration
 * rules, lookup, and the range checks every request passes before the
 * driver sees it, with a RAM disk as the driver.
 */
#include "kernel/fs/block.h"
#include "unit_test.h"

#include <string.h>

#define RAM_SECTORS 64

struct ram_disk {
    uint8_t data[RAM_SECTORS * BLOCK_SECTOR_SIZE];
    int calls;
};

static bool ram_read(void *context, uint64_t lba, uint32_t count, void *buffer)
{
    struct ram_disk *d = context;
    d->calls++;
    memcpy(buffer, d->data + lba * BLOCK_SECTOR_SIZE, (size_t)count * BLOCK_SECTOR_SIZE);
    return true;
}

static bool ram_write(void *context, uint64_t lba, uint32_t count, const void *buffer)
{
    struct ram_disk *d = context;
    d->calls++;
    memcpy(d->data + lba * BLOCK_SECTOR_SIZE, buffer, (size_t)count * BLOCK_SECTOR_SIZE);
    return true;
}

static struct block_device ram_device(const char *name, struct ram_disk *d)
{
    struct block_device device = {.sector_size = BLOCK_SECTOR_SIZE,
                                  .sectors = RAM_SECTORS,
                                  .context = d,
                                  .read = ram_read,
                                  .write = ram_write};
    strncpy(device.name, name, sizeof device.name - 1);
    strcpy(device.model, "RAM");
    return device;
}

int main(void)
{
    static struct ram_disk disk, other;
    static uint8_t buffer[4 * BLOCK_SECTOR_SIZE];
    block_reset();
    CHECK_EQ(block_count(), 0);
    CHECK_EQ(block_at(0) == NULL, 1);
    CHECK_EQ(block_find("ram0") == NULL, 1);

    /* Registration: a copy is kept, in order; bad devices refused. */
    struct block_device d = ram_device("ram0", &disk);
    CHECK_EQ(block_register(&d), 1);
    d.sectors = 1; /* the registered copy is not changed */
    CHECK_EQ(block_find("ram0")->sectors, RAM_SECTORS);
    CHECK_EQ(block_register(&d), 0); /* the name is taken */
    struct block_device bad = ram_device("", &other);
    CHECK_EQ(block_register(&bad), 0); /* no name */
    bad = ram_device("ram1", &other);
    bad.sector_size = 4096;
    CHECK_EQ(block_register(&bad), 0); /* a sector size the file systems do not take */
    bad = ram_device("ram1", &other);
    bad.write = NULL;
    CHECK_EQ(block_register(&bad), 0);
    bad = ram_device("ram1", &other);
    memset(bad.name, 'x', sizeof bad.name); /* no terminating zero */
    CHECK_EQ(block_register(&bad), 0);
    struct block_device second = ram_device("ram1", &other);
    CHECK_EQ(block_register(&second), 1);
    CHECK_EQ(block_count(), 2);
    CHECK_EQ(strcmp(block_at(0)->name, "ram0"), 0);
    CHECK_EQ(strcmp(block_at(1)->name, "ram1"), 0);
    CHECK_EQ(block_at(2) == NULL, 1);

    /* Requests in range reach the driver; the data comes back. */
    const struct block_device *ram = block_find("ram0");
    memset(buffer, 0xab, sizeof buffer);
    CHECK_EQ(block_write(ram, RAM_SECTORS - 4, 4, buffer), 1);
    memset(buffer, 0, sizeof buffer);
    CHECK_EQ(block_read(ram, RAM_SECTORS - 4, 4, buffer), 1);
    CHECK_EQ(buffer[0], 0xab);
    CHECK_EQ(buffer[sizeof buffer - 1], 0xab);
    CHECK_EQ(disk.calls, 2);

    /* Out of range, empty, or wrapping around 2^64: refused before the
     * driver is called. */
    CHECK_EQ(block_read(ram, RAM_SECTORS - 3, 4, buffer), 0);
    CHECK_EQ(block_read(ram, RAM_SECTORS, 1, buffer), 0);
    CHECK_EQ(block_read(ram, 0, 0, buffer), 0);
    CHECK_EQ(block_read(ram, UINT64_MAX, 2, buffer), 0);
    CHECK_EQ(block_write(ram, UINT64_MAX - 1, 4, buffer), 0);
    CHECK_EQ(block_read(ram, 0, BLOCK_TRANSFER_MAX + 1, buffer), 0);
    CHECK_EQ(block_read(NULL, 0, 1, buffer), 0);
    CHECK_EQ(disk.calls, 2);

    /* Full: the ninth is refused. */
    static struct ram_disk more[BLOCK_DEVICES_MAX];
    for (int i = 2; i < BLOCK_DEVICES_MAX; i++) {
        char name[8] = "ramX";
        name[3] = (char)('0' + i);
        struct block_device extra = ram_device(name, &more[i]);
        CHECK_EQ(block_register(&extra), 1);
    }
    struct block_device ninth = ram_device("ram9", &more[0]);
    CHECK_EQ(block_register(&ninth), 0);
    CHECK_EQ(block_count(), BLOCK_DEVICES_MAX);
    UNIT_TEST_MAIN_END("block");
}
