/*
 * drivers/usb/hid.c - USB HID boot protocol (keyboard and mouse)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Attaches to HID devices (class 3) found by the xHCI enumeration,
 * switches them to the boot protocol, finds their interrupt IN
 * endpoint and polls reports. The PS/2 keyboard path keeps working;
 * this layer feeds the same key stream.
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/klog.h>
#include <hw/usb_core.h>

#define HID_REPORT_KBD 8
#define HID_REPORT_MOUSE 5

#define HID_BOOT_PROTOCOL 0
#define HID_REPORT_PROTOCOL 1

#define HID_REQUEST_GET_REPORT 0x01
#define HID_REQUEST_SET_REPORT 0x09
#define HID_REQUEST_SET_IDLE   0x0A
#define HID_REQUEST_PROTOCOL  0x0B

/* USB HID usage -> ASCII for a US layout, no shift (boot protocol). */
static const char kbd_map[64] = {
    0, 0, 0, 0, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j',
    'k', 'l', 'm', 'n', 'o', 'p', 'q', 'r', 's', 't', 'u', 'v',
    'w', 'x', 'y', 'z', '1', '2', '3', '4', '5', '6', '7', '8',
    '9', '0', 0, 0, 0, 0, ' ', '-', '=', '[', ']', '\\', 0, ';',
    '\'', '`', ',', '.', '/',
};
/* With shift. */
static const char kbd_map_shift[64] = {
    0, 0, 0, 0, 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J',
    'K', 'L', 'M', 'N', 'O', 'P', 'Q', 'R', 'S', 'T', 'U', 'V',
    'W', 'X', 'Y', 'Z', '!', '@', '#', '$', '%', '^', '&', '*',
    '(', ')', 0, 0, 0, 0, ' ', '_', '+', '{', '}', '|', 0, ':',
    '"', '~', '<', '>', '?',
};

struct hid_device {
    bool present;
    struct usb_device* dev;
    uint8_t report_ep;            /* interrupt IN endpoint address */
    uint16_t max_packet;
    bool keyboard;                /* boot keyboard (else mouse) */
    /* keyboard state */
    uint8_t modifiers;
    uint8_t keys[6];
    uint8_t last_report[8];
    /* mouse state (accumulated deltas) */
    int dx, dy;
    uint8_t buttons;
};

#define HID_MAX_DEVICES 4
static struct hid_device g_hid[HID_MAX_DEVICES];

/* ---- reports ---- */

static void kbd_apply(struct hid_device* h, const uint8_t* report) {
    h->modifiers = report[0];
    memcpy(h->keys, report + 2, 6);
    memcpy(h->last_report, report, 8);
}

static void mouse_apply(struct hid_device* h, const uint8_t* report) {
    /* boot mouse: buttons, dx, dy (int8), optional wheel */
    h->buttons = report[0] & 7u;
    h->dx += (int8_t)report[1];
    h->dy += (int8_t)report[2];
}

/* ---- device attach ---- */

/* Find the interrupt IN endpoint of an interface in the configuration. */
static bool find_report_ep(struct usb_device* dev, uint8_t* ep,
                           uint16_t* maxpkt) {
    for (uint8_t i = 0; i < dev->endpoint_count; i++) {
        const struct usb_endpoint_descriptor* e = &dev->endpoints[i];
        if ((e->attributes & 3u) == USB_ENDPOINT_TYPE_INTERRUPT &&
            (e->endpoint_address & 0x80u) != 0) {
            *ep = e->endpoint_address;
            *maxpkt = e->max_packet_size;
            return true;
        }
    }
    return false;
}

static struct usb_setup_packet hid_protocol(uint16_t value) {
    struct usb_setup_packet s = {
        .request_type = 0x21, .request = HID_REQUEST_PROTOCOL,
        .value = value, .index = 0, .length = 0,
    };
    return s;
}

static struct usb_setup_packet hid_idle(void) {
    struct usb_setup_packet s = {
        .request_type = 0x21, .request = HID_REQUEST_SET_IDLE,
        .value = 0, .index = 0, .length = 0,
    };
    return s;
}

int hid_keyboard_init(struct usb_device* dev) {
    if (!dev) return -EINVAL;
    struct hid_device* h = NULL;
    for (int i = 0; i < HID_MAX_DEVICES && !h; i++)
        if (!g_hid[i].present) h = &g_hid[i];
    if (!h) return -ENOSPC;

    uint8_t ep;
    uint16_t maxpkt;
    if (!find_report_ep(dev, &ep, &maxpkt)) return -ENODEV;

    struct usb_setup_packet p = hid_protocol(HID_BOOT_PROTOCOL);
    int result = usb_control_transfer(dev, &p, NULL, 0);
    if (result < 0) return result;
    p = hid_idle();
    (void)usb_control_transfer(dev, &p, NULL, 0);   /* best effort */

    memset(h, 0, sizeof(*h));
    h->present = true;
    h->dev = dev;
    h->report_ep = ep;
    h->max_packet = maxpkt;
    h->keyboard = true;
    klog_info("hid", "keyboard on %04x:%04x, ep %#x",
              dev->vendor_id, dev->product_id, ep);
    return 0;
}

