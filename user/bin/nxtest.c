/* nxtest: prova que pagina de dados NAO executa (bit NX).
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Copia codigo de uma funcao existente para um buffer de .data (RW, sem
 * VMM_EXECUTABLE) e chama o endereco. Se o NX do processador estiver
 * respeitado, o acesso gera page fault (fetch de instruction em pagina
 * NX) e o kernel entrega SIGSEGV: a mensagem "nxtest: still alive" NAO
 * pode aparecer. O exit code 0 com "caught SIGSEGV" e' o sucesso; se o
 * retorno acontecer, NX nao esta sendo aplicado e o teste falha.
 */
#include <tach.h>
#include <tachc.h>

typedef int (*func_t)(void);

static int real_code(void) { return 1; }

/* buffer em .data: pagina RW sem bit executavel */
static unsigned char buffer[4096] __attribute__((aligned(4096)));

int main(void) {
    memcpy(buffer, (const void*)real_code, 64);

    func_t fn = (func_t)buffer;
    fn();                       /* deve tomar SIGSEGV antes de retornar */

    /* chegou aqui: a pagina executou — NX nao aplicado */
    eprintf("nxtest: still alive (NX NOT enforced)\n");
    return 1;
}
