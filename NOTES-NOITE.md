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

---

# NOTES — sessão 2 de 2026-12-19 (fechando as lacunas da lista do usuário)

Branch `feat/dyn-vm-security-ci` a partir do main pós-PR #23. `make test`
(host) verde, kernels i686/x86_64 nos perfis console e desktop compilando.

## Feito e verificado

1. **ld.so/libc.so de verdade (tarefa 5/dynlink)** — `user/libc/libc.so`
   agora é gerada (ET_DYN, `-fPIC`, script `libc_so.ld` que preserva
   `.dynsym/.dynstr/.rel[a].dyn`, link com **`-Bsymbolic`**: sem ele o ld
   emite JMP_SLOT/GLOB_DAT internos que o loader do kernel ignora — GOT
   apontando para stubs lazy = crash no primeiro call; com ele só sobram
   12 `R_*_RELATIVE`). `user/bin/dyntest.c` dlopen/dlsym/dlclose a
   `/lib/libc.so` real do initrd (inclui reopen após dlclose).
   Correções de bugs reais no `loader_dyn.c`: a varredura de páginas do
   `dyn_map_image` tinha `page < (end + 4095) & ~mask` — precedência
   errada (`<` vence `&`), o loop nunca rodava; RELA/REL agora são lidos
   via alias físico (`dyn_read_user_word`) em vez de ponteiro direto no
   espaço do usuário; nomes de símbolos copiados para memória do kernel.
2. **VM (tarefa 6)** — swap reclaim (PMM seco → swap-out de página
   anônima + unmap; volta por fault via tabela vaddr→slot), guard page
   **no piso da região de 8 MiB do stack** (na 1ª versão ela ficava ao
   lado da página inicial e congelava o stack em 4 KiB — corrigido),
   COW no fork já existia e ganhou teste dedicado
   (`tests/host/vm_swap_test.c`: guard + COW + swap e2e byte a byte).
   Kernel context nunca é vítima de reclaim (suas páginas não têm como
   voltar por fault de usuário); cursor circular de varredura; slot
   re-rastreado quando o swap-in falha por falta de frame.
3. **Segurança (tarefa 16)** — `login(1)`/`su(1)`/`sudo(1)` +
   `/etc/passwd` (hash determinístico próprio, senhas de teste
   root=tach daemon=tach1 guest=tach2). Elevação pela via Unix de
   verdade: **bit setuid no arquivo** (tar ustar carrega modo/dono;
   `initrd.c` repassa ao VFS; `sys_execve` aplica `TACH_S_ISUID` ao
   **euid**), `uid`/`euid` separados no processo (sem isso um sudo
   setuid-root via `getuid()==0` e nem senha pedia), `setuid(2)` com
   regra euid-aware, checagens de permissão/mount/chmod pelo euid.
   ASLR por exec (`process->aslr_bias`: ET_DYN no elf_loader e base das
   DSOs no loader_dyn) e W^X declarado no boot (NX por PTE em x86_64 é
   estrutural no `paging.c`; i686 sem PAE não tem NX — limitação
   documentada no log, sem fingir).
4. **CI** — passo "drivers" com volumes reais (stick FAT32 no qemu-xhci,
   ext2 do `mke2fs`, tachfs do `tachfs-tools`) rodando com **`-smp 4`**
   e markers `scheduler: 4 CPU(s)`, `xhci:`, `audio: virtio-sound`,
   `fat32: us`, `ext2: vda mounted on /mnt2`, `tachfs: vdb mounted
   /mnt3` (automount do kernel agora tenta FAT32→/mnt, ext2→/mnt2,
   tachfs→/mnt3). e2e de segurança/dynlink pela serial (dyntest, login,
   su guest, `sudo cat /etc/passwd`), e2e de rede (wget contra
   `python3 -m http.server` via slirp 10.0.2.2, marker do DHCP
   `eth0: 10.0.2.15`), job novo `desktop-e2e` (perfil desktop pede
   framebuffer: tag multiboot2 de framebuffer adicionada ao
   `boot.S` do x86_64 — o header só tinha a end tag — e `gfxmode` no
   grub.cfg gerado; marker `compositor: ready`). Boot matrix agora
   exige `scheduler: N CPU(s)` por configuração.
5. **Bugs de build pré-existentes no main** (achados no caminho):
   `scheduler_mlfq.c` usava `MAX_CPUS` sem incluir `kernel/percpu.h`
   (x86_64 quebrado no main); userland/kernel i686 dependiam de libgcc
   32-bit sem tê-la garantida (play.c `__udivdi3`; userland agora liga
   `$(LIBGCC)` e o kernel ganha `src/lib/div64.c` com divisão 64-bit
   por software — fuzz de 10^6 casos contra a divisão nativa).
   `user/Makefile` inteiro estava com espaços em vez de TABs nas
   receitas (não parseava).
