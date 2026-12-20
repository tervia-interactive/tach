/*
 * hw/usb_core.h - USB Core (device model, control/bulk/interrupt transfers)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Device/endpoint model shared by the host controller driver (xHCI) and
 * class drivers (HID, MSC). The HCD provides usb_control_transfer /
 * usb_transfer; class drivers build on those.
 */
#ifndef _HW_USB_CORE_H
#define _HW_USB_CORE_H

#include <kernel/types.h>

#define USB_CLASS_AUDIO        1
#define USB_CLASS_CDC          2
#define USB_CLASS_HID          3
#define USB_CLASS_PHYSICAL     5
#define USB_CLASS_IMAGE        6
#define USB_CLASS_PRINTER      7
#define USB_CLASS_MASS_STORAGE 8
#define USB_CLASS_HUB          9
#define USB_CLASS_CDC_DATA     10
#define USB_CLASS_SMART_CARD   11
#define USB_CLASS_VIDEO        14

#define USB_ENDPOINT_TYPE_CONTROL      0
#define USB_ENDPOINT_TYPE_ISOCHRONOUS   1
#define USB_ENDPOINT_TYPE_BULK         2
#define USB_ENDPOINT_TYPE_INTERRUPT    3

#define USB_ENDPOINT_NUMBER(ep)   ((ep) & 0x0Fu)
#define USB_ENDPOINT_DIR_IN       0x80u
#define USB_ENDPOINT_IS_IN(ep)     (((ep) & 0x80u) != 0)

#define USB_REQUEST_GET_STATUS        0x00
#define USB_REQUEST_CLEAR_FEATURE     0x01
#define USB_REQUEST_SET_FEATURE        0x03
#define USB_REQUEST_SET_ADDRESS       0x05
#define USB_REQUEST_GET_DESCRIPTOR    0x06
#define USB_REQUEST_SET_CONFIGURATION 0x09

#define USB_DESCRIPTOR_DEVICE       0x01
#define USB_DESCRIPTOR_CONFIGURATION 0x02
#define USB_DESCRIPTOR_STRING       0x03
#define USB_DESCRIPTOR_INTERFACE    0x04
#define USB_DESCRIPTOR_ENDPOINT    0x05

/* Standard control request (8 bytes, little-endian fields). */
struct usb_setup_packet {
    uint8_t request_type;
    uint8_t request;
    uint16_t value;
    uint16_t index;
    uint16_t length;
} __attribute__((packed));

struct usb_device_descriptor {
    uint8_t length;
    uint8_t descriptor_type;
    uint16_t usb_version;
    uint8_t device_class;
    uint8_t device_subclass;
    uint8_t device_protocol;
    uint8_t max_packet_size0;
    uint16_t vendor_id;
    uint16_t product_id;
    uint16_t device_version;
    uint8_t manufacturer_string;
    uint8_t product_string;
    uint8_t serial_number_string;
    uint8_t num_configurations;
} __attribute__((packed));

struct usb_endpoint_descriptor {
    uint8_t length;
    uint8_t descriptor_type;
    uint8_t endpoint_address;
    uint8_t attributes;
    uint16_t max_packet_size;
    uint8_t interval;
} __attribute__((packed));

struct usb_interface_descriptor {
    uint8_t length;
    uint8_t descriptor_type;
    uint8_t interface_number;
    uint8_t alternate_setting;
    uint8_t num_endpoints;
    uint8_t interface_class;
    uint8_t interface_subclass;
    uint8_t interface_protocol;
    uint8_t interface_string;
} __attribute__((packed));

struct usb_configuration_descriptor {
    uint8_t length;
    uint8_t descriptor_type;
    uint16_t total_length;
    uint8_t num_interfaces;
    uint8_t configuration_value;
    uint8_t configuration_string;
    uint8_t attributes;
    uint8_t max_power;
} __attribute__((packed));

#define USB_DEV_ENDPOINTS_MAX 8
#define USB_SPEED_FULL  0
#define USB_SPEED_LOW   1
#define USB_SPEED_HIGH  2
#define USB_SPEED_SUPER 3

/* Address of a device on the bus (slot in xHCI terms). */
struct usb_device {
    uint8_t slot_id;
    uint8_t address;
    uint8_t speed;
    uint8_t class_code;
    uint8_t subclass;
    uint8_t protocol;
    uint16_t vendor_id;
    uint16_t product_id;
    uint8_t max_packet_size0;
    bool configured;
    struct usb_endpoint_descriptor endpoints[USB_DEV_ENDPOINTS_MAX];
    uint8_t endpoint_count;
};

/* Provided by the HCD, consumed by everything else. */
int usb_control_transfer(struct usb_device* dev,
                         const struct usb_setup_packet* setup,
                         void* data, size_t length);
int usb_transfer(struct usb_device* dev, uint8_t endpoint_address,
                 void* buffer, size_t length, size_t* done);
size_t usb_device_count(void);
struct usb_device* usb_device_at(size_t index);

/* HID boot protocol (keyboard/mouse). */
int hid_keyboard_init(struct usb_device* dev);
int hid_keyboard_poll(uint8_t* keys, uint8_t* modifiers);
int hid_keyboard_read(char* out, size_t count);
int hid_mouse_init(struct usb_device* dev);
int hid_mouse_poll(int8_t* dx, int8_t* dy, uint8_t* buttons);

#endif /* _HW_USB_CORE_H */
