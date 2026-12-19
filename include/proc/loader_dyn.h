/*
 * proc/loader_dyn.h - dynamic linker/loader for shared objects
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */
#ifndef _PROC_LOADER_DYN_H
#define _PROC_LOADER_DYN_H

#include <kernel/types.h>

#define RTLD_LAZY 1
#define RTLD_NOW  2

void* dlopen(const char* name, int flags);
void* dlsym(void* handle, const char* symbol);
int dlclose(void* handle);
int dyn_register_symbol(void* lib_handle, const char* name, void* addr);
int dyn_load(const char* path);
bool elf_is_dynamic(const void* data, size_t size);

#endif
