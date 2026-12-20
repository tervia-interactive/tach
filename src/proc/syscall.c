#include <kernel/errno.h>
#include <kernel/klog.h>
#include <kernel/string.h>
#include <proc/syscall.h>
#include <proc/process.h>
#include <proc/loader_dyn.h>
#include <proc/scheduler.h>
#include <proc/fd.h>
#include <proc/pipe.h>
#include <fs/vfs.h>
#include <mm/pmm.h>
#include <mm/vmm.h>
#include <kernel/kqueue.h>
#include <kernel/port.h>
#include <kernel/signal.h>
#include <kernel/userptr.h>
#include <net/net.h>
#include <drivers/block/blk.h>
#if TACH_FEATURE_BLOCK
#include <fs/ext2.h>
#include <fs/fat32.h>
#include <fs/tachfs.h>
#endif

static syscall_handler_t g_syscalls[SYSCALL_TABLE_SIZE];

/* Weak fallbacks for host tests that link syscall.c without the network
 * stack; the kernel's net.c provides the strong definitions. */
__attribute__((weak)) int net_socket(int type, int protocol) {
    (void)type; (void)protocol;
    return -ENOTSUP;
}
__attribute__((weak)) int net_bind(int fd, const struct net_sockaddr* address) {
    (void)fd; (void)address;
    return -ENOTSUP;
}
__attribute__((weak)) int net_connect(int fd,
                                     const struct net_sockaddr* address) {
    (void)fd; (void)address;
    return -ENOTSUP;
}
__attribute__((weak)) int net_send(int fd, const void* data, size_t length) {
    (void)fd; (void)data; (void)length;
    return -ENOTSUP;
}
__attribute__((weak)) int net_recv(int fd, void* data, size_t length) {
    (void)fd; (void)data; (void)length;
    return -ENOTSUP;
}

static int copy_from_caller(struct process* process, void* destination,
                            const void* source, size_t size) {
    if (!process || !destination || (!source && size)) return -EFAULT;
    if (process->user_mode) {
        if (size > 0 && !is_valid_user_range(source, size)) return -EFAULT;
        return vmm_copy_from_user(destination, process->mm, source, size);
    }
    memcpy(destination, source, size);
    return 0;
}

static int copy_to_caller(struct process* process, void* destination,
                          const void* source, size_t size) {
    if (!process || (!destination && size) || !source) return -EFAULT;
    if (process->user_mode) {
        if (size > 0 && !is_valid_user_range(destination, size)) return -EFAULT;
        return vmm_copy_to_user(process->mm, destination, source, size);
    }
    memcpy(destination, source, size);
    return 0;
}

static int copy_path_from_caller(struct process* process, char* destination,
                                 size_t capacity, const char* source) {
    if (!process || !destination || !capacity || !source) return -EFAULT;
    if (process->user_mode) {
        if (!is_valid_user_range(source, 1)) return -EFAULT;
        return vmm_copy_string_from_user(destination, capacity,
                                         process->mm, source);
    }
    if (strlen(source) >= capacity) return -ENAMETOOLONG;
    strcpy(destination, source);
    return 0;
}

/* Copia o caminho do chamador e o resolve contra o cwd do processo. */
static int fetch_path(struct process* process, uint64_t user_path,
                      char* resolved, size_t capacity) {
    char raw[256];
    int result = copy_path_from_caller(process, raw, sizeof(raw),
                                       (const char*)(uintptr_t)user_path);
    if (result < 0) return result;
    return vfs_resolve_path(process->cwd, raw, resolved, capacity);
}

static long sys_exit(uint64_t code, uint64_t unused2, uint64_t unused3,
                     uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused2; (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    process_exit((int)code);
    return 0;
}

static long sys_read(uint64_t fd, uint64_t buffer, uint64_t count,
                     uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc || !buffer) {
        return -EFAULT;
    }
    if (proc->user_mode && count > 0 &&
        !is_valid_user_range((const void*)(uintptr_t)buffer, (size_t)count)) {
        return -EFAULT;
    }
    struct fd_entry* entry = fd_get(proc->fds, (int)fd);
    if (!entry || (entry->flags & O_ACCMODE) == O_WRONLY) {
        return -EBADF;
    }
    uint8_t temporary[256];
    size_t total = 0;
    while (total < (size_t)count) {
        size_t chunk = (size_t)count - total;
        if (chunk > sizeof(temporary)) chunk = sizeof(temporary);
        ssize_t result = vfs_read(entry->vnode, temporary, chunk,
                                  entry->offset);
        if (result <= 0) return total ? (long)total : result;
        if (copy_to_caller(proc, (uint8_t*)(uintptr_t)buffer + total,
                           temporary, (size_t)result) < 0) return -EFAULT;
        entry->offset += result;
        total += (size_t)result;
        if ((size_t)result < chunk) break;
        /* A pipe read returns as soon as some data was delivered; looping
         * again could block on an empty pipe with data already in hand. */
        if (entry->vnode->type == VNODE_PIPE) break;
    }
    return (long)total;
}

static long sys_write(uint64_t fd, uint64_t buffer, uint64_t count,
                      uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc || !buffer) {
        return -EFAULT;
    }
    if (proc->user_mode && count > 0 &&
        !is_valid_user_range((const void*)(uintptr_t)buffer, (size_t)count)) {
        return -EFAULT;
    }
    struct fd_entry* entry = fd_get(proc->fds, (int)fd);
    if (!entry || (entry->flags & O_ACCMODE) == O_RDONLY) {
        return -EBADF;
    }
    /* O_APPEND: cada escrita comeca no fim atual do arquivo. */
    if ((entry->flags & O_APPEND) && entry->vnode->type == VNODE_FILE)
        entry->offset = (int64_t)entry->vnode->size;
    uint8_t temporary[256];
    size_t total = 0;
    while (total < (size_t)count) {
        size_t chunk = (size_t)count - total;
        if (chunk > sizeof(temporary)) chunk = sizeof(temporary);
        if (copy_from_caller(proc, temporary,
                (const uint8_t*)(uintptr_t)buffer + total, chunk) < 0)
            return -EFAULT;
        ssize_t result = vfs_write(entry->vnode, temporary, chunk,
                                   entry->offset);
        if (result <= 0) return total ? (long)total : result;
        entry->offset += result;
        total += (size_t)result;
        if ((size_t)result < chunk) break;
    }
    return (long)total;
}

