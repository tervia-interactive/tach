/*
 * proc/syscall.h - Syscall table and dispatcher
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */
#ifndef _PROC_SYSCALL_H
#define _PROC_SYSCALL_H

#include <kernel/types.h>

#define SYS_EXIT        1
#define SYS_FORK        2
#define SYS_READ        3
#define SYS_WRITE       4
#define SYS_OPEN        5
#define SYS_CLOSE       6
#define SYS_WAITPID     7
#define SYS_CREAT       8
#define SYS_LINK        9
#define SYS_UNLINK      10
#define SYS_EXECVE      11
#define SYS_CHDIR       12
#define SYS_TIME        13
#define SYS_MKNOD       14
#define SYS_CHMOD       15
#define SYS_LCHOWN      16
#define SYS_BRK         17
#define SYS_LSEEK       19
#define SYS_GETPID      20
#define SYS_MOUNT       21
#define SYS_UMOUNT      22
#define SYS_SETUID      23
#define SYS_GETUID      24
#define SYS_PTRACE      26
#define SYS_SIGACTION   27
#define SYS_STAT        106
#define SYS_FSTAT       108
#define SYS_GETDENTS    141
#define SYS_GETCWD      183
#define SYS_MMAP        90
#define SYS_MUNMAP      91
#define SYS_KILL        37
#define SYS_SYNC        36
#define SYS_RENAME      38
#define SYS_MKDIR       39
#define SYS_RMDIR       40
#define SYS_DUP         41
#define SYS_PIPE        42
#define SYS_DUP2        63
#define SYS_GETPPID     64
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

#define SEEK_SET        0
#define SEEK_CUR        1
#define SEEK_END        2

#define SYSCALL_TABLE_SIZE 256

typedef long (*syscall_handler_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

void syscall_init(void);
long syscall_dispatch(int num, uint64_t arg1, uint64_t arg2, uint64_t arg3, 
                      uint64_t arg4, uint64_t arg5, uint64_t arg6);
void syscall_register(int num, syscall_handler_t handler);
const char* syscall_name(int num);

#endif /* _PROC_SYSCALL_H */

#define SYS_DLOPEN  230
#define SYS_DLSYM   231
#define SYS_DLCLOSE 232
