#include <kernel/errno.h>
#include <kernel/string.h>
#include <fs/vfs.h>
#include <fs/devfs.h>
#include <fs/procfs.h>
#include <fs/tmpfs.h>
#include <hal/console.h>
#include <mm/kheap.h>
#include <drivers/block/blk.h>

/* Os testes de host que linkam vfs.c sem a camada de bloco ficam sem discos:
 * as referencias sao fracas e viram NULL. */
extern size_t blk_count(void) __attribute__((weak));
extern struct blkdev* blk_get(size_t index) __attribute__((weak));
extern struct blkdev* blk_find(const char* name) __attribute__((weak));
extern int blk_read_bytes(struct blkdev*, uint64_t, void*, size_t) __attribute__((weak));
extern int blk_write_bytes(struct blkdev*, uint64_t, const void*, size_t) __attribute__((weak));

#define VFS_MAX_MEMFILES 64

static struct vnode g_root;
static struct vnode g_memfiles[VFS_MAX_MEMFILES];
static size_t g_memfile_count;

#define VFS_MAX_MOUNTS     8
#define VFS_MOUNT_PATH_MAX 64
struct vfs_mount {
    bool used;
    char path[VFS_MOUNT_PATH_MAX];
    const struct vfs_fsops* ops;
    void* fs;
};
static struct vfs_mount g_mounts[VFS_MAX_MOUNTS];

/* Montagem de maior prefixo (fronteira de componente). *rel = resto do
 * caminho dentro do FS ("/" se for o proprio ponto de montagem). */
static struct vfs_mount* mount_find(const char* path, const char** rel) {
    struct vfs_mount* best = NULL;
    size_t best_len = 0;
    if (!path) return NULL;
    for (size_t i = 0; i < VFS_MAX_MOUNTS; i++) {
        struct vfs_mount* m = &g_mounts[i];
        if (!m->used) continue;
        size_t len = strlen(m->path);
        if (strncmp(path, m->path, len) != 0) continue;
        if (path[len] != '\0' && path[len] != '/') continue;
        if (len > best_len) { best = m; best_len = len; }
    }
    if (best && rel) *rel = path[best_len] ? path + best_len : "/";
    return best;
}

/* Fallback fraco: binarios sem procfs.c (ex.: host test) veem /proc vazio.
 * O procfs.c do kernel define a versao forte. */
__attribute__((weak)) struct vnode* procfs_lookup(const char* path) {
    (void)path;
    return NULL;
}

/* Fallbacks fracos para binarios sem tmpfs.c (host test); o do kernel
 * define as versoes fortes. */
__attribute__((weak)) int tmpfs_owns(const char* path) {
    (void)path;
    return 0;
}
__attribute__((weak)) struct vnode* tmpfs_lookup(const char* path, int flags,
                                                 int* error) {
    (void)path; (void)flags;
    if (error) *error = -ENOENT;
    return NULL;
}
__attribute__((weak)) int tmpfs_unlink(const char* path) {
    (void)path;
    return -ENOENT;
}

__attribute__((weak)) int tmpfs_list(size_t index, struct dirent* entry) {
    (void)index; (void)entry;
    return 0;
}

/* Sem procfs.c (host test), /proc nao tem arquivos. */
__attribute__((weak)) size_t procfs_count(void) { return 0; }
__attribute__((weak)) const char* procfs_path(size_t index) {
    (void)index;
    return NULL;
}

static int simple_open(struct vnode* vnode, int flags) {
    (void)vnode; (void)flags;
    return 0;
}
static int simple_close(struct vnode* vnode) { (void)vnode; return 0; }

static ssize_t console_read(struct vnode* vnode, void* buffer, size_t count,
                            int64_t offset) {
    (void)vnode; (void)offset;
    if (!buffer) return -EFAULT;
    char* output = (char*)buffer;
    for (size_t i = 0; i < count; i++) {
        char c = hal_console_getchar();
        /* Ctrl+D (EOT): fim de arquivo. Devolve o que ja foi lido; com
         * nada lido, read() devolve 0 e programas como `cat` terminam. */
        if (c == 0x04) return (ssize_t)i;
        output[i] = c;
    }
    return (ssize_t)count;
}

