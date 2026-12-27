/*
 * kernel/fs/block.c - Block devices. See block.h.
 */
#include "kernel/fs/block.h"

static struct block_device devices[BLOCK_DEVICES_MAX];
static size_t device_count;

static size_t name_length(const char *name)
{
    size_t n = 0;
    while (n <= BLOCK_NAME_MAX && name[n] != '\0') {
        n++;
    }
    return n;
}

static bool same_name(const char *a, const char *b)
{
    for (size_t i = 0; i <= BLOCK_NAME_MAX; i++) {
        if (a[i] != b[i]) {
            return false;
        }
        if (a[i] == '\0') {
            return true;
        }
    }
    return false;
}

bool block_register(const struct block_device *device)
{
    const size_t length = name_length(device->name);
    if (device_count == BLOCK_DEVICES_MAX || length == 0 || length > BLOCK_NAME_MAX ||
        device->sector_size != BLOCK_SECTOR_SIZE || device->read == NULL || device->write == NULL ||
        block_find(device->name) != NULL) {
        return false;
    }
    devices[device_count] = *device;
    devices[device_count].model[BLOCK_MODEL_MAX] = '\0';
    device_count++;
    return true;
}

size_t block_count(void)
{
    return device_count;
}

const struct block_device *block_at(size_t index)
{
    return index < device_count ? &devices[index] : NULL;
}

const struct block_device *block_find(const char *name)
{
    for (size_t i = 0; i < device_count; i++) {
        if (same_name(devices[i].name, name)) {
            return &devices[i];
        }
    }
    return NULL;
}

static bool in_range(const struct block_device *device, uint64_t lba, uint32_t count)
{
    return device != NULL && count > 0 && count <= BLOCK_TRANSFER_MAX && lba < device->sectors &&
           count <= device->sectors - lba;
}

bool block_read(const struct block_device *device, uint64_t lba, uint32_t count, void *buffer)
{
    return in_range(device, lba, count) && device->read(device->context, lba, count, buffer);
}

bool block_write(const struct block_device *device, uint64_t lba, uint32_t count,
                 const void *buffer)
{
    return in_range(device, lba, count) && device->write(device->context, lba, count, buffer);
}

bool block_flush(const struct block_device *device)
{
    return device != NULL && (device->flush == NULL || device->flush(device->context));
}

void block_reset(void)
{
    device_count = 0;
}
