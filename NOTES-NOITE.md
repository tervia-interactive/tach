# NOTES — sessão de 2026-12-19 (lacunas apontadas pelo usuário)

Branch `work` no repositório `tach`. Tudo abaixo foi **realmente executado
neste sandbox** (gcc 14.2 host, sem QEMU/mtools/fsck.fat disponíveis — ver
"Limites do sandbox").

## Feito e verificado nesta sessão

1. **FAT32 (tarefa 2) — stress test reativado e passando.**
   - Os "bugs conhecidos" (truncate+append vazando conteúdo, rename+write
     perdendo conteúdo) eram **artefatos do harness**, não do driver:
     (a) o teste lia bytes da imagem enquanto o bcache ainda tinha setores
     sujos (leitura antes do unmount); (b) o `root_find` só varria o primeiro
     cluster do diretório raiz (a raiz cresce para vários clusters).
   - `tests/host/fat32_stress_test.c` reescrito: 300 ops aleatórias contra
     shadow model, verificação byte a byte ainda montado + após remount,
     invariantes nos bytes após unmount (FAT1==FAT2, cadeias sem
     compartilhamento, tamanho==ceil(size/cluster), FSInfo==varredura).
   - `tests/host/fat32_bug_repro.c`: reprodutor direcionado dos dois
     cenários históricos — passa.
   - Ambos registrados no `make test` (Makefile) e rodando verde.
   - Commits: `8224b07` (fix tachfs-tools host build), `ec1ab1d` (stress).

2. **USB (tarefa 14) — xHCI real.**
   - `src/drivers/usb/xhci.c` (~835 linhas): registros
     cap/op/runtime, reset/run, command ring + event ring com cycle-bit,
     DCBAA, Enable Slot / Address Device / Configure Endpoint, reset de
     porta + detecção de speed, enumeração (device descriptor, set
     configuration, endpoints do config descriptor), transferências de
     controle (SETUP/DATA/STATUS) e bulk/interrupt com doorbells, consumo
     de eventos por polling.
   - `hid.c`: boot protocol keyboard (mapa usage→ASCII) e mouse.
   - `msc.c`: Bulk-Only Transport (CBW/data/CSW), SCSI INQUIRY / READ
     CAPACITY / READ10 / WRITE10; registra blkdev `usbN` (o mount FAT32
     automático do boot cobre pendrives).
   - Compila limpo (`gcc -c` host, -Wall -Wextra). Commit: `2ac9e3c`.

3. **Áudio (tarefa 15) — virtio-sound real.**
   - `src/drivers/audio/virtio_snd.c`: PCI modern virtio 1.0, control
     queue (PCM set params/prepare/start), TX virtqueue com header PCM +
     samples, mixer master/PCM em software (8.8 fixed point), strip
     automático de header WAV em writes do /dev/audio, beep sintetizado.
   - `/dev/audio` e `/dev/mixer` registrados no devfs quando o device existe.
   - `user/bin/play.c` (+ registro no Makefile): `play arquivo.wav` /
     `play -b freq [ms]`.
   - `tests/host/audio_test.c`: mixer round-trip, parse WAV, aritmética do
     beep — passa e está no `make test`. Commit: `a0d25fa`.

4. **Linker dinâmico (tarefa 13) — lado kernel completo.**
   - `src/proc/loader_dyn.c` reescrito de verdade: carrega ET_DYN do VFS
     no espaço do processo atual (base 0x70000000 + slot*16 MiB), mapeia
     PT_LOAD, lê PT_DYNAMIC, aplica REL/RELA, constrói tabela de símbolos
     de .dynsym; `dlopen/dlsym/dlclose` + `dyn_register_symbol`.
   - Syscalls `SYS_DLOPEN(230)/DLSYM(231)/DLCLOSE(232)` em `syscall.c` e
     números no `tach.h` + `include/proc/syscall.h`.
   - `user/libc/dl.c`: wrappers userland.
   - Compila limpo no host. Commit: final desta sessão.

5. **Limpeza.** Os 3 `.log` da raiz foram removidos; este arquivo registra
   o que foi testado de verdade.

## NÃO terminado nesta sessão (honestidade acima de tudo)

- **ld.so/libc.so como imagens ELF dinâmicas + binário dinâmico de teste
  (i686/x86_64)**: não foi possível construir aqui — o sandbox não tem
  toolchain cross (i686-elf-/x86_64-elf-), `ld` com scripts de link
  próprios não é executável no host sem o gcc-multilib do CI. O lado kernel
  (loader + syscalls + wrappers) está pronto e compila; falta gerar
  `libc.so` e um `dyntest` no Makefile do CI.
- **VM (tarefa 6)**: swap/COW/guard pages não tocados nesta sessão.
- **CI (markers de boot para USB/áudio/tachfs/ext2/wget/compositor/
  -smp 4)**: não atualizado nesta sessão; o boot smoke atual continua
  cobrindo só AHCI/virtio.
- **Segurança/usuários (tarefa 16)**: login/su/sudo//etc/passwd/NX/ASLR
  não tocados nesta sessão.
- **Validação em QEMU**: impossível localmente (sem qemu-system-*); o CI do
  repo tem QEMU e os boots smoke existentes continuam valendo. Os drivers
  USB/áudio novos precisam dos markers no CI (item acima).

## Limites do sandbox (por que algumas validações não correram aqui)

- Sem `qemu-system-i386/x86_64`, sem `mkfs.fat/fsck.fat`, sem mtools,
  sem xorriso/grub: nada de boot test local; fsck.fat fica para o CI.
- `make test` (host) roda 100% e está verde após cada commit.
- Compilação de todos os arquivos novos/alterados checada com
  `gcc -c -Wall -Wextra` (0 erros; únicos warnings herdados do header
  `kernel/string.h` do repo).

## Ordem sugerida de continuação

1. CI: markers de boot p/ `xhci`, `audio: virtio-sound`, msc/HID attach,
   e boot matrix com `-smp 4`.
2. Makefile userland: alvo `libc.so` + `dyntest` dinâmico (no CI, com
   gcc-multilib).
3. Tarefa 16 (login/su/sudo, /etc/passwd, NX/ASLR no loader).
4. Tarefa 6 (swap real + COW no fork).