/* /dev/null: leitura = EOF, escrita descarta. /dev/zero: leitura = zeros. */
static ssize_t null_read(struct vnode* vnode, void* buffer, size_t count,
                         int64_t offset) {
    (void)vnode; (void)buffer; (void)count; (void)offset;
    return 0;
}
static ssize_t null_write(struct vnode* vnode, const void* buffer,
                          size_t count, int64_t offset) {
    (void)vnode; (void)buffer; (void)offset;
    return (ssize_t)count;
}
static ssize_t zero_read(struct vnode* vnode, void* buffer, size_t count,
                         int64_t offset) {
    (void)vnode; (void)offset;
    if (!buffer) return -EFAULT;
    memset(buffer, 0, count);
    return (ssize_t)count;
}

static ssize_t console_write(struct vnode* vnode, const void* buffer,
                             size_t count, int64_t offset) {
    (void)vnode; (void)offset;
    if (!buffer) return -EFAULT;
    hal_console_write((const char*)buffer, count);
    return (ssize_t)count;
}
static int console_poll(struct vnode* vnode) {
    (void)vnode;
    return (hal_console_input_available() ? VFS_POLLIN : 0) | VFS_POLLOUT;
}
static int null_poll(struct vnode* vnode) {
    (void)vnode;
    return VFS_POLLOUT;
}
static int zero_poll(struct vnode* vnode) {
    (void)vnode;
    return VFS_POLLIN | VFS_POLLOUT;
}

static ssize_t memfile_read(struct vnode* vnode, void* buffer, size_t count,
                            int64_t offset) {
    if (!vnode || !buffer || offset < 0) return -EFAULT;
    if ((size_t)offset >= vnode->size) return 0;
    size_t available = vnode->size - (size_t)offset;
    if (count > available) count = available;
    memcpy(buffer, (const uint8_t*)vnode->data + (size_t)offset, count);
    return (ssize_t)count;
}

static struct vnode_ops g_console_ops = {
    .open = simple_open, .close = simple_close,
    .read = console_read, .write = console_write, .readdir = NULL,
    .poll = console_poll
};
static struct vnode_ops g_null_ops = {
    .open = simple_open, .close = simple_close,
    .read = null_read, .write = null_write, .readdir = NULL,
    .poll = null_poll
};
static struct vnode_ops g_zero_ops = {
    .open = simple_open, .close = simple_close,
    .read = zero_read, .write = null_write, .readdir = NULL,
    .poll = zero_poll
};
/* ---- /dev/<disco>: acesso bruto por byte ao dispositivo de bloco ---- */
static struct vnode g_disk_nodes[BLK_MAX_DEVICES];
static char g_disk_paths[BLK_MAX_DEVICES][BLK_NAME_MAX + 6];

static size_t disk_count(void) {
    return blk_count ? blk_count() : 0;
}

static struct blkdev* disk_dev(struct vnode* vnode) {
    return (struct blkdev*)vnode->data;
}

static ssize_t disk_read(struct vnode* vnode, void* buffer, size_t count,
                         int64_t offset) {
    struct blkdev* dev = disk_dev(vnode);
    if (!dev || !buffer || offset < 0) return -EINVAL;
    uint64_t total = dev->sectors * BLK_SECTOR_SIZE;
    if ((uint64_t)offset >= total) return 0;
    if (count > total - (uint64_t)offset) count = (size_t)(total - (uint64_t)offset);
    if (!count) return 0;
    int result = blk_read_bytes(dev, (uint64_t)offset, buffer, count);
    return result < 0 ? result : (ssize_t)count;
}

static ssize_t disk_write(struct vnode* vnode, const void* buffer, size_t count,
                          int64_t offset) {
    struct blkdev* dev = disk_dev(vnode);
    if (!dev || !buffer || offset < 0) return -EINVAL;
    if (dev->readonly) return -EROFS;
    uint64_t total = dev->sectors * BLK_SECTOR_SIZE;
    if ((uint64_t)offset >= total) return -ENOSPC;
    if (count > total - (uint64_t)offset) count = (size_t)(total - (uint64_t)offset);
    if (!count) return 0;
    int result = blk_write_bytes(dev, (uint64_t)offset, buffer, count);
    return result < 0 ? result : (ssize_t)count;
}

