/* libc_so.ld - script de link da libc.so (ET_DYN, carregavel pelo kernel
 * loader_dyn.c). Diferente dos executaveis (user.ld), aqui:
 *   - NAO ha ENTRY nem endereco fixo (o loader aplica base 0x70000000+);
 *   - .dynsym/.dynstr/.rel.dyn/.rela.dyn/.hash/.gnu.hash sao PRESERVADOS
 *     (sao a interface com dlsym — o user.ld dos binarios os descarta);
 *   - segments: text+rodata juntos (RX), dados em seguida (RW) — o
 *     loader marca escrita apenas nas paginas de PT_LOAD com PF_W.
 */
SECTIONS {
    . = 0;
    .text     : { *(.text*) }
    .rodata   : { *(.rodata*) }
    .dynsym   : { *(.dynsym) }
    .dynstr   : { *(.dynstr) }
    .rel.dyn  : { *(.rel.dyn) }
    .rela.dyn : { *(.rela.dyn) }
    .hash     : { *(.hash) }
    .gnu.hash : { *(.gnu.hash) }
    .data     : { *(.data*) }
    .bss      : { *(.bss*) *(COMMON) }
    /DISCARD/ : { *(.comment) *(.eh_frame) *(.note.*) }
}
