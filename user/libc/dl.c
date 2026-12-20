/* dlopen/dlsym/dlclose wrappers over SYS_DLOPEN/DLSYM/DLCLOSE.
 *
 * O kernel loader (src/proc/loader_dyn.c) faz todo o trabalho: mapear o
 * ET_DYN no processo atual, aplicar relocations e publicar .dynsym.
 * AQUI so empacotamos as syscalls com a mesma maquinaria de libc.c
 * (raw_syscall com inline asm int 0x80 para i686 e x86_64).
 */
#include <tach.h>

/* RTLD_* vem de <tach.h>. O loader do kernel ignora o modo: RTLD_NOW e
 * RTLD_LAZY sao equivalentes porque o kernel aplica todas as relocs no
 * dlopen. */

static long raw_syscall(long number, long a1, long a2, long a3,
                        long a4, long a5, long a6) {
#if defined(__x86_64__)
    register long r10 __asm__("r10") = a4;
    register long r8 __asm__("r8") = a5;
    register long r9 __asm__("r9") = a6;
    register long rax __asm__("rax") = number;
    register long rdi __asm__("rdi") = a1;
    register long rsi __asm__("rsi") = a2;
    register long rdx __asm__("rdx") = a3;
    __asm__ volatile("int $0x80" : "+a"(rax)
                     : "D"(rdi), "S"(rsi), "d"(rdx),
                       "r"(r10), "r"(r8), "r"(r9) : "memory", "cc");
    return rax;
#else
    register long eax __asm__("eax") = number;
    register long ebx __asm__("ebx") = a1;
    register long ecx __asm__("ecx") = a2;
    register long edx __asm__("edx") = a3;
    register long esi __asm__("esi") = a4;
    register long edi __asm__("edi") = a5;
    register long ebp __asm__("ebp") = a6;
    __asm__ volatile("int $0x80" : "+a"(eax)
                     : "b"(ebx), "c"(ecx), "d"(edx),
                       "S"(esi), "D"(edi), "r"(ebp) : "memory", "cc");
    return eax;
#endif
}

void* dlopen(const char* name, int flags) {
    long h = raw_syscall(SYS_DLOPEN, (long)name, (long)flags, 0, 0, 0, 0);
    return h < 0 ? (void*)0 : (void*)h;
}
void* dlsym(void* handle, const char* symbol) {
    long a = raw_syscall(SYS_DLSYM, (long)handle, (long)symbol, 0, 0, 0, 0);
    return a < 0 ? (void*)0 : (void*)a;
}
int dlclose(void* handle) {
    return (int)raw_syscall(SYS_DLCLOSE, (long)handle, 0, 0, 0, 0, 0);
}
