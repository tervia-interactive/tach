/* tach - ABI Header */
/* Kernel<->userland contract: struct/syscall version numbers */

#ifndef _KERNEL_ABI_H
#define _KERNEL_ABI_H

#include "kernel/types.h"

/* ABI version - increment on breaking changes */
#define TACH_ABI_VERSION_MAJOR 0
#define TACH_ABI_VERSION_MINOR 1

/* Syscall numbers */
#define SYS_EXIT        1
#define SYS_FORK        2
#define SYS_READ        3
#define SYS_WRITE       4
#define SYS_OPEN        5
#define SYS_CLOSE       6
#define SYS_WAITPID     7
#define SYS_EXECVE      11
#define SYS_BRK         17
#define SYS_GETPID      20
#define SYS_SIGACTION   27
#define SYS_KILL        37
#define SYS_MMAP        90
#define SYS_MUNMAP      91
#define SYS_KQUEUE      200
#define SYS_KEVENT      201
#define SYS_KQUEUE_CLOSE 202
#define SYS_PORT_CREATE 210
#define SYS_PORT_DESTROY 211
#define SYS_PORT_SEND   212
#define SYS_PORT_RECV   213
#define SYS_PORT_REGISTER 214
#define SYS_PORT_LOOKUP 215
#define SYS_SOCKET      220
#define SYS_BIND        221
#define SYS_CONNECT     222
#define SYS_SEND        223
#define SYS_RECV        224
#define SYS_SETPRIORITY 225
#define SYS_GETPRIORITY 226

/* Maximum syscall number */
#define SYS_MAX         100

/* Syscall convention markers */
#define SYSCALL_MARKER  0xDEADBEEF

#endif /* _KERNEL_ABI_H */
