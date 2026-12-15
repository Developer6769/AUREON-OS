/*
 * drivers/video/framebuffer.h - The linear framebuffer the firmware set up.
 *
 * The UEFI firmware (through Limine) leaves the display in a graphics mode
 * whose pixels are plain memory: pixel (x, y) is at byte
 * y * pitch + x * bytes_per_pixel. The kernel maps that memory with
 * vmm_map_mmio() and draws into it directly.
 *
 * Only 32-bit pixels with 8-bit red, green and blue fields are supported,
 * which is what UEFI's graphics output gives in practice.
 */
#ifndef AUREON_DRIVERS_VIDEO_FRAMEBUFFER_H
#define AUREON_DRIVERS_VIDEO_FRAMEBUFFER_H

#include <limine.h>
#include <stdbool.h>
#include <stdint.h>

struct framebuffer_info {
    uint32_t width;  /* pixels */
    uint32_t height; /* pixels */
    uint32_t pitch;  /* bytes from one row to the next */
    uint64_t physical_address;
    uint64_t virtual_address;
};

enum framebuffer_result {
    FRAMEBUFFER_OK,
    FRAMEBUFFER_NONE,               /* the bootloader reported no framebuffer */
    FRAMEBUFFER_UNSUPPORTED_FORMAT, /* not 32-bit RGB with 8-bit fields */
};

/*
 * Take the first framebuffer from Limine's response (which may be NULL),
 * map it, and clear it to black. `hhdm_offset` turns the address Limine
 * gives, which is in its HHDM, into a physical address. Needs the VMM; must
 * run before bootloader memory is reclaimed, since the response lives there.
 */
enum framebuffer_result framebuffer_init(const struct limine_framebuffer_response *response,
                                         uint64_t hhdm_offset);

/* A short description of a result, for the boot log. */
const char *framebuffer_result_name(enum framebuffer_result result);

/* The framebuffer in use, or NULL if framebuffer_init() did not succeed. */
const struct framebuffer_info *framebuffer_get(void);

/* A pixel value for the color (red, green, blue), in the framebuffer's
 * format. */
uint32_t framebuffer_color(uint8_t red, uint8_t green, uint8_t blue);

/* Fill the rectangle at (x, y), `width` by `height` pixels, clipped to the
 * screen. */
void framebuffer_fill_rect(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color);

/* Set one pixel; ignored outside the screen. */
void framebuffer_put_pixel(uint32_t x, uint32_t y, uint32_t color);

/*
 * For the fb-fault self-test only: send every later pixel write to
 * `virtual_address` instead, as if the mapping had gone, so drawing faults.
 */
void framebuffer_redirect_for_selftest(uint64_t virtual_address);

#endif /* AUREON_DRIVERS_VIDEO_FRAMEBUFFER_H */
