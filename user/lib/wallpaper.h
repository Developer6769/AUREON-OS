/*
 * user/lib/wallpaper.h - The desktop's background: folds of light, worked out
 * for any size.
 */
#ifndef AUREON_USER_WALLPAPER_H
#define AUREON_USER_WALLPAPER_H

#define WALLPAPERS 4 /* blue, green, violet, amber */

/* Fill `width` by `height` pixels with number `which`. */
void wallpaper_draw(unsigned int *pixels, int width, int height, int which, int dark);

#endif /* AUREON_USER_WALLPAPER_H */
