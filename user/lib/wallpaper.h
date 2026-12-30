/*
 * user/lib/wallpaper.h - The desktop's background: folds of light, worked out
 * for any size.
 */
#ifndef AUREON_USER_WALLPAPER_H
#define AUREON_USER_WALLPAPER_H

/* Fill `width` by `height` pixels. */
void wallpaper_draw(unsigned int *pixels, int width, int height, int dark);

#endif /* AUREON_USER_WALLPAPER_H */
