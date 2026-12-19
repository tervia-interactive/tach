/*
 * drivers/video/fb.c - linear framebuffer from Multiboot
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Exposes the bootloader-provided linear framebuffer as /dev/fb0 and renders
 * an 80x25 text console into it. The 8x16 glyphs are read from VGA plane 2
 * (the character generator), so no font blob is embedded. Without a
 * framebuffer the driver reports -ENODEV and the VGA text console remains.
 */
#include <drivers/video/fb.h>
#include <boot/multiboot.h>
#include <fs/devfs.h>
#include <fs/vfs.h>
#include <hal/console.h>
#include <hal/io.h>
#include <hal/paging.h>
#include <kernel/errno.h>
#include <kernel/klog.h>
#include <kernel/string.h>
#include <mm/pmm.h>
#include <mm/vmm.h>

#define FB_TEXT_COLUMNS 80
#define FB_TEXT_ROWS 25
#define FB_GLYPH_WIDTH 8
#define FB_GLYPH_HEIGHT 16
#define FB_FONT_BYTES (256 * 32)

static struct fb_info g_info;
static uint8_t g_font[FB_FONT_BYTES];
static char g_text[FB_TEXT_ROWS][FB_TEXT_COLUMNS];
static unsigned g_cursor_x;
static unsigned g_cursor_y;
static bool g_console_ready;

bool fb_available(void) { return g_info.available; }
struct fb_info* fb_get(void) { return &g_info; }

/* Reads the 8x16 character generator from VGA plane 2. Returns false when the
 * VGA hardware is not there (non-x86). */
static bool vga_read_font(void) {
#if defined(__i386__) || defined(__x86_64__)
    hal_port_out(0x3C4, 0x04);
    uint8_t sequencer = hal_port_in(0x3C5);
    hal_port_out(0x3C4, 0x04);
    hal_port_out(0x3C5, 0x06);
    hal_port_out(0x3CE, 0x04);
    uint8_t graphics4 = hal_port_in(0x3CF);
    hal_port_out(0x3CE, 0x04);
    hal_port_out(0x3CF, 0x02);
    hal_port_out(0x3CE, 0x05);
    uint8_t graphics5 = hal_port_in(0x3CF);
    hal_port_out(0x3CE, 0x05);
    hal_port_out(0x3CF, 0x00);
    hal_port_out(0x3CE, 0x06);
    uint8_t graphics6 = hal_port_in(0x3CF);
    hal_port_out(0x3CE, 0x06);
    hal_port_out(0x3CF, 0x04);

    const uint8_t* source = (const uint8_t*)(uintptr_t)0xA0000;
    for (size_t i = 0; i < sizeof(g_font); i++) g_font[i] = source[i];

    hal_port_out(0x3C4, 0x04);
    hal_port_out(0x3C5, sequencer);
    hal_port_out(0x3CE, 0x04);
    hal_port_out(0x3CF, graphics4);
    hal_port_out(0x3CE, 0x05);
    hal_port_out(0x3CF, graphics5);
    hal_port_out(0x3CE, 0x06);
    hal_port_out(0x3CF, graphics6);
    return true;
#else
    return false;
#endif
}

static void fb_pixel(unsigned x, unsigned y, uint32_t color) {
    if (!g_info.available || x >= g_info.width || y >= g_info.height) return;
    uint8_t* destination = g_info.address + (size_t)y * g_info.pitch;
    switch (g_info.bpp) {
        case 32: ((uint32_t*)destination)[x] = color; break;
        case 24: {
            uint8_t* pixel = destination + x * 3u;
            pixel[0] = (uint8_t)color;
            pixel[1] = (uint8_t)(color >> 8);
            pixel[2] = (uint8_t)(color >> 16);
            break;
        }
        case 16: {
            uint16_t value = (uint16_t)(((color >> 8) & 0xF800) |
                                        ((color >> 5) & 0x07E0) |
                                        ((color >> 3) & 0x001F));
            ((uint16_t*)destination)[x] = value;
            break;
        }
        case 15: {
            uint16_t value = (uint16_t)(((color >> 9) & 0x7C00) |
                                        ((color >> 6) & 0x03E0) |
                                        ((color >> 3) & 0x001F));
            ((uint16_t*)destination)[x] = value;
            break;
        }
        default: break;
    }
}

static void fb_clear_area(unsigned x, unsigned y, unsigned width,
                          unsigned height) {
    for (unsigned row = 0; row < height; row++)
        for (unsigned column = 0; column < width; column++)
            fb_pixel(x + column, y + row, 0);
}

static void fb_draw_glyph(unsigned column, unsigned row, char character) {
    const uint8_t* glyph = &g_font[(uint8_t)character * 32];
    unsigned x = column * FB_GLYPH_WIDTH;
    unsigned y = row * FB_GLYPH_HEIGHT;
    fb_clear_area(x, y, FB_GLYPH_WIDTH, FB_GLYPH_HEIGHT);
    for (unsigned line = 0; line < FB_GLYPH_HEIGHT; line++) {
        uint8_t bits = glyph[line];
        for (unsigned bit = 0; bit < 8; bit++)
            if (bits & (0x80u >> bit))
                fb_pixel(x + bit, y + line, 0x00E0E0E0);
    }
}

static void fb_redraw(void) {
    if (!g_info.available) return;
    for (unsigned row = 0; row < FB_TEXT_ROWS; row++)
        for (unsigned column = 0; column < FB_TEXT_COLUMNS; column++)
            if (g_text[row][column])
                fb_draw_glyph(column, row, g_text[row][column]);
}

