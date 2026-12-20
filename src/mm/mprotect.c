/* mm/mprotect.c - Politica W^X (Write^XOR-eXecute) do kernel.
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * A aplicacao e' estrutural, nao uma varredura: em x86_64 o tradutor de
 * flags (arch/x86_64/paging.c, native_flags) acende o bit NX em TODO PTE
 * criado sem VMM_EXECUTABLE — dados do kernel e do usuario ja nascem
 * nao-executaveis, e a pagina de codigo so' ganha executavel quando o
 * ELF loader pede (PT_LOAD com PF_X). Em i686 sem PAE o bit NX nao
 * existe na arquitetura; a chamada registra a limitacao no log em vez
 * de fingir protecao.
 */
#include <kernel/types.h>
#include <kernel/klog.h>
#include <mm/mprotect.h>
#include <mm/vmm.h>

void mprotect_enforce_wx(void)
{
#if defined(__x86_64__)
    /* NX e' aplicado por PTE na criacao (paging.c): paginas sem
     * VMM_EXECUTABLE recebem X86_PTE_NX. Nada a corrigir aqui — a
     * assinatura existe para o boot registrar a politica. */
    klog_info("wx", "W^X: NX bit applied per-PTE (x86_64); data pages "
                     "are non-executable by construction");
#else
    klog_info("wx", "W^X: i686 without PAE has no NX bit; executable "
                     "protection unavailable (documented limitation)");
#endif
}
