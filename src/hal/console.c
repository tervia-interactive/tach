#include <kernel/types.h>
#include <kernel/errno.h>
/*
 * HAL Console Dispatcher
 * Copyright 2026 Tervia Interactive™
 */

#include <hal/console.h>
#include <kernel/spinlock.h>

/* Weak fallbacks: host tests and builds without fb.c keep the VGA text
 * console. fb.c provides the strong versions. */
__attribute__((weak)) bool fb_console_available(void) { return false; }
__attribute__((weak)) void fb_console_putchar(char c) { (void)c; }
__attribute__((weak)) void fb_console_clear(void) { }
__attribute__((weak)) void virtio_input_poll(void) { }
/* Weak so host tests and builds without the USB stack still link. */
__attribute__((weak)) void xhci_event_poll(void) { }
__attribute__((weak)) int hid_keyboard_read(char* out, size_t count) {
    (void)out; (void)count; return -ENODEV;
}

#if (defined(__i386__) || defined(__x86_64__)) && !defined(TACH_HOST_TEST)
#include <drivers/char/serial.h>
#include <drivers/input/keyboard.h>
#include <drivers/video/vga_text.h>

static spinlock_t g_console_lock = SPINLOCK_INIT;

void hal_console_lock(void) {
    spinlock_lock(&g_console_lock);
}

void hal_console_unlock(void) {
    spinlock_unlock(&g_console_lock);
}

void hal_console_early_init(void) {
    serial_init();
    vga_init();
}

void hal_console_putchar(char c) {
    /* Prefer the graphical console when a linear framebuffer is active;
     * otherwise write to VGA text memory. Serial is mirrored in both cases
     * so headless QEMU runs (-nographic / -serial stdio) capture the log. */
    if (fb_console_available()) fb_console_putchar(c);
    else vga_putc(c);
    serial_putchar(c);
}

void hal_console_write(const char* str, size_t len) {
    hal_console_lock();
    for (size_t i = 0; i < len; i++) {
        hal_console_putchar(str[i]);
    }
    hal_console_unlock();
}

void hal_console_clear(void) {
    if (fb_console_available()) fb_console_clear();
    else vga_clear();
}

int hal_console_input_available(void) {
    virtio_input_poll();
    /* USB HID: drain xHCI events and move any pressed keys into the
     * shared inject queue, so a USB keyboard feeds the same TTY path
     * as PS/2 and virtio-input. Mouse deltas/buttons are consumed by
     * the input stack via hid_mouse_poll (fb compositor). */
    {
        extern void xhci_event_poll(void);
        extern int hid_keyboard_read(char* out, size_t count);
        xhci_event_poll();
        char typed[6];
        int n = hid_keyboard_read(typed, sizeof(typed));
        if (n > 0) {
            extern void keyboard_inject(char c);
            for (int i = 0; i < n; i++) keyboard_inject(typed[i]);
        }
    }
    return serial_available() || keyboard_available();
}

char hal_console_getchar(void) {
    while (1) {
        if (serial_available()) {
            return serial_getchar();
        }
        if (keyboard_available()) {
            return keyboard_readchar();
        }
    }
}

#else

void hal_console_lock(void) {
}

void hal_console_unlock(void) {
}

void hal_console_early_init(void) {
    /* No console driver wired up yet for this architecture. */
}

void hal_console_putchar(char c) {
    (void)c;
}

void hal_console_write(const char* str, size_t len) {
    (void)str;
    (void)len;
}

void hal_console_clear(void) {
}

int hal_console_input_available(void) {
    return 0;
}

char hal_console_getchar(void) {
    return 0;
}

#endif
