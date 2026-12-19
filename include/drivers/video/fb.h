/* tach - linear framebuffer console */
#ifndef _DRIVERS_VIDEO_FB_H
#define _DRIVERS_VIDEO_FB_H

#include <kernel/types.h>

struct fb_info {
    uint8_t* address;
    uint32_t pitch;
    uint32_t width;
    uint32_t height;
    uint8_t bpp;
    bool available;
};

/* Maps the Multiboot framebuffer (when present), registers /dev/fb0 and
 * switches the console to it. Returns 0 when a usable framebuffer exists,
 * -ENODEV otherwise (the VGA text console stays active). */
int fb_init(void);
bool fb_available(void);
struct fb_info* fb_get(void);

/* Console hooks (weak fallbacks live in hal/console.c). */
bool fb_console_available(void);
void fb_console_clear(void);
void fb_console_putchar(char c);

#endif /* _DRIVERS_VIDEO_FB_H */