static int disk_poll(struct vnode* vnode) {
    (void)vnode;
    return VFS_POLLIN | VFS_POLLOUT;
}

static struct vnode_ops g_disk_ops = {
    .open = simple_open, .close = simple_close,
    .read = disk_read, .write = disk_write, .readdir = NULL,
    .poll = disk_poll
};

/* Vnode de "/dev/<nome>" se existir um dispositivo com esse nome. */
static struct vnode* disk_lookup(const char* path) {
    if (!blk_find || strncmp(path, "/dev/", 5) != 0 || !path[5]) return NULL;
    struct blkdev* dev = blk_find(path + 5);
    if (!dev) return NULL;
    for (size_t i = 0; i < disk_count(); i++) {
        if (blk_get(i) != dev) continue;
        struct vnode* vnode = &g_disk_nodes[i];
        if (vnode->data != dev || vnode->ops != &g_disk_ops) {
            memset(vnode, 0, sizeof(*vnode));
            vnode->type = VNODE_BLOCK;
            vnode->name = dev->name;
            vnode->parent = &g_root;
            vnode->data = dev;
            vnode->ops = &g_disk_ops;
        }
        vnode->size = (size_t)(dev->sectors * BLK_SECTOR_SIZE);
        return vnode;
    }
    return NULL;
}

static int memfile_poll(struct vnode* vnode) {
    (void)vnode;
    return VFS_POLLIN;
}

static struct vnode_ops g_memfile_ops = {
    .open = simple_open, .close = simple_close,
    .read = memfile_read, .write = NULL, .readdir = NULL,
    .poll = memfile_poll
};

/* ------------------------------------------------------------ diretorios
 *
 * Nao ha uma arvore de inodes: os diretorios sao derivados dos caminhos que
 * existem (arquivos do initrd, /proc, dispositivos fixos). "/bin" e um
 * diretorio porque "/bin/sh" existe. Cada diretorio aberto ganha um vnode
 * persistente num pequeno pool, indexado pelo caminho. */

#define VFS_MAX_DIRS 16
#define VFS_PREFIX_MAX (sizeof(g_memfiles[0].path) + 2)

static struct vnode g_dirs[VFS_MAX_DIRS];

static int dir_open(struct vnode* vnode, int flags) {
    (void)vnode;
    return (flags & O_ACCMODE) == O_RDONLY ? 0 : -EISDIR;
}
static ssize_t dir_read(struct vnode* vnode, void* buffer, size_t count,
                        int64_t offset) {
    (void)vnode; (void)buffer; (void)count; (void)offset;
    return -EISDIR; /* use getdents */
}
static struct vnode_ops g_dir_ops = {
    .open = dir_open, .close = simple_close,
    .read = dir_read, .write = NULL, .readdir = NULL
};

/* Entradas que nao vem de memfile nem de procfs/tmpfs. */
struct vfs_fixed_entry {
    const char* path;
    int type;
};
static const struct vfs_fixed_entry g_fixed[] = {
    {"/tmp", VNODE_DIR},
};
#define VFS_FIXED_COUNT (sizeof(g_fixed) / sizeof(g_fixed[0]))

static size_t candidate_total(void) {
    return devfs_count() + VFS_FIXED_COUNT + disk_count() +
           g_memfile_count + procfs_count();
}

/* i-esimo caminho conhecido (devfs, fixos, discos, initrd, depois /proc), na
 * mesma ordem sempre. false se o indice nao tem caminho. */
static bool candidate_at(size_t index, const char** path, int* type) {
    if (index < devfs_count()) {
        *path = devfs_path(index);
        *type = VNODE_CHAR;
        return *path != NULL;
    }
    index -= devfs_count();
    if (index < VFS_FIXED_COUNT) {
        *path = g_fixed[index].path;
        *type = g_fixed[index].type;
        return true;
    }
    index -= VFS_FIXED_COUNT;
    if (index < disk_count()) {
        struct blkdev* dev = blk_get(index);
        if (!dev) return false;
        char* buf = g_disk_paths[index];
        memcpy(buf, "/dev/", 5);
        size_t n = strlen(dev->name);
        if (n >= BLK_NAME_MAX) n = BLK_NAME_MAX - 1;
        memcpy(buf + 5, dev->name, n);
        buf[5 + n] = '\0';
        *path = buf;
        *type = VNODE_BLOCK;
        return true;
    }
    index -= disk_count();
    if (index < g_memfile_count) {
        *path = g_memfiles[index].path;
        *type = VNODE_FILE;
        return true;
    }
    index -= g_memfile_count;
    if (index < procfs_count()) {
        *path = procfs_path(index);
        *type = VNODE_FILE;
        return *path != NULL;
    }
    return false;
}

