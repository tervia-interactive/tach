/*
 * drivers/usb/hid.c - USB HID boot protocol (keyboard and mouse)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/klog.h>

#define HID_KBD_KEYS 6

struct hid_kbd_report {
    uint8_t modifiers, reserved, keys[HID_KBD_KEYS];
};

struct hid_mouse_report {
    uint8_t buttons;
    int8_t dx, dy, wheel;
};

static struct hid_kbd_report g_last_kbd;
static struct hid_mouse_report g_last_mouse;

static void (*g_kbd_cb)(uint8_t, uint8_t);
static void (*g_mouse_cb)(uint8_t, int, int, int);

void hid_register_kbd_callback(void (*fn)(uint8_t, uint8_t)) { g_kbd_cb = fn; }
void hid_register_mouse_callback(void (*fn)(uint8_t, int, int, int)) { g_mouse_cb = fn; }

void hid_process_kbd_report(const uint8_t* report, size_t len) {
    if (len < sizeof(struct hid_kbd_report)) return;
    const struct hid_kbd_report* kbd = (const struct hid_kbd_report*)report;
    for (int i = 0; i < HID_KBD_KEYS; i++) {
        uint8_t key = kbd->keys[i];
        if (!key) continue;
        bool was_down = false;
        for (int j = 0; j < HID_KBD_KEYS; j++)
            if (g_last_kbd.keys[j] == key) { was_down = true; break; }
        if (!was_down && g_kbd_cb) g_kbd_cb(kbd->modifiers, key);
    }
    g_last_kbd = *kbd;
}

void hid_process_mouse_report(const uint8_t* report, size_t len) {
    if (len < 3) return;
    const struct hid_mouse_report* m = (const struct hid_mouse_report*)report;
    if (g_mouse_cb) g_mouse_cb(m->buttons, m->dx, m->dy, m->wheel);
    g_last_mouse = *m;
}

char hid_keycode_to_ascii(uint8_t keycode, int shift) {
    static const char unshifted[] = {
        0,0,0,0,'a','b','c','d','e','f','g','h','i','j','k','l','m',
        'n','o','p','q','r','s','t','u','v','w','x','y','z','1','2',
        '3','4','5','6','7','8','9','0','\n',27,'\b','\t',' ','-',
        '=','[',']','\\',0,';','\'','`',',','.','/'
    };
    static const char shifted[] = {
        0,0,0,0,'A','B','C','D','E','F','G','H','I','J','K','L','M',
        'N','O','P','Q','R','S','T','U','V','W','X','Y','Z','!','@',
        '#','$','%','^','&','*','(',')','\n',27,'\b','\t',' ','_',
        '+','{','}','|',0,':','"','~','<','>','?'
    };
    if (keycode >= sizeof(unshifted)) return 0;
    return shift ? shifted[keycode] : unshifted[keycode];
}
