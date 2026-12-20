/* libc_so.ld - script de link da libc.so (ET_DYN, carregavel pelo kernel
 * loader_dyn.c). Diferente dos executaveis (user.ld), aqui:
 *   - NAO ha ENTRY nem endereco fixo (o loader aplica base 0x70000000+);
 *   - .dynsym/.dynstr/.rel.dyn/.rela.dyn/.hash/.gnu.hash sao PRESERVADOS
 *     (sao a interface com dlsym — o user.ld dos binarios os descarta);
 *   - dois PT_LOAD separados, alinhados a pagina: text+rodata (RX) e
 *     dados (RW); o loader marca escrita apenas em PT_LOAD com PF_W,
 *     mantendo W^X (a versao de segmento unico saia RWE inteiro).
 */
SECTIONS {
    . = 0;
    .text     : {} :text
    .rodata   : {} :text
    .dynsym   : {} :text
    .dynstr   : {} :text
    .rel.dyn  : {} :text
    .rela.dyn : {} :text
    .hash     : {} :text
    .gnu.hash : {} :text
    . = ALIGN(0x1000);
    .data     : {} :data
    .dynamic  : {} :dynamic
    .bss      : {} :data
    /DISCARD/ : { *(.comment) *(.eh_frame) *(.note.*) }
}

PHDRS {
    text PT_LOAD FLAGS(5);   /* R+X */
    data PT_LOAD FLAGS(6);   /* R+W */
    dynamic PT_DYNAMIC;
}
