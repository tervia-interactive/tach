/*
 * user/libc/dlstart.c - CRT da libc.so
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * O kernel loader mapeia o ET_DYN inteiro (PT_LOAD) e aplica as
 * relocations antes de exportar os simbolos; nenhum codigo de inicio e
 * necessario aqui. O grupo vazio evita que o linkador descarte as
 * funcoes exportadas quando nenhum objeto as referencia.
 */
#include <tach.h>

/* O loader do kernel nao processa init/fini arrays; nada a executar. */

const char tach_libc_so_id[] = "libc.so tach-1.0";