int hid_mouse_init(struct usb_device* dev) {
    if (!dev) return -EINVAL;
    struct hid_device* h = NULL;
    for (int i = 0; i < HID_MAX_DEVICES && !h; i++)
        if (!g_hid[i].present) h = &g_hid[i];
    if (!h) return -ENOSPC;

    uint8_t ep;
    uint16_t maxpkt;
    if (!find_report_ep(dev, &ep, &maxpkt)) return -ENODEV;

    struct usb_setup_packet p = hid_protocol(HID_BOOT_PROTOCOL);
    int result = usb_control_transfer(dev, &p, NULL, 0);
    if (result < 0) return result;

    memset(h, 0, sizeof(*h));
    h->present = true;
    h->dev = dev;
    h->report_ep = ep;
    h->max_packet = maxpkt;
    h->keyboard = false;
    klog_info("hid", "mouse on %04x:%04x, ep %#x",
              dev->vendor_id, dev->product_id, ep);
    return 0;
}

/* ---- polling ---- */

/* Poll one device; applies new reports to the cached state. */
static int hid_poll_one(struct hid_device* h, uint8_t* report) {
    size_t done = 0;
    int result = usb_transfer(h->dev, h->report_ep, report,
                              h->keyboard ? 8u : 5u, &done);
    if (result < 0) return result;
    if (done == 0) return 0;                        /* no data */
    if (h->keyboard && done >= 8) kbd_apply(h, report);
    else if (!h->keyboard && done >= 3) mouse_apply(h, report);
    return 0;
}

int hid_keyboard_poll(uint8_t* keys, uint8_t* modifiers) {
    if (!keys || !modifiers) return -EINVAL;
    bool any = false;
    for (int i = 0; i < HID_MAX_DEVICES; i++) {
        struct hid_device* h = &g_hid[i];
        if (!h->present || !h->keyboard) continue;
        uint8_t report[8];
        int result = hid_poll_one(h, report);
        if (result == 0) any = true;
        else if (result != -ETIMEOUT && result != -EAGAIN)
            klog_warn("hid", "keyboard poll failed: %d", result);
    }
    /* copy the first live keyboard state */
    for (int i = 0; i < HID_MAX_DEVICES; i++) {
        struct hid_device* h = &g_hid[i];
        if (h->present && h->keyboard) {
            memcpy(keys, h->keys, 6);
            *modifiers = h->modifiers;
            return 0;
        }
    }
    return any ? 0 : -ENODEV;
}

int hid_mouse_poll(int8_t* dx, int8_t* dy, uint8_t* buttons) {
    if (!dx || !dy || !buttons) return -EINVAL;
    int total_dx = 0, total_dy = 0;
    uint8_t all_buttons = 0;
    bool any = false;
    for (int i = 0; i < HID_MAX_DEVICES; i++) {
        struct hid_device* h = &g_hid[i];
        if (!h->present || h->keyboard) continue;
        uint8_t report[5];
        int result = hid_poll_one(h, report);
        if (result == 0) {
            any = true;
            total_dx += h->dx;
            total_dy += h->dy;
            all_buttons |= h->buttons;
            h->dx = h->dy = 0;
        }
    }
    if (!any) return -ENODEV;
    *dx = (int8_t)(total_dx > 127 ? 127 : total_dx < -127 ? -127 : total_dx);
    *dy = (int8_t)(total_dy > 127 ? 127 : total_dy < -127 ? -127 : total_dy);
    *buttons = all_buttons;
    return 0;
}

/* Translate the boot-keyboard report to an ASCII keypress stream. */
int hid_keyboard_read(char* out, size_t count) {
    if (!out || !count) return -EINVAL;
    uint8_t keys[6];
    uint8_t modifiers;
    int result = hid_keyboard_poll(keys, &modifiers);
    if (result < 0) return result;
    bool shift = (modifiers & 0x22u) != 0;            /* either shift */
    size_t written = 0;
    for (int i = 0; i < 6 && written < count; i++) {
        uint8_t usage = keys[i];
        if (usage == 0 || usage >= 64) continue;
        char c = shift ? kbd_map_shift[usage] : kbd_map[usage];
        if (c) out[written++] = c;
    }
    return (int)written;
}