static long sys_open(uint64_t path, uint64_t flags, uint64_t unused3,
                     uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc || !path) {
        return -EFAULT;
    }
    if (proc->user_mode && !is_valid_user_range((const void*)(uintptr_t)path, 1)) {
        return -EFAULT;
    }
    char local_path[256];
    int copied = fetch_path(proc, path, local_path, sizeof(local_path));
    if (copied < 0) return copied;
    int open_error = -ENOENT;
    struct vnode* vnode = vfs_open_err(local_path, (int)flags, &open_error);
    if (!vnode) {
        return open_error < 0 ? open_error : -ENOENT;
    }
    int fd = fd_alloc(proc->fds, vnode, (int)flags);
    if (fd < 0) {
        vfs_close(vnode);
    }
    return fd;
}

static long sys_unlink(uint64_t path, uint64_t unused2, uint64_t unused3,
                       uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused2; (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc || !path) return -EFAULT;
    if (proc->user_mode && !is_valid_user_range((const void*)(uintptr_t)path, 1))
        return -EFAULT;
    char local_path[256];
    int copied = fetch_path(proc, path, local_path, sizeof(local_path));
    if (copied < 0) return copied;
    return vfs_unlink(local_path);
}

static long sys_close(uint64_t fd, uint64_t unused2, uint64_t unused3,
                      uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused2; (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc) {
        return -ESRCH;
    }
    struct fd_entry* entry = fd_get(proc->fds, (int)fd);
    if (!entry) {
        return -EBADF;
    }
    (void)vfs_close(entry->vnode);
    fd_put(proc->fds, (int)fd);
    return 0;
}

