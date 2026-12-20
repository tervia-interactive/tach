/* dyntest: exercita o linker dinamico do kernel (dlopen/dlsym/dlclose)
 * sobre a libc.so real do userland.
 *
 * Fluxo: carrega /lib/libc.so, resolve puts_fd/strlen/strcmp, usa as
 * funcoes de fato (a saida aparece na serial), dlclose, reabre para
 * confirmar que a tabela por-processo sobrevive ao ciclo, e por fim
 * tenta um simbolo inexistente (deve vir NULL). Sai 0 se tudo ok,
 * 1 em caso de falha (mensagem no stderr).
 */
#include <tach.h>
#include <tachc.h>

int main(void) {
    void* libc = dlopen("/lib/libc.so", RTLD_NOW);
    if (!libc) {
        eprintf("dyntest: dlopen(/lib/libc.so) failed\n");
        return 1;
    }

    size_t (*dl_strlen)(const char*) = (size_t(*)(const char*))dlsym(libc, "strlen");
    int (*dl_strcmp)(const char*, const char*) =
        (int(*)(const char*, const char*))dlsym(libc, "strcmp");
    void (*dl_puts_fd)(int, const char*) =
        (void(*)(int, const char*))dlsym(libc, "puts_fd");
    if (!dl_strlen || !dl_strcmp || !dl_puts_fd) {
        eprintf("dyntest: dlsym failed for libc core symbols\n");
        return 1;
    }

    if (dl_strlen("tach-dyn") != 8 || dl_strcmp("a", "a") != 0) {
        eprintf("dyntest: resolved symbols behave wrong\n");
        return 1;
    }
    dl_puts_fd(1, "dyntest: libc.so loaded, symbols resolved and working\n");

    if (dlsym(libc, "no_such_symbol_anywhere") != (void*)0) {
        eprintf("dyntest: dlsym should return NULL for unknown symbol\n");
        return 1;
    }

    if (dlclose(libc) != 0) {
        eprintf("dyntest: dlclose failed\n");
        return 1;
    }

    /* Reabrir apos dlclose: slot reutilizavel e novo handle. */
    void* second = dlopen("/lib/libc.so", RTLD_NOW);
    if (!second) {
        eprintf("dyntest: reopen after dlclose failed\n");
        return 1;
    }
    void* again = dlsym(second, "strlen");
    if (!again) {
        eprintf("dyntest: dlsym after reopen failed\n");
        return 1;
    }
    dl_puts_fd(1, "dyntest: reload after dlclose ok\n");
    (void)dlclose(second);
    return 0;
}
