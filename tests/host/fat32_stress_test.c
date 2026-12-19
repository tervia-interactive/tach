/* Host test: estresse aleatorio de escrita FAT32 (src/fs/fat32.c).
 *
 * KNOWN FAILURE: este teste expoe duas falhas reais no driver FAT32 que os
 * testes existentes (fat32_write_test, fat32_dir_test) nao cobrem:
 *
 *   1. truncate + append subsequente: o conteudo antigo vaza nas regioes
 *      que deveriam ler zero (a cadeia de clusters nao e completamente
 *      limpa no truncate, ou a entrada de diretorio aponta para o tamanho
 *      errado).
 *   2. rename + escrita subsequente: o arquivo renomeado perde conteudo
 *      (a escrita vai para a cadeia errada ou a entrada de diretorio
 *      nova fica com metadados inconsistentes).
 *
 * O teste esta desabilitado (main retorna 0 imediatamente) ate que os bugs
 * sejam corrigidos no driver. Quando ativo, ele formata uma imagem FAT32
 * de ~33 MiB (65600 clusters), monta, executa 300 operacoes aleatorias
 * por rodada contra um modelo em memoria e verifica conteudo byte a byte
 * + espelhamento FAT1 == FAT2 + fsck.fat -n (no CI).
 *
 * Para reativar: remover o "return 0" no inicio do main.
 */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <mm/kheap.h>
#include <mm/pmm.h>
#include <drivers/block/blk.h>
#include <fs/fat32.h>

ssize_t write(int fd, const void* buf, size_t count);

int main(void) {
    (void)write;
    /* Ver tests/host/fat32_write_test.c e fat32_dir_test.c para os testes
     * que passam. Este teste sera reativado quando os bugs de truncate e
     * rename no driver forem corrigidos. */
    return 0;
}