static long sys_getpid(uint64_t unused1, uint64_t unused2, uint64_t unused3,
                       uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused1; (void)unused2; (void)unused3;
    (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    return proc ? (long)proc->pid : -ESRCH;
}

static long sys_fork(uint64_t unused1, uint64_t unused2, uint64_t unused3,
                     uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused1; (void)unused2; (void)unused3;
    (void)unused4; (void)unused5; (void)unused6;
    struct process* parent = process_get_current();
    if (!parent) return -ESRCH;
    struct process* child = process_fork(parent);
    /* Every fork failure (process slot, fd table, address space, stack or
     * run queue) is a resource shortage; never a panic. */
    return child ? (long)child->pid : -ENOMEM;
}

static uint16_t image_u16(const uint8_t* data) {
    return (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t image_u32(const uint8_t* data) {
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

/* Dump just enough of a rejected ELF to see which field/segment the loader
 * disliked (truncated file, wrong machine, bogus offset/size...). */
static void log_elf_image(const void* image, size_t size) {
    const uint8_t* data = (const uint8_t*)image;
    if (!data) return;
    klog_warn("exec", "elf: size=%u ident=%x %x %x %x class=%u data=%u ver=%u",
              (unsigned)size,
              size > 0 ? data[0] : 0, size > 1 ? data[1] : 0,
              size > 2 ? data[2] : 0, size > 3 ? data[3] : 0,
              size > 4 ? data[4] : 0, size > 5 ? data[5] : 0,
              size > 6 ? data[6] : 0);
    if (size < 52) return;
    bool is64 = data[4] == 2;
    uint32_t phoff = is64 ? image_u32(data + 32) : image_u32(data + 28);
    uint32_t phentsize = image_u16(data + (is64 ? 54 : 42));
    uint32_t phnum = image_u16(data + (is64 ? 56 : 44));
    klog_warn("exec", "elf: type=%u machine=%u version=%u phoff=%x phentsize=%u phnum=%u",
              (unsigned)image_u16(data + 16), (unsigned)image_u16(data + 18),
              (unsigned)image_u32(data + 20), (unsigned)phoff,
              (unsigned)phentsize, (unsigned)phnum);
    for (uint32_t i = 0; i < phnum && i < 8; i++) {
        uint32_t offset = phoff + i * phentsize;
        if (offset + (is64 ? 56u : 32u) > size) break;
        const uint8_t* header = data + offset;
        uint32_t type, file_offset, vaddr, filesz, memsz;
        if (is64) {
            type = image_u32(header);
            file_offset = image_u32(header + 8);
            vaddr = image_u32(header + 16);
            filesz = image_u32(header + 32);
            memsz = image_u32(header + 40);
        } else {
            type = image_u32(header);
            file_offset = image_u32(header + 4);
            vaddr = image_u32(header + 8);
            filesz = image_u32(header + 16);
            memsz = image_u32(header + 20);
        }
        klog_warn("exec", "elf: ph%u type=%u off=%x vaddr=%x filesz=%x memsz=%x",
                  (unsigned)i, (unsigned)type, (unsigned)file_offset,
                  (unsigned)vaddr, (unsigned)filesz, (unsigned)memsz);
    }
}

static long sys_execve(uint64_t path, uint64_t argv, uint64_t envp,
                       uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)envp; (void)unused4; (void)unused5; (void)unused6;
    struct process* process = process_get_current();
    if (!process || !path) return -EFAULT;
    if (process->user_mode && !is_valid_user_range((const void*)(uintptr_t)path, 1)) return -EFAULT;
    char local_path[256];
    int copied = fetch_path(process, path, local_path, sizeof(local_path));
    if (copied < 0) return copied;
    const void* image;
    size_t size;
    int result = vfs_read_file(local_path, &image, &size);
    if (result < 0) return result;
    char argument_storage[16][128];
    const char* arguments[16];
    size_t argc = 0;
    if (argv) {
        if (process->user_mode && !is_valid_user_range((const void*)(uintptr_t)argv, sizeof(uintptr_t))) return -EFAULT;
        for (; argc < 16; argc++) {
            uintptr_t user_argument = 0;
            result = copy_from_caller(process, &user_argument,
                (const void*)((uintptr_t)argv + argc * sizeof(uintptr_t)),
                sizeof(user_argument));
            if (result < 0) return result;
            if (!user_argument) break;
            if (process->user_mode && !is_valid_user_range((const void*)user_argument, 1)) return -EFAULT;
            result = copy_path_from_caller(process, argument_storage[argc],
                sizeof(argument_storage[argc]),
                (const char*)user_argument);
            if (result < 0) return result;
            arguments[argc] = argument_storage[argc];
        }
        if (argc == 16) return -E2BIG;
    }
    int exec_result = process_exec_image_args(process, image, size,
                                              local_path, arguments, argc);
    if (exec_result < 0) {
        klog_warn("exec", "execve %s failed: %d", local_path, exec_result);
        log_elf_image(image, size);
        return exec_result;
    }
    /* setuid/setgid do arquivo (modo do initrd/tar): o classico mecanismo
     * Unix de elevacao — /bin/su e /bin/sudo sao 4755 (root). O bit muda
     * o uid EFETIVO (permissoes); o uid real continua sendo o do chamador,
     * e' o que faz o sudo/su dele mesmo cobrar a senha (getuid). */
    {
        struct tach_stat st;
        if (vfs_stat(local_path, &st) == 0) {
            if ((st.st_mode & TACH_S_ISUID) &&
                (uid_t)st.st_uid != process->euid)
                process->euid = (uid_t)st.st_uid;
            if ((st.st_mode & TACH_S_ISGID) &&
                (gid_t)st.st_gid != process->egid)
                process->egid = (gid_t)st.st_gid;
        }
    }
    return exec_result;
}

/* dlopen/dlsym/dlclose: the user ABI talks in handles as pointers. */
static long sys_dlopen(uint64_t path, uint64_t flags, uint64_t unused3,
                       uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* process = process_get_current();
    if (!process || !path) return -EFAULT;
    if (process->user_mode && !is_valid_user_range((const void*)(uintptr_t)path, 1))
        return -EFAULT;
    char local[128];
    int copied = copy_path_from_caller(process, local, sizeof(local),
                                       (const char*)(uintptr_t)path);
    if (copied < 0) return copied;
    void* handle = dlopen(local, (int)flags);
    return handle ? (long)(uintptr_t)handle : -ENOENT;
}

static long sys_dlsym(uint64_t handle, uint64_t symbol, uint64_t unused3,
                      uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* process = process_get_current();
    if (!process || !symbol) return -EFAULT;
    if (process->user_mode && !is_valid_user_range((const void*)(uintptr_t)symbol, 1))
        return -EFAULT;
    char local[128];
    int copied = copy_path_from_caller(process, local, sizeof(local),
                                       (const char*)(uintptr_t)symbol);
    if (copied < 0) return copied;
    void* addr = dlsym((void*)(uintptr_t)handle, local);
    return addr ? (long)(uintptr_t)addr : -ENOENT;
}

static long sys_dlclose(uint64_t handle, uint64_t unused2, uint64_t unused3,
                        uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused2; (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    return dlclose((void*)(uintptr_t)handle);
}

static long sys_waitpid(uint64_t pid, uint64_t status, uint64_t options,
                        uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (proc && proc->user_mode && status && !is_valid_user_range((const void*)(uintptr_t)status, sizeof(int))) return -EFAULT;
    int local_status = 0;
    pid_t result = process_waitpid((pid_t)pid,
                                   status ? &local_status : NULL,
                                   (int)options);
    if ((int32_t)result > 0 && status &&
        copy_to_caller(proc, (void*)(uintptr_t)status,
                       &local_status, sizeof(local_status)) < 0)
        return -EFAULT;
    return (long)(int32_t)result;
}

static long sys_kill(uint64_t pid, uint64_t signal, uint64_t unused3,
                     uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    return signal_send((pid_t)pid, (int)signal);
}

static long sys_sigaction(uint64_t signal, uint64_t action, uint64_t old,
                          uint64_t unused4, uint64_t unused5,
                          uint64_t unused6) {
    (void)unused4; (void)unused5; (void)unused6;
    struct process* process = process_get_current();
    if (process && process->user_mode) {
        if (action && !is_valid_user_range((const void*)(uintptr_t)action, sizeof(sigaction_t))) return -EFAULT;
        if (old && !is_valid_user_range((const void*)(uintptr_t)old, sizeof(sigaction_t))) return -EFAULT;
    }
    sigaction_t local_action;
    sigaction_t old_action;
    const sigaction_t* action_pointer = NULL;
    if (action) {
        int result = copy_from_caller(process, &local_action,
            (const void*)(uintptr_t)action, sizeof(local_action));
        if (result < 0) return result;
        action_pointer = &local_action;
    }
    int result = signal_set_action(process, (int)signal, action_pointer,
                                   old ? &old_action : NULL);
    if (result < 0) return result;
    if (old) return copy_to_caller(process, (void*)(uintptr_t)old,
                                   &old_action, sizeof(old_action));
    return 0;
}

static long sys_brk(uint64_t address, uint64_t unused2, uint64_t unused3,
                    uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused2; (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* process = process_get_current();
    if (!process) return -ESRCH;
    if (!address) return (long)process->brk_end;
    if ((uintptr_t)address < process->brk_start ||
        (uintptr_t)address >= process->user_stack_bottom - PAGE_SIZE)
        return -ENOMEM;
    process->brk_end = (uintptr_t)address;
    return (long)process->brk_end;
}

static long sys_mmap(uint64_t address, uint64_t length, uint64_t protection,
                     uint64_t flags, uint64_t fd, uint64_t offset) {
    struct process* proc = process_get_current();
    if (proc && proc->user_mode && address && length > 0 &&
        !is_valid_user_range((const void*)(uintptr_t)address, (size_t)length)) {
        return -EFAULT;
    }
#ifdef TACH_HOST_TEST
    (void)address; (void)length; (void)protection;
    (void)flags; (void)fd; (void)offset;
    return -ENOTSUP;
#else
    (void)flags; (void)fd; (void)offset;
    struct process* process = process_get_current();
    if (!process || !process->mm || !length) return -EINVAL;
    if ((size_t)length > (size_t)-1 - (PAGE_SIZE - 1)) return -EOVERFLOW;
    size_t pages = ((size_t)length + PAGE_SIZE - 1) / PAGE_SIZE;
    uint32_t vmm_flags = VMM_USER;
    if (protection & 2u) vmm_flags |= VMM_WRITABLE;
    if (protection & 4u) vmm_flags |= VMM_EXECUTABLE;
    uintptr_t base = (uintptr_t)address;
    size_t mapped = 0;
    if (!base) {
        void* first = vmm_alloc_page(process->mm, vmm_flags);
        if (!first) return -ENOMEM;
        base = (uintptr_t)first;
        mapped = 1;
        for (size_t i = 1; i < pages; i++) {
            if (vmm_map_allocated(process->mm,
                    (void*)(base + i * PAGE_SIZE), vmm_flags, NULL) < 0) {
                while (mapped)
                    (void)vmm_unmap(process->mm,
                                    (void*)(base + --mapped * PAGE_SIZE));
                return -ENOMEM;
            }
            mapped++;
        }
    } else {
        base &= ~(uintptr_t)(PAGE_SIZE - 1);
        if (pages > ((uintptr_t)-1 - base) / PAGE_SIZE) return -EOVERFLOW;
        for (size_t i = 0; i < pages; i++)
            if (vmm_resolve(process->mm,
                            (void*)(base + i * PAGE_SIZE))) return -EEXIST;
        for (size_t i = 0; i < pages; i++) {
            if (vmm_map_allocated(process->mm,
                    (void*)(base + i * PAGE_SIZE), vmm_flags, NULL) < 0) {
                while (mapped)
                    (void)vmm_unmap(process->mm,
                                    (void*)(base + --mapped * PAGE_SIZE));
                return -ENOMEM;
            }
            mapped++;
        }
    }
    return (long)base;
#endif
}

static long sys_munmap(uint64_t address, uint64_t length, uint64_t unused3,
                       uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    struct process* proc = process_get_current();
    if (proc && proc->user_mode && length > 0 &&
        !is_valid_user_range((const void*)(uintptr_t)address, (size_t)length)) {
        return -EFAULT;
    }
#ifdef TACH_HOST_TEST
    (void)address; (void)length; (void)unused3;
    (void)unused4; (void)unused5; (void)unused6;
    return -ENOTSUP;
#else
    (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* process = process_get_current();
    if (!process || !process->mm || !address || !length) return -EINVAL;
    size_t pages = ((size_t)length + PAGE_SIZE - 1) / PAGE_SIZE;
    uintptr_t base = (uintptr_t)address & ~(uintptr_t)(PAGE_SIZE - 1);
    for (size_t i = 0; i < pages; i++)
        (void)vmm_unmap(process->mm, (void*)(base + i * PAGE_SIZE));
    return 0;
#endif
}

static long sys_getppid(uint64_t unused1, uint64_t unused2, uint64_t unused3,
                        uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused1; (void)unused2; (void)unused3;
    (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    return proc ? (long)proc->ppid : -ESRCH;
}

static long sys_getuid(uint64_t unused1, uint64_t unused2, uint64_t unused3,
                       uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused1; (void)unused2; (void)unused3;
    (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    return proc ? (long)proc->uid : -ESRCH;
}

static long sys_setuid(uint64_t uid, uint64_t unused2, uint64_t unused3,
                       uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused2; (void)unused3;
    (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    /* Regra euid-aware (espelha security_setuid em proc/security.c —
     * manter as duas juntas): um binario setuid-root (su/sudo) tem
     * euid 0 e pode adotar qualquer uid; um processo comum so pode
     * devolver o euid ao proprio uid real. */
    if (proc->euid == 0) {
        proc->uid = (uid_t)uid;
        proc->euid = (uid_t)uid;
        return 0;
    }
    if ((uid_t)uid == proc->uid) {
        proc->euid = (uid_t)uid;
        return 0;
    }
    return -EPERM;
}

static long sys_lseek(uint64_t fd, uint64_t offset, uint64_t whence,
                      uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc || !proc->fds) return -ESRCH;
    struct fd_entry* entry = fd_get(proc->fds, (int)fd);
    if (!entry) return -EBADF;
    /* Only regular files are seekable; pipes, ttys and directories are not. */
    if (entry->vnode->type != VNODE_FILE) return -ESPIPE;
    int64_t base = 0;
    switch ((int)whence) {
        case SEEK_SET: base = 0; break;
        case SEEK_CUR: base = entry->offset; break;
        case SEEK_END: base = (int64_t)entry->vnode->size; break;
        default: return -EINVAL;
    }
    /* The offset is a signed value in the caller's native long width. */
    int64_t delta = (int64_t)(long)offset;
    const int64_t limit = (int64_t)(~(uint64_t)0 >> 1);
    if (delta > 0 && base > limit - delta) return -EOVERFLOW;
    int64_t target = base + delta;
    if (target < 0) return -EINVAL;
    entry->offset = target;
    return (long)target;
}

static long sys_dup(uint64_t oldfd, uint64_t unused2, uint64_t unused3,
                    uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused2; (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc || !proc->fds) return -ESRCH;
    if (!fd_get(proc->fds, (int)oldfd)) return -EBADF;
    for (int fd = 0; fd < FD_TABLE_SIZE; fd++)
        if (!proc->fds->entries[fd].vnode)
            return fd_dup(proc->fds, (int)oldfd, fd);
    return -EMFILE;
}

static long sys_dup2(uint64_t oldfd, uint64_t newfd, uint64_t unused3,
                     uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc || !proc->fds) return -ESRCH;
    if (!fd_get(proc->fds, (int)oldfd)) return -EBADF;
    if (newfd >= (uint64_t)FD_TABLE_SIZE) return -EBADF;
    return fd_dup(proc->fds, (int)oldfd, (int)newfd);
}

static long sys_pipe(uint64_t fds_pointer, uint64_t unused2, uint64_t unused3,
                     uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused2; (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc || !fds_pointer) return -EFAULT;
    if (proc->user_mode &&
        !is_valid_user_range((const void*)(uintptr_t)fds_pointer,
                             sizeof(int) * 2))
        return -EFAULT;
    int local_fds[2] = {-1, -1};
    int result = pipe_create(local_fds);
    if (result < 0) return result;
    if (copy_to_caller(proc, (void*)(uintptr_t)fds_pointer, local_fds,
                       sizeof(local_fds)) < 0) {
        /* The caller never learns the descriptors: close both again. */
        for (int i = 0; i < 2; i++) {
            struct fd_entry* entry = fd_get(proc->fds, local_fds[i]);
            if (!entry) continue;
            (void)vfs_close(entry->vnode);
            fd_put(proc->fds, local_fds[i]);
        }
        return -EFAULT;
    }
    return 0;
}

/* Valida (so em modo usuario) que [pointer, pointer + size) e do chamador. */
static int check_user_buffer(struct process* process, uint64_t pointer,
                             size_t size) {
    if (!pointer) return -EFAULT;
    if (process->user_mode &&
        !is_valid_user_range((const void*)(uintptr_t)pointer, size))
        return -EFAULT;
    return 0;
}

static long sys_stat(uint64_t path, uint64_t buffer, uint64_t unused3,
                     uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    int result = check_user_buffer(proc, path, 1);
    if (result < 0) return result;
    result = check_user_buffer(proc, buffer, sizeof(struct tach_stat));
    if (result < 0) return result;
    char resolved[256];
    result = fetch_path(proc, path, resolved, sizeof(resolved));
    if (result < 0) return result;
    struct tach_stat info;
    result = vfs_stat(resolved, &info);
    if (result < 0) return result;
    return copy_to_caller(proc, (void*)(uintptr_t)buffer, &info, sizeof(info));
}

static long sys_fstat(uint64_t fd, uint64_t buffer, uint64_t unused3,
                      uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    int result = check_user_buffer(proc, buffer, sizeof(struct tach_stat));
    if (result < 0) return result;
    struct fd_entry* entry = fd_get(proc->fds, (int)fd);
    if (!entry) return -EBADF;
    struct tach_stat info;
    result = vfs_stat_vnode(entry->vnode, &info);
    if (result < 0) return result;
    return copy_to_caller(proc, (void*)(uintptr_t)buffer, &info, sizeof(info));
}

/* Preenche `buffer` com registros `struct dirent` de tamanho fixo. A posicao
 * de leitura e o indice da proxima entrada, guardado em entry->offset do
 * descritor. Devolve o total de bytes escritos (0 = fim do diretorio). */
#define GETDENTS_MAX_PER_CALL 64u

static long sys_getdents(uint64_t fd, uint64_t buffer, uint64_t count,
                         uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    if (count < sizeof(struct dirent)) return -EINVAL;
    /* Limita `count` ao maximo util antes de dividir: evita uma divisao de
     * 64 bits (que no i686 vira __udivdi3, ausente no link freestanding) e o
     * resultado nunca passa de GETDENTS_MAX_PER_CALL de qualquer forma. */
    uint64_t max_bytes = (uint64_t)GETDENTS_MAX_PER_CALL * sizeof(struct dirent);
    uint32_t usable = (uint32_t)(count > max_bytes ? max_bytes : count);
    size_t capacity = (size_t)(usable / (uint32_t)sizeof(struct dirent));
    if (capacity > GETDENTS_MAX_PER_CALL) capacity = GETDENTS_MAX_PER_CALL;
    int result = check_user_buffer(proc, buffer, capacity * sizeof(struct dirent));
    if (result < 0) return result;
    struct fd_entry* entry = fd_get(proc->fds, (int)fd);
    if (!entry) return -EBADF;
    if (entry->vnode->type != VNODE_DIR) return -ENOTDIR;

    size_t written = 0;
    while (written < capacity) {
        struct dirent item;
        int more = vfs_readdir(entry->vnode, (size_t)entry->offset, &item);
        if (more < 0) return written ? (long)(written * sizeof(item)) : more;
        if (more == 0) break;
        if (copy_to_caller(proc,
                (uint8_t*)(uintptr_t)buffer + written * sizeof(item),
                &item, sizeof(item)) < 0)
            return -EFAULT;
        entry->offset++;
        written++;
    }
    return (long)(written * sizeof(struct dirent));
}

static long sys_chdir(uint64_t path, uint64_t unused2, uint64_t unused3,
                      uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused2; (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    int result = check_user_buffer(proc, path, 1);
    if (result < 0) return result;
    char resolved[256];
    result = fetch_path(proc, path, resolved, sizeof(resolved));
    if (result < 0) return result;
    size_t length = strlen(resolved);
    if (length >= sizeof(proc->cwd)) return -ENAMETOOLONG;

    int error = -ENOENT;
    struct vnode* vnode = vfs_open_err(resolved, O_RDONLY, &error);
    if (!vnode) return error < 0 ? error : -ENOENT;
    bool is_dir = vnode->type == VNODE_DIR;
    vfs_release(vnode);
    if (!is_dir) return -ENOTDIR;
    memcpy(proc->cwd, resolved, length + 1);
    return 0;
}

/* Como o getcwd cru do Linux: copia o cwd com o NUL e devolve o tamanho
 * (incluindo o NUL), ou -ERANGE se `size` nao comportar. */
static long sys_getcwd(uint64_t buffer, uint64_t size, uint64_t unused3,
                       uint64_t unused4, uint64_t unused5, uint64_t unused6) {
    (void)unused3; (void)unused4; (void)unused5; (void)unused6;
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    size_t length = strlen(proc->cwd) + 1;
    if (size < length) return -ERANGE;
    int result = check_user_buffer(proc, buffer, length);
    if (result < 0) return result;
    result = copy_to_caller(proc, (void*)(uintptr_t)buffer, proc->cwd, length);
    return result < 0 ? result : (long)length;
}

/* ---- etapa 4.2: mkdir/rmdir/rename/sync/mount/umount ---- */

static long path_op(uint64_t user_path, int (*fn)(const char*)) {
    struct process* proc = process_get_current();
    if (!proc || !user_path) return -EFAULT;
    if (proc->user_mode && !is_valid_user_range((const void*)(uintptr_t)user_path, 1))
        return -EFAULT;
    char local_path[256];
    int copied = fetch_path(proc, user_path, local_path, sizeof(local_path));
    if (copied < 0) return copied;
    return fn(local_path);
}

static long sys_mkdir(uint64_t path, uint64_t mode, uint64_t u3, uint64_t u4,
                      uint64_t u5, uint64_t u6) {
    (void)mode; (void)u3; (void)u4; (void)u5; (void)u6;
    return path_op(path, vfs_mkdir);
}

static long sys_rmdir(uint64_t path, uint64_t u2, uint64_t u3, uint64_t u4,
                      uint64_t u5, uint64_t u6) {
    (void)u2; (void)u3; (void)u4; (void)u5; (void)u6;
    return path_op(path, vfs_rmdir);
}

static long sys_rename(uint64_t old_path, uint64_t new_path, uint64_t u3,
                       uint64_t u4, uint64_t u5, uint64_t u6) {
    (void)u3; (void)u4; (void)u5; (void)u6;
    struct process* proc = process_get_current();
    if (!proc || !old_path || !new_path) return -EFAULT;
    if (proc->user_mode &&
        (!is_valid_user_range((const void*)(uintptr_t)old_path, 1) ||
         !is_valid_user_range((const void*)(uintptr_t)new_path, 1)))
        return -EFAULT;
    char from[256], to[256];
    int result = fetch_path(proc, old_path, from, sizeof(from));
    if (result < 0) return result;
    result = fetch_path(proc, new_path, to, sizeof(to));
    if (result < 0) return result;
    return vfs_rename(from, to);
}

static long sys_sync(uint64_t u1, uint64_t u2, uint64_t u3, uint64_t u4,
                     uint64_t u5, uint64_t u6) {
    (void)u1; (void)u2; (void)u3; (void)u4; (void)u5; (void)u6;
    int result = vfs_sync();
#if TACH_FEATURE_BLOCK
    int flushed = blk_sync_all();
    return result < 0 ? result : flushed;
#else
    return result;
#endif
}

/* mount(source, target, fstype): so root. `source` = "/dev/<nome>" (nome do
 * registro de blocos: hda1, ram0...). FAT32 (read/write) and ext2 (read-only). */
static long sys_mount(uint64_t source, uint64_t target, uint64_t fstype,
                      uint64_t u4, uint64_t u5, uint64_t u6) {
#if !TACH_FEATURE_BLOCK
    (void)source; (void)target; (void)fstype;
    (void)u4; (void)u5; (void)u6;
    return -ENOTSUP;
#else
    (void)u4; (void)u5; (void)u6;
    struct process* proc = process_get_current();
    if (!proc || !source || !target) return -EFAULT;
    if (proc->euid != 0) return -EPERM;
    if (proc->user_mode &&
        (!is_valid_user_range((const void*)(uintptr_t)source, 1) ||
         !is_valid_user_range((const void*)(uintptr_t)target, 1)))
        return -EFAULT;
    char type[16];
    type[0] = '\0';
    if (fstype) {
        int result = copy_path_from_caller(proc, type, sizeof(type),
                                           (const char*)(uintptr_t)fstype);
        if (result < 0) return result;
        if (strcmp(type, "fat32") != 0 && strcmp(type, "vfat") != 0 &&
            strcmp(type, "ext2") != 0 && strcmp(type, "tachfs") != 0)
            return -ENOTSUP;
    }
    char src[256], dst[256];
    int result = fetch_path(proc, source, src, sizeof(src));
    if (result < 0) return result;
    result = fetch_path(proc, target, dst, sizeof(dst));
    if (result < 0) return result;
    if (strncmp(src, "/dev/", 5) != 0) return -ENODEV;
    struct blkdev* dev = blk_find(src + 5);
    if (!dev) return -ENODEV;
    if (strcmp(type, "ext2") == 0) return ext2_vfs_mount(dev, dst);
    if (strcmp(type, "tachfs") == 0) return tachfs_vfs_mount(dev, dst);
    if (type[0]) return fat32_vfs_mount(dev, dst);
    /* No type given: keep FAT32 as the default, but fall back to ext2 when
     * the volume is not FAT. */
    result = fat32_vfs_mount(dev, dst);
    if (result == -ENOEXEC || result == -EINVAL)
        result = ext2_vfs_mount(dev, dst);
    return result;
#endif
}

static long sys_umount(uint64_t target, uint64_t u2, uint64_t u3, uint64_t u4,
                       uint64_t u5, uint64_t u6) {
    (void)u2; (void)u3; (void)u4; (void)u5; (void)u6;
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    if (proc->euid != 0) return -EPERM;
    int result = (int)path_op(target, vfs_umount);
#if TACH_FEATURE_BLOCK
    if (result == 0) (void)blk_sync_all();
#endif
    return result;
}

/* kqueue: create a queue, then add/wait events with kevent(). Timeouts are a
 * timespec-like { long seconds; long nanoseconds; }. */
static long sys_kqueue(uint64_t u1, uint64_t u2, uint64_t u3, uint64_t u4,
                       uint64_t u5, uint64_t u6) {
    (void)u1; (void)u2; (void)u3; (void)u4; (void)u5; (void)u6;
    return kqueue_create();
}

static long sys_kqueue_close(uint64_t kq, uint64_t u2, uint64_t u3,
                             uint64_t u4, uint64_t u5, uint64_t u6) {
    (void)u2; (void)u3; (void)u4; (void)u5; (void)u6;
    kqueue_close((int)kq);
    return 0;
}

#define KEVENT_MAX_CHANGES 8
#define KEVENT_MAX_EVENTS 16

static long sys_kevent(uint64_t kq, uint64_t changelist, uint64_t nchanges,
                       uint64_t eventlist, uint64_t nevents, uint64_t timeout) {
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    if ((int64_t)nchanges < 0 || (int64_t)nevents < 0) return -EINVAL;
    if (nchanges > KEVENT_MAX_CHANGES || nevents > KEVENT_MAX_EVENTS)
        return -E2BIG;

    kevent_t changes[KEVENT_MAX_CHANGES];
    kevent_t events[KEVENT_MAX_EVENTS];
    memset(changes, 0, sizeof(changes));
    memset(events, 0, sizeof(events));

    if (nchanges) {
        int result = copy_from_caller(proc, changes,
            (const void*)(uintptr_t)changelist,
            (size_t)nchanges * sizeof(kevent_t));
        if (result < 0) return result;
    }
    struct { long seconds; long nanoseconds; } timespec;
    void* timeout_pointer = NULL;
    if (timeout) {
        int result = copy_from_caller(proc, &timespec,
            (const void*)(uintptr_t)timeout, sizeof(timespec));
        if (result < 0) return result;
        timeout_pointer = &timespec;
    }

    int result = kevent((int)kq, nchanges ? changes : NULL, (int)nchanges,
                        nevents ? events : NULL, (int)nevents,
                        timeout_pointer);
    if (result < 0) return result;
    if (result > 0 && nevents) {
        int copied = copy_to_caller(proc, (void*)(uintptr_t)eventlist,
                                    events,
                                    (size_t)result * sizeof(kevent_t));
        if (copied < 0) return copied;
    }
    return result;
}

/* Message ports: used by the bootstrap server and the launchd-like tachd. */
static long sys_port_create(uint64_t max_messages, uint64_t u2, uint64_t u3,
                            uint64_t u4, uint64_t u5, uint64_t u6) {
    (void)u2; (void)u3; (void)u4; (void)u5; (void)u6;
    if (!process_get_current()) return -ESRCH;
    port_handle_t port = port_create((uint32_t)max_messages);
    return port == (port_handle_t)-1 ? -ENOSPC : (long)port;
}

static long sys_port_destroy(uint64_t port, uint64_t u2, uint64_t u3,
                             uint64_t u4, uint64_t u5, uint64_t u6) {
    (void)u2; (void)u3; (void)u4; (void)u5; (void)u6;
    port_destroy((port_handle_t)port);
    return 0;
}

static long sys_port_send(uint64_t port, uint64_t message_pointer, uint64_t u3,
                          uint64_t u4, uint64_t u5, uint64_t u6) {
    (void)u3; (void)u4; (void)u5; (void)u6;
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    if (!message_pointer) return -EFAULT;
    ipc_msg_t message;
    int result = copy_from_caller(proc, &message,
        (const void*)(uintptr_t)message_pointer, sizeof(message));
    if (result < 0) return result;
    return port_send((port_handle_t)port, &message);
}

static long sys_port_recv(uint64_t port, uint64_t message_pointer,
                          uint64_t timeout, uint64_t u4, uint64_t u5,
                          uint64_t u6) {
    (void)u4; (void)u5; (void)u6;
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    if (!message_pointer) return -EFAULT;
    ipc_msg_t message;
    int result = port_recv((port_handle_t)port, &message, (uint32_t)timeout);
    if (result < 0) return result;
    return copy_to_caller(proc, (void*)(uintptr_t)message_pointer,
                          &message, sizeof(message));
}

static long sys_port_register(uint64_t name_pointer, uint64_t port,
                              uint64_t u3, uint64_t u4, uint64_t u5,
                              uint64_t u6) {
    (void)u3; (void)u4; (void)u5; (void)u6;
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    char name[64];
    int result = copy_path_from_caller(proc, name, sizeof(name),
        (const char*)(uintptr_t)name_pointer);
    if (result < 0) return result;
    return port_register_name(name, (port_handle_t)port);
}

static long sys_port_lookup(uint64_t name_pointer, uint64_t u2, uint64_t u3,
                            uint64_t u4, uint64_t u5, uint64_t u6) {
    (void)u2; (void)u3; (void)u4; (void)u5; (void)u6;
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    char name[64];
    int result = copy_path_from_caller(proc, name, sizeof(name),
        (const char*)(uintptr_t)name_pointer);
    if (result < 0) return result;
    port_handle_t port = port_lookup_name(name);
    return port == (port_handle_t)-1 ? -ENOENT : (long)port;
}

/* Network sockets: socket/bind/connect plus send/recv on the fd. */
static long sys_socket(uint64_t type, uint64_t protocol, uint64_t u3,
                       uint64_t u4, uint64_t u5, uint64_t u6) {
    (void)u3; (void)u4; (void)u5; (void)u6;
    if (!process_get_current()) return -ESRCH;
    return net_socket((int)type, (int)protocol);
}

static long sys_bind(uint64_t fd, uint64_t address, uint64_t length,
                     uint64_t u4, uint64_t u5, uint64_t u6) {
    (void)u4; (void)u5; (void)u6;
    struct process* proc = process_get_current();
    if (!proc || !address) return -EFAULT;
    if (length < sizeof(struct net_sockaddr)) return -EINVAL;
    struct net_sockaddr local;
    int result = copy_from_caller(proc, &local,
        (const void*)(uintptr_t)address, sizeof(local));
    if (result < 0) return result;
    return net_bind((int)fd, &local);
}

static long sys_connect(uint64_t fd, uint64_t address, uint64_t length,
                        uint64_t u4, uint64_t u5, uint64_t u6) {
    (void)u4; (void)u5; (void)u6;
    struct process* proc = process_get_current();
    if (!proc || !address) return -EFAULT;
    if (length < sizeof(struct net_sockaddr)) return -EINVAL;
    struct net_sockaddr remote;
    int result = copy_from_caller(proc, &remote,
        (const void*)(uintptr_t)address, sizeof(remote));
    if (result < 0) return result;
    return net_connect((int)fd, &remote);
}

static long sys_send(uint64_t fd, uint64_t buffer, uint64_t length,
                     uint64_t u4, uint64_t u5, uint64_t u6) {
    (void)u4; (void)u5; (void)u6;
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    if (!buffer && length) return -EFAULT;
    uint8_t local[512];
    if (length > sizeof(local)) return -E2BIG;
    int result = copy_from_caller(proc, local, (const void*)(uintptr_t)buffer,
                                  (size_t)length);
    if (result < 0) return result;
    return net_send((int)fd, local, (size_t)length);
}

static long sys_recv(uint64_t fd, uint64_t buffer, uint64_t length,
                     uint64_t u4, uint64_t u5, uint64_t u6) {
    (void)u4; (void)u5; (void)u6;
    struct process* proc = process_get_current();
    if (!proc) return -ESRCH;
    if (!buffer && length) return -EFAULT;
    uint8_t local[512];
    if (length > sizeof(local)) length = sizeof(local);
    int result = net_recv((int)fd, local, (size_t)length);
    if (result < 0) return result;
    int copied = copy_to_caller(proc, (void*)(uintptr_t)buffer, local,
                                (size_t)result);
    return copied < 0 ? copied : result;
}

static long sys_setpriority(uint64_t pid, uint64_t nice_value, uint64_t u3,
                            uint64_t u4, uint64_t u5, uint64_t u6) {
    (void)u3; (void)u4; (void)u5; (void)u6;
    struct process* proc = pid ? process_get((pid_t)pid)
                               : process_get_current();
    if (!proc) return -ESRCH;
    return scheduler_set_nice(proc, (int)nice_value);
}

static long sys_getpriority(uint64_t pid, uint64_t u2, uint64_t u3,
                            uint64_t u4, uint64_t u5, uint64_t u6) {
    (void)u2; (void)u3; (void)u4; (void)u5; (void)u6;
    struct process* proc = pid ? process_get((pid_t)pid)
                               : process_get_current();
    return proc ? (long)proc->nice : -ESRCH;
}

void syscall_init(void) {
    memset(g_syscalls, 0, sizeof(g_syscalls));
    syscall_register(SYS_DLOPEN, sys_dlopen);
    syscall_register(SYS_DLSYM, sys_dlsym);
    syscall_register(SYS_DLCLOSE, sys_dlclose);
    syscall_register(SYS_EXIT, sys_exit);
    syscall_register(SYS_READ, sys_read);
    syscall_register(SYS_WRITE, sys_write);
    syscall_register(SYS_OPEN, sys_open);
    syscall_register(SYS_CLOSE, sys_close);
    syscall_register(SYS_UNLINK, sys_unlink);
    syscall_register(SYS_GETPID, sys_getpid);
    syscall_register(SYS_FORK, sys_fork);
    syscall_register(SYS_EXECVE, sys_execve);
    syscall_register(SYS_WAITPID, sys_waitpid);
    syscall_register(SYS_KILL, sys_kill);
    syscall_register(SYS_SIGACTION, sys_sigaction);
    syscall_register(SYS_BRK, sys_brk);
    syscall_register(SYS_MMAP, sys_mmap);
    syscall_register(SYS_MUNMAP, sys_munmap);
    syscall_register(SYS_GETPPID, sys_getppid);
    syscall_register(SYS_GETUID, sys_getuid);
    syscall_register(SYS_SETUID, sys_setuid);
    syscall_register(SYS_LSEEK, sys_lseek);
    syscall_register(SYS_DUP, sys_dup);
    syscall_register(SYS_DUP2, sys_dup2);
    syscall_register(SYS_PIPE, sys_pipe);
    syscall_register(SYS_STAT, sys_stat);
    syscall_register(SYS_FSTAT, sys_fstat);
    syscall_register(SYS_GETDENTS, sys_getdents);
    syscall_register(SYS_CHDIR, sys_chdir);
    syscall_register(SYS_GETCWD, sys_getcwd);
    syscall_register(SYS_MKDIR, sys_mkdir);
    syscall_register(SYS_RMDIR, sys_rmdir);
    syscall_register(SYS_RENAME, sys_rename);
    syscall_register(SYS_SYNC, sys_sync);
    syscall_register(SYS_MOUNT, sys_mount);
    syscall_register(SYS_UMOUNT, sys_umount);
    syscall_register(SYS_KQUEUE, sys_kqueue);
    syscall_register(SYS_KEVENT, sys_kevent);
    syscall_register(SYS_KQUEUE_CLOSE, sys_kqueue_close);
    syscall_register(SYS_PORT_CREATE, sys_port_create);
    syscall_register(SYS_PORT_DESTROY, sys_port_destroy);
    syscall_register(SYS_PORT_SEND, sys_port_send);
    syscall_register(SYS_PORT_RECV, sys_port_recv);
    syscall_register(SYS_PORT_REGISTER, sys_port_register);
    syscall_register(SYS_PORT_LOOKUP, sys_port_lookup);
    syscall_register(SYS_SOCKET, sys_socket);
    syscall_register(SYS_BIND, sys_bind);
    syscall_register(SYS_CONNECT, sys_connect);
    syscall_register(SYS_SEND, sys_send);
    syscall_register(SYS_RECV, sys_recv);
    syscall_register(SYS_SETPRIORITY, sys_setpriority);
    syscall_register(SYS_GETPRIORITY, sys_getpriority);
}

long syscall_dispatch(int num, uint64_t arg1, uint64_t arg2, uint64_t arg3,
                      uint64_t arg4, uint64_t arg5, uint64_t arg6) {
    if (num < 0 || num >= SYSCALL_TABLE_SIZE || !g_syscalls[num]) {
        return -ENOSYS;
    }
    return g_syscalls[num](arg1, arg2, arg3, arg4, arg5, arg6);
}

void syscall_register(int num, syscall_handler_t handler) {
    if (num >= 0 && num < SYSCALL_TABLE_SIZE) {
        g_syscalls[num] = handler;
    }
}

const char* syscall_name(int num) {
    switch (num) {
        case SYS_EXIT: return "exit";
        case SYS_READ: return "read";
        case SYS_WRITE: return "write";
        case SYS_OPEN: return "open";
        case SYS_CLOSE: return "close";
        case SYS_UNLINK: return "unlink";
        case SYS_GETPID: return "getpid";
        case SYS_FORK: return "fork";
        case SYS_EXECVE: return "execve";
        case SYS_WAITPID: return "waitpid";
        case SYS_KILL: return "kill";
        case SYS_SIGACTION: return "sigaction";
        case SYS_BRK: return "brk";
        case SYS_MMAP: return "mmap";
        case SYS_MUNMAP: return "munmap";
        case SYS_GETPPID: return "getppid";
        case SYS_GETUID: return "getuid";
        case SYS_SETUID: return "setuid";
        case SYS_LSEEK: return "lseek";
        case SYS_DUP: return "dup";
        case SYS_DUP2: return "dup2";
        case SYS_PIPE: return "pipe";
        case SYS_STAT: return "stat";
        case SYS_FSTAT: return "fstat";
        case SYS_GETDENTS: return "getdents";
        case SYS_CHDIR: return "chdir";
        case SYS_GETCWD: return "getcwd";
        case SYS_MKDIR: return "mkdir";
        case SYS_RMDIR: return "rmdir";
        case SYS_RENAME: return "rename";
        case SYS_SYNC: return "sync";
        case SYS_MOUNT: return "mount";
        case SYS_UMOUNT: return "umount";
        case SYS_KQUEUE: return "kqueue";
        case SYS_KEVENT: return "kevent";
        case SYS_KQUEUE_CLOSE: return "kqueue_close";
        case SYS_PORT_CREATE: return "port_create";
        case SYS_PORT_DESTROY: return "port_destroy";
        case SYS_PORT_SEND: return "port_send";
        case SYS_PORT_RECV: return "port_recv";
        case SYS_PORT_REGISTER: return "port_register";
        case SYS_PORT_LOOKUP: return "port_lookup";
        case SYS_SOCKET: return "socket";
        case SYS_BIND: return "bind";
        case SYS_CONNECT: return "connect";
        case SYS_SEND: return "send";
        case SYS_RECV: return "recv";
        case SYS_SETPRIORITY: return "setpriority";
        case SYS_GETPRIORITY: return "getpriority";
        default: return NULL;
    }
}