/* Monta o prefixo "dir/" ("/" para a raiz). false se nao couber. */
static bool dir_prefix(const char* dir, char* prefix, size_t* length) {
    size_t n = strlen(dir);
    if (n + 2 > VFS_PREFIX_MAX) return false;
    memcpy(prefix, dir, n);
    if (n != 1) prefix[n++] = '/';
    prefix[n] = '\0';
    *length = n;
    return true;
}

/* Se `path` esta abaixo do diretorio de prefixo `prefix`, devolve o tamanho
 * do primeiro componente e se ha mais componentes depois dele. */
static bool child_of(const char* path, const char* prefix, size_t prefix_length,
                     size_t* name_length, bool* nested) {
    if (strncmp(path, prefix, prefix_length) != 0) return false;
    const char* name = path + prefix_length;
    size_t length = 0;
    while (name[length] && name[length] != '/') length++;
    if (!length) return false;
    *name_length = length;
    *nested = name[length] == '/';
    return true;
}

static bool is_directory(const char* path) {
    if (strcmp(path, "/") == 0) return true;
    size_t n = strlen(path);
    if (n == 0 || path[n - 1] == '/') return false;
    char prefix[VFS_PREFIX_MAX];
    size_t prefix_length;
    if (!dir_prefix(path, prefix, &prefix_length)) return false;
    size_t total = candidate_total();
    for (size_t i = 0; i < total; i++) {
        const char* candidate;
        int type;
        size_t length;
        bool nested;
        if (candidate_at(i, &candidate, &type) &&
            child_of(candidate, prefix, prefix_length, &length, &nested))
            return true;
    }
    return false;
}

static struct vnode* dir_vnode(const char* path, int* error) {
    if (strlen(path) >= sizeof(g_dirs[0].path)) {
        if (error) *error = -ENAMETOOLONG;
        return NULL;
    }
    for (size_t i = 0; i < VFS_MAX_DIRS; i++)
        if (g_dirs[i].path[0] && strcmp(g_dirs[i].path, path) == 0)
            return &g_dirs[i];
    for (size_t i = 0; i < VFS_MAX_DIRS; i++) {
        struct vnode* vnode = &g_dirs[i];
        if (vnode->path[0]) continue;
        memset(vnode, 0, sizeof(*vnode));
        strncpy(vnode->path, path, sizeof(vnode->path) - 1);
        const char* base = vnode->path;
        for (const char* cursor = vnode->path; *cursor; cursor++)
            if (*cursor == '/') base = cursor + 1;
        vnode->name = (char*)base;
        vnode->type = VNODE_DIR;
        vnode->parent = &g_root;
        vnode->ops = &g_dir_ops;
        vnode->refcount = 1;
        return vnode;
    }
    if (error) *error = -ENOSPC;
    return NULL;
}

