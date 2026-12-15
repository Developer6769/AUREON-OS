/*
 * drivers/video/framebuffer.c - The linear framebuffer. See framebuffer.h.
 */
#include "drivers/video/framebuffer.h"

#include "mm/vmm.h"

#include <limine.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PAGE_SIZE 4096u

static struct framebuffer_info info;
static bool available = false;
static uint8_t red_shift, green_shift, blue_shift;

enum framebuffer_result framebuffer_init(const struct limine_framebuffer_response *response,
                                         uint64_t hhdm_offset)
{
    if (response == NULL || response->framebuffer_count == 0 || response->framebuffers == NULL ||
        response->framebuffers[0] == NULL) {
        return FRAMEBUFFER_NONE;
    }
    const struct limine_framebuffer *fb = response->framebuffers[0];
    if (fb->bpp != 32 || fb->memory_model != LIMINE_FRAMEBUFFER_RGB || fb->red_mask_size != 8 ||
        fb->green_mask_size != 8 || fb->blue_mask_size != 8 || fb->width == 0 || fb->height == 0 ||
        fb->pitch < fb->width * 4) {
        return FRAMEBUFFER_UNSUPPORTED_FORMAT;
    }

    const uint64_t physical = (uint64_t)(uintptr_t)fb->address - hhdm_offset;
    const uint64_t offset = physical % PAGE_SIZE;
    const uint64_t bytes = offset + fb->pitch * fb->height;
    const unsigned int pages = (unsigned int)((bytes + PAGE_SIZE - 1) / PAGE_SIZE);
    const uint64_t mapped = vmm_map_mmio(physical - offset, pages);

    info = (struct framebuffer_info){
        .width = (uint32_t)fb->width,
        .height = (uint32_t)fb->height,
        .pitch = (uint32_t)fb->pitch,
        .physical_address = physical,
        .virtual_address = mapped + offset,
    };
    red_shift = fb->red_mask_shift;
    green_shift = fb->green_mask_shift;
    blue_shift = fb->blue_mask_shift;
    available = true;

    framebuffer_fill_rect(0, 0, info.width, info.height, framebuffer_color(0, 0, 0));
    return FRAMEBUFFER_OK;
}

const char *framebuffer_result_name(enum framebuffer_result result)
{
    switch (result) {
    case FRAMEBUFFER_OK:
        return "ok";
    case FRAMEBUFFER_NONE:
        return "the bootloader reported no framebuffer";
    case FRAMEBUFFER_UNSUPPORTED_FORMAT:
        return "the pixel format is not 32-bit RGB";
    }
    return "unknown result";
}

const struct framebuffer_info *framebuffer_get(void)
{
    return available ? &info : NULL;
}

uint32_t framebuffer_color(uint8_t red, uint8_t green, uint8_t blue)
{
    return ((uint32_t)red << red_shift) | ((uint32_t)green << green_shift) |
           ((uint32_t)blue << blue_shift);
}

static volatile uint32_t *row_at(uint32_t y)
{
    return (volatile uint32_t *)(uintptr_t)(info.virtual_address + (uint64_t)y * info.pitch);
}

void framebuffer_fill_rect(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color)
{
    if (!available || x >= info.width || y >= info.height) {
        return;
    }
    const uint32_t x_end = width > info.width - x ? info.width : x + width;
    const uint32_t y_end = height > info.height - y ? info.height : y + height;
    for (uint32_t row = y; row < y_end; row++) {
        volatile uint32_t *pixels = row_at(row);
        for (uint32_t column = x; column < x_end; column++) {
            pixels[column] = color;
        }
    }
}

void framebuffer_put_pixel(uint32_t x, uint32_t y, uint32_t color)
{
    if (available && x < info.width && y < info.height) {
        row_at(y)[x] = color;
    }
}

void framebuffer_redirect_for_selftest(uint64_t virtual_address)
{
    info.virtual_address = virtual_address;
}
