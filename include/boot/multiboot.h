/*
 * boot/multiboot.h - Normalized Multiboot memory-map handoff
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */
#ifndef _BOOT_MULTIBOOT_H
#define _BOOT_MULTIBOOT_H

#include <kernel/types.h>

/* Linear framebuffer handed over by the bootloader (Multiboot 1 flag bit
 * 12 / Multiboot 2 tag type 8). `type` is 0 (indexed), 1 (RGB) or 2 (EGA). */
struct multiboot_framebuffer {
    uint64_t address;
    uint32_t pitch;
    uint32_t width;
    uint32_t height;
    uint8_t bpp;
    uint8_t type;
};

int multiboot_parse(uint32_t magic, uintptr_t info);
/* 0 when a linear framebuffer was provided, -1 otherwise. */
int multiboot_get_framebuffer(struct multiboot_framebuffer* out);
size_t multiboot_module_count(void);
int multiboot_get_module(size_t index, const void** address, size_t* size,
                         const char** name);

#endif /* _BOOT_MULTIBOOT_H */