int vfs_readdir(struct vnode* dir, size_t index, struct dirent* entry) {
    if (!dir || !entry) return -EINVAL;
    if (dir->type != VNODE_DIR) return -ENOTDIR;
    if (dir->ops && dir->ops->readdir_at)
        return dir->ops->readdir_at(dir, index, entry);
    const char* path = dir == &g_root ? "/" : dir->path;
    if (!path[0]) return -EINVAL;
    if (strcmp(path, "/tmp") == 0) return tmpfs_list(index, entry);

    char prefix[VFS_PREFIX_MAX];
    size_t prefix_length;
    if (!dir_prefix(path, prefix, &prefix_length)) return -ENAMETOOLONG;

    size_t seen = 0;
    size_t total = candidate_total();
    for (size_t i = 0; i < total; i++) {
        const char* candidate;
        int type;
        size_t length;
        bool nested;
        if (!candidate_at(i, &candidate, &type) ||
            !child_of(candidate, prefix, prefix_length, &length, &nested))
            continue;
        if (length >= sizeof(entry->d_name)) continue;

        /* Um subdiretorio aparece uma vez so, na primeira ocorrencia. */
        bool duplicate = false;
        for (size_t j = 0; j < i && !duplicate; j++) {
            const char* other;
            int other_type;
            size_t other_length;
            bool other_nested;
            if (!candidate_at(j, &other, &other_type) ||
                !child_of(other, prefix, prefix_length, &other_length,
                          &other_nested))
                continue;
            duplicate = other_length == length &&
                        strncmp(other + prefix_length,
                                candidate + prefix_length, length) == 0;
        }
        if (duplicate) continue;
        if (seen++ != index) continue;

        memset(entry, 0, sizeof(*entry));
        memcpy(entry->d_name, candidate + prefix_length, length);
        entry->d_type = (uint8_t)(nested ? VNODE_DIR : type);
        entry->d_ino = (uint32_t)(i + 1u);
        entry->d_off = (uint32_t)(index + 1u);
        entry->d_reclen = (uint16_t)sizeof(*entry);
        return 1;
    }
    return 0;
}

void vfs_init(void) {
    memset(&g_root, 0, sizeof(g_root));
    g_root.type = VNODE_DIR;
    g_root.name = "/";
    g_root.ops = &g_dir_ops;
    g_root.refcount = 1;
    memset(g_dirs, 0, sizeof(g_dirs));
    memset(g_memfiles, 0, sizeof(g_memfiles));
    g_memfile_count = 0;
    memset(g_mounts, 0, sizeof(g_mounts));

    /* Fixed device nodes live in devfs. Registration order defines the
     * /dev listing order (console, tty, null, zero). */
    devfs_init();
    (void)devfs_register_device("console", &g_console_ops);
    (void)devfs_register_device("tty", &g_console_ops);
    (void)devfs_register_device("null", &g_null_ops);
    (void)devfs_register_device("zero", &g_zero_ops);
}

struct vnode* vfs_root(void) { return &g_root; }
struct vnode* vfs_console(void) { return devfs_lookup("/dev/console"); }

int vfs_mount(const char* path, struct vnode* root) {
    if (!path || !root) return -EINVAL;
    if (strcmp(path, "/") != 0) return -ENOTSUP;
    g_root = *root;
    return 0;
}

struct vnode* vfs_open_err(const char* path, int flags, int* error) {
    if (error) *error = -ENOENT;
    if (!path) return NULL;
    const char* rel;
    struct vfs_mount* mnt = mount_find(path, &rel);
    if (mnt) {
        if (!mnt->ops->open) {
            if (error) *error = -ENOTSUP;
            return NULL;
        }
        int err = 0;
        struct vnode* mv = mnt->ops->open(mnt->fs, rel, flags, &err);
        if (error) *error = mv ? 0 : (err < 0 ? err : -ENOENT);
        return mv;
    }
    struct vnode* vnode = NULL;
    if (strcmp(path, "/") == 0) vnode = &g_root;
    else if ((vnode = devfs_lookup(path)) != NULL) { /* /dev/<device> */ }
    else if ((vnode = disk_lookup(path)) != NULL) { /* /dev/<disco> */ }
    else if (tmpfs_owns(path)) {
        vnode = tmpfs_lookup(path, flags, error);
        if (!vnode) return NULL;
    }
    else if ((vnode = procfs_lookup(path)) == NULL) {
        for (size_t i = 0; i < g_memfile_count; i++) {
            if (strcmp(path, g_memfiles[i].path) == 0) {
                vnode = &g_memfiles[i];
                break;
            }
        }
    }
    if (!vnode && is_directory(path)) {
        vnode = dir_vnode(path, error);
        if (!vnode) return NULL;
    }
    if (!vnode) return NULL;
    if (vnode->ops && vnode->ops->open) {
        int result = vnode->ops->open(vnode, flags);
        if (result < 0) {
            if (error) *error = result;
            return NULL;
        }
    }
    vnode->refcount++;
    if (error) *error = 0;
    return vnode;
}

