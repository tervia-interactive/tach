#include <kernel/types.h>
/* HAL CPU Dispatcher */
#include <hal/cpu.h>

void hal_cpu_halt(void) {
#if (defined(__i386__) || defined(__x86_64__)) && !defined(TACH_HOST_TEST)
    /* A single hlt: the next interrupt wakes us and the caller re-checks its
     * condition. A busy loop here would make hal_timer_sleep never return. */
    __asm__ volatile("hlt");
#elif !defined(TACH_HOST_TEST)
    /* Architecture-specific halt for ports without an implementation. */
    for (;;) {}
#endif
}

void hal_cpu_cli(void) {
#if defined(__i386__) || defined(__x86_64__)
#ifndef TACH_HOST_TEST
    __asm__ volatile("cli" ::: "memory");
#endif
#endif
}

void hal_cpu_sti(void) {
#if defined(__i386__) || defined(__x86_64__)
#ifndef TACH_HOST_TEST
    __asm__ volatile("sti" ::: "memory");
#endif
#endif
}