bool fb_console_available(void) { return g_console_ready; }

void fb_console_clear(void) {
    if (!g_info.available) return;
    for (unsigned y = 0; y < g_info.height; y++)
        memset(g_info.address + (size_t)y * g_info.pitch, 0, g_info.pitch);
    memset(g_text, 0, sizeof(g_text));
    g_cursor_x = 0;
    g_cursor_y = 0;
}

void fb_console_putchar(char c) {
    if (!g_console_ready) return;
    if (c == '\n') {
        g_cursor_x = 0;
        g_cursor_y++;
    } else if (c == '\r') {
        g_cursor_x = 0;
    } else if (c == '\b') {
        if (g_cursor_x) g_cursor_x--;
        else if (g_cursor_y) { g_cursor_y--; g_cursor_x = FB_TEXT_COLUMNS - 1; }
        g_text[g_cursor_y][g_cursor_x] = ' ';
        fb_draw_glyph(g_cursor_x, g_cursor_y, ' ');
    } else if (c == '\t') {
        do { fb_console_putchar(' '); } while (g_cursor_x % 4);
        return;
    } else if ((uint8_t)c >= 0x20) {
        g_text[g_cursor_y][g_cursor_x] = c;
        fb_draw_glyph(g_cursor_x, g_cursor_y, c);
        g_cursor_x++;
        if (g_cursor_x >= FB_TEXT_COLUMNS) { g_cursor_x = 0; g_cursor_y++; }
    }
    if (g_cursor_y >= FB_TEXT_ROWS) {
        memmove(g_text[0], g_text[1],
                (FB_TEXT_ROWS - 1) * FB_TEXT_COLUMNS);
        memset(g_text[FB_TEXT_ROWS - 1], 0, FB_TEXT_COLUMNS);
        g_cursor_y = FB_TEXT_ROWS - 1;
        fb_clear_area(0, 0, FB_TEXT_COLUMNS * FB_GLYPH_WIDTH,
                      FB_TEXT_ROWS * FB_GLYPH_HEIGHT);
        fb_redraw();
    }
}

/* ----------------------------------------------------------------- /dev/fb0 */

static size_t fb_bytes(void) { return (size_t)g_info.pitch * g_info.height; }

static int fb_open(struct vnode* vnode, int flags) {
    (void)vnode; (void)flags;
    return g_info.available ? 0 : -ENODEV;
}

static ssize_t fb_read(struct vnode* vnode, void* buffer, size_t count,
                       int64_t offset) {
    (void)vnode;
    if (!g_info.available || !buffer || offset < 0) return -EINVAL;
    size_t total = fb_bytes();
    if ((size_t)offset >= total) return 0;
    if (count > total - (size_t)offset) count = total - (size_t)offset;
    memcpy(buffer, g_info.address + offset, count);
    return (ssize_t)count;
}

static ssize_t fb_write(struct vnode* vnode, const void* buffer, size_t count,
                        int64_t offset) {
    (void)vnode;
    if (!g_info.available || !buffer || offset < 0) return -EINVAL;
    size_t total = fb_bytes();
    if ((size_t)offset >= total) return 0;
    if (count > total - (size_t)offset) count = total - (size_t)offset;
    memcpy(g_info.address + offset, buffer, count);
    return (ssize_t)count;
}

static struct vnode_ops g_fb_ops = {
    .open = fb_open, .close = NULL, .read = fb_read, .write = fb_write
};

int fb_init(void) {
    struct multiboot_framebuffer framebuffer;
    memset(&g_info, 0, sizeof(g_info));
    g_console_ready = false;
    if (multiboot_get_framebuffer(&framebuffer) < 0) return -ENODEV;
    if (framebuffer.type == 2 || framebuffer.bpp < 15 ||
        framebuffer.address > (uint64_t)(uintptr_t)-1)
        return -ENODEV;

    size_t bytes = (size_t)framebuffer.pitch * framebuffer.height;
    uintptr_t base = (uintptr_t)framebuffer.address;
    /* Map directly instead of through vmm_map(): a 4 MiB framebuffer needs
     * a thousand entries and the per-context mapping table is small. New
     * address spaces copy the kernel page directory, so the mapping
     * propagates to them. */
    for (uintptr_t page = base; page < base + bytes; page += PAGE_SIZE) {
        int mapped = arch_paging_map(vmm_kernel_context()->page_table, page,
                                     (phys_addr_t)page,
                                     VMM_PRESENT | VMM_WRITABLE | VMM_NOCACHE);
        if (mapped < 0) return mapped;
    }

    g_info.address = (uint8_t*)base;
    g_info.pitch = framebuffer.pitch;
    g_info.width = framebuffer.width;
    g_info.height = framebuffer.height;
    g_info.bpp = framebuffer.bpp;
    g_info.available = true;

    if (!vga_read_font()) {
        g_info.available = false;
        return -ENODEV;
    }
    g_console_ready = true;
    fb_console_clear();
    /* Registered as a regular vnode so lseek() works and userland can blit
     * at arbitrary offsets (the compositor needs that). */
    struct vnode* node = devfs_create_device("fb0", VNODE_FILE, NULL);
    if (node) node->ops = &g_fb_ops;
    klog_info("fb", "linear framebuffer %ux%u %u bpp, /dev/fb0",
              (unsigned)g_info.width, (unsigned)g_info.height,
              (unsigned)g_info.bpp);
    return 0;
}