struct vnode* vfs_open(const char* path, int flags) {
    return vfs_open_err(path, flags, NULL);
}

/* Remove um arquivo. Somente /tmp e gravavel; o resto e somente leitura. */
int vfs_unlink(const char* path) {
    if (!path) return -EINVAL;
    const char* rel;
    struct vfs_mount* mnt = mount_find(path, &rel);
    if (mnt) return mnt->ops->unlink ? mnt->ops->unlink(mnt->fs, rel) : -ENOTSUP;
    if (tmpfs_owns(path)) return tmpfs_unlink(path);
    return -EROFS;
}

int vfs_mount_fs(const char* path, const struct vfs_fsops* ops, void* fs) {
    if (!path || !ops || path[0] != '/') return -EINVAL;
    size_t len = strlen(path);
    if (len < 2 || len >= VFS_MOUNT_PATH_MAX) return len < 2 ? -EINVAL : -ENAMETOOLONG;
    char norm[VFS_MOUNT_PATH_MAX];
    memcpy(norm, path, len + 1);
    if (vfs_normalize_path(norm) < 0 || strcmp(norm, path) != 0) return -EINVAL;
    struct vfs_mount* free_slot = NULL;
    for (size_t i = 0; i < VFS_MAX_MOUNTS; i++) {
        if (g_mounts[i].used) {
            if (strcmp(g_mounts[i].path, path) == 0) return -EBUSY;
        } else if (!free_slot) {
            free_slot = &g_mounts[i];
        }
    }
    if (!free_slot) return -ENOSPC;
    free_slot->used = true;
    memcpy(free_slot->path, path, len + 1);
    free_slot->ops = ops;
    free_slot->fs = fs;
    return 0;
}

/* Caminho do `index`-esimo ponto de montagem em uso (para /proc/mounts). */
const char* vfs_mount_path(size_t index) {
    for (size_t i = 0; i < VFS_MAX_MOUNTS; i++) {
        if (!g_mounts[i].used) continue;
        if (index-- == 0) return g_mounts[i].path;
    }
    return NULL;
}

int vfs_umount(const char* path) {
    if (!path) return -EINVAL;
    for (size_t i = 0; i < VFS_MAX_MOUNTS; i++) {
        struct vfs_mount* m = &g_mounts[i];
        if (!m->used || strcmp(m->path, path) != 0) continue;
        if (m->ops->sync) {
            int result = m->ops->sync(m->fs);
            if (result < 0) return result;
        }
        if (m->ops->unmount) {
            int result = m->ops->unmount(m->fs);
            if (result < 0) return result;
        }
        memset(m, 0, sizeof(*m));
        return 0;
    }
    return -EINVAL;
}

int vfs_mkdir(const char* path) {
    const char* rel;
    struct vfs_mount* m = mount_find(path, &rel);
    if (!path) return -EINVAL;
    if (!m) return -EROFS;
    return m->ops->mkdir ? m->ops->mkdir(m->fs, rel) : -ENOTSUP;
}

int vfs_rmdir(const char* path) {
    const char* rel;
    struct vfs_mount* m = mount_find(path, &rel);
    if (!path) return -EINVAL;
    if (!m) return -EROFS;
    return m->ops->rmdir ? m->ops->rmdir(m->fs, rel) : -ENOTSUP;
}

int vfs_rename(const char* old_path, const char* new_path) {
    const char *r1, *r2;
    if (!old_path || !new_path) return -EINVAL;
    struct vfs_mount* a = mount_find(old_path, &r1);
    struct vfs_mount* b = mount_find(new_path, &r2);
    if (a != b) return -EXDEV;
    if (!a) return -EROFS;
    return a->ops->rename ? a->ops->rename(a->fs, r1, r2) : -ENOTSUP;
}

int vfs_sync(void) {
    int first = 0;
    for (size_t i = 0; i < VFS_MAX_MOUNTS; i++) {
        struct vfs_mount* m = &g_mounts[i];
        if (!m->used || !m->ops->sync) continue;
        int result = m->ops->sync(m->fs);
        if (result < 0 && !first) first = result;
    }
    return first;
}

int vfs_close(struct vnode* vnode) {
    if (!vnode) return -EBADF;
    int result = 0;
    if (vnode->ops && vnode->ops->close) result = vnode->ops->close(vnode);
    if (vnode->refcount) vnode->refcount--;
    return result;
}

ssize_t vfs_read(struct vnode* vnode, void* buffer, size_t count,
                 int64_t offset) {
    if (!vnode || !vnode->ops || !vnode->ops->read) return -EBADF;
    return vnode->ops->read(vnode, buffer, count, offset);
}

ssize_t vfs_write(struct vnode* vnode, const void* buffer, size_t count,
                  int64_t offset) {
    if (!vnode || !vnode->ops || !vnode->ops->write) return -EBADF;
    return vnode->ops->write(vnode, buffer, count, offset);
}

int vfs_poll(struct vnode* vnode) {
    if (!vnode) return VFS_POLLHUP;
    if (vnode->ops && vnode->ops->poll) return vnode->ops->poll(vnode);
    switch (vnode->type) {
        case VNODE_DIR: return VFS_POLLIN;
        case VNODE_CHAR:
        case VNODE_BLOCK:
        case VNODE_PIPE: return VFS_POLLIN | VFS_POLLOUT;
        case VNODE_FILE:
        default: return VFS_POLLIN | VFS_POLLOUT;
    }
}

int vfs_register_memfile(const char* path, const void* data, size_t size) {
    if (!path || path[0] != '/' || !data || !size) return -EINVAL;
    if (strlen(path) >= sizeof(g_memfiles[0].path)) return -ENAMETOOLONG;
    for (size_t i = 0; i < g_memfile_count; i++)
        if (strcmp(path, g_memfiles[i].path) == 0) return -EEXIST;
    if (g_memfile_count >= VFS_MAX_MEMFILES) return -ENOSPC;

    struct vnode* vnode = &g_memfiles[g_memfile_count++];
    memset(vnode, 0, sizeof(*vnode));
    strncpy(vnode->path, path, sizeof(vnode->path) - 1);
    char* base = vnode->path;
    for (char* cursor = vnode->path; *cursor; cursor++)
        if (*cursor == '/') base = cursor + 1;
    vnode->name = base;
    vnode->type = VNODE_FILE;
    vnode->parent = &g_root;
    vnode->data = (void*)data;
    vnode->size = size;
    vnode->ops = &g_memfile_ops;
    vnode->refcount = 1;
    return 0;
}

int vfs_register_memfile_copy(const char* path, const void* data, size_t size) {
    if (!path || path[0] != '/' || !data || !size) return -EINVAL;
    void* copy = kmalloc(size);
    if (!copy) return -ENOMEM;
    memcpy(copy, data, size);
    int result = vfs_register_memfile(path, copy, size);
    if (result < 0) kfree(copy);
    return result;
}

int vfs_register_memfile_meta(const char* path, const void* data, size_t size,
                              uint32_t uid, uint32_t gid, uint32_t mode) {
    /* registra com copia propria e depois grava os metadados do cabecalho
     * do archive (dono + modo); stat os reporta e o execve honra o bit
     * setuid (base do su/sudo). */
    int result = vfs_register_memfile_copy(path, data, size);
    if (result < 0) return result;
    struct vnode* vnode = NULL;
    for (size_t i = 0; i < g_memfile_count; i++)
        if (strcmp(path, g_memfiles[i].path) == 0) { vnode = &g_memfiles[i]; break; }
    if (!vnode) return -ENOENT;
    vnode->owner_uid = uid;
    vnode->owner_gid = gid;
    vnode->mode_bits = mode & (0777u | TACH_S_ISUID | TACH_S_ISGID);
    return 0;
}

int vfs_read_file(const char* path, const void** data, size_t* size) {
    if (!path || !data || !size) return -EINVAL;
    for (size_t i = 0; i < g_memfile_count; i++) {
        if (strcmp(path, g_memfiles[i].path) != 0) continue;
        *data = g_memfiles[i].data;
        *size = g_memfiles[i].size;
        return 0;
    }
    return -ENOENT;
}

/* ------------------------------------------------------------- release/stat */

void vfs_release(struct vnode* vnode) {
    if (!vnode) return;
    (void)vfs_close(vnode);
    if (vnode->ops && vnode->ops->release) vnode->ops->release(vnode);
}

int vfs_stat_vnode(struct vnode* vnode, struct tach_stat* info) {
    if (!vnode || !info) return -EINVAL;
    memset(info, 0, sizeof(*info));
    uint32_t permissions = 0644u;
    switch (vnode->type) {
        case VNODE_DIR:
            info->st_mode = TACH_S_IFDIR;
            permissions = 0755u;
            info->st_nlink = 2;
            break;
        case VNODE_CHAR:
            info->st_mode = TACH_S_IFCHR;
            permissions = 0666u;
            break;
        case VNODE_BLOCK:
            info->st_mode = TACH_S_IFBLK;
            permissions = 0660u;
            break;
        case VNODE_LINK:
            info->st_mode = TACH_S_IFLNK;
            permissions = 0777u;
            break;
        case VNODE_PIPE:
            info->st_mode = TACH_S_IFIFO;
            permissions = 0600u;
            break;
        default:
            info->st_mode = TACH_S_IFREG;
            if (strncmp(vnode->path, "/bin/", 5) == 0 ||
                strncmp(vnode->path, "/sbin/", 6) == 0)
                permissions = 0755u;      /* executaveis do initrd */
            else if (strncmp(vnode->path, "/proc/", 6) == 0)
                permissions = 0444u;      /* gerado pelo kernel, so leitura */
            break;
    }
    info->st_mode |= permissions;
    /* Metadados do archive (initrd): dono e modo reais do arquivo —
     * inclusive o bit setuid, que o execve honra (su/sudo). */
    if (vnode->mode_bits) {
        info->st_mode &= ~(0777u | TACH_S_ISUID | TACH_S_ISGID);
        info->st_mode |= vnode->mode_bits;
    }
    info->st_uid = vnode->owner_uid;
    info->st_gid = vnode->owner_gid;
    if (!info->st_nlink) info->st_nlink = 1;
    info->st_ino = (uint32_t)((uintptr_t)vnode >> 4);
    if (vnode->type != VNODE_DIR) info->st_size = (uint64_t)vnode->size;
    return 0;
}

int vfs_stat(const char* path, struct tach_stat* info) {
    int error = -ENOENT;
    struct vnode* vnode = vfs_open_err(path, O_RDONLY, &error);
    if (!vnode) return error < 0 ? error : -ENOENT;
    int result = vfs_stat_vnode(vnode, info);
    vfs_release(vnode);
    return result;
}

/* ----------------------------------------------------------------- caminhos */

int vfs_normalize_path(char* path) {
    if (!path || path[0] != '/') return -EINVAL;
    /* A escrita (indice `length`) nunca ultrapassa a leitura (`cursor`),
     * entao normalizar no mesmo buffer e seguro. */
    size_t length = 1;
    size_t cursor = 1;
    while (path[cursor]) {
        while (path[cursor] == '/') cursor++;
        if (!path[cursor]) break;
        size_t start = cursor;
        while (path[cursor] && path[cursor] != '/') cursor++;
        size_t part = cursor - start;

        if (part == 1 && path[start] == '.') continue;
        if (part == 2 && path[start] == '.' && path[start + 1] == '.') {
            while (length > 1 && path[length - 1] != '/') length--;
            if (length > 1) length--; /* remove a barra que antecede o componente */
            continue;
        }
        if (length > 1) path[length++] = '/';
        memmove(path + length, path + start, part);
        length += part;
    }
    path[length] = '\0';
    return 0;
}

int vfs_resolve_path(const char* cwd, const char* path, char* out,
                     size_t capacity) {
    if (!path || !out || !capacity) return -EINVAL;
    if (!path[0]) return -ENOENT;
    size_t used = 0;
    if (path[0] != '/') {
        if (!cwd || cwd[0] != '/') cwd = "/";
        size_t cwd_length = strlen(cwd);
        if (cwd_length + 1 >= capacity) return -ENAMETOOLONG;
        memcpy(out, cwd, cwd_length);
        used = cwd_length;
        if (used > 1) out[used++] = '/';
    }
    size_t length = strlen(path);
    if (used + length >= capacity) return -ENAMETOOLONG;
    memcpy(out + used, path, length + 1);
    return vfs_normalize_path(out);
}
