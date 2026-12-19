#include <kernel/errno.h>
#include <kernel/string.h>
#include <mm/kheap.h>
#include <proc/fd.h>

/* Seed pool for early boot; beyond it, tables are allocated from the heap so
 * the number of processes is not capped by this array. */
#define FD_TABLE_POOL_SIZE 32

static struct fd_table g_fd_tables[FD_TABLE_POOL_SIZE];
static bool g_fd_table_used[FD_TABLE_POOL_SIZE];

/* Per-slot vnode hooks (see struct vnode_ops in fs/vfs.h). */
static void fd_notify_dup(struct vnode* vnode) {
    if (vnode && vnode->ops && vnode->ops->dup) vnode->ops->dup(vnode);
}

static void fd_notify_release(struct vnode* vnode) {
    if (vnode && vnode->ops && vnode->ops->release) vnode->ops->release(vnode);
}

struct fd_table* fd_table_create(void) {
    for (size_t i = 0; i < FD_TABLE_POOL_SIZE; i++) {
        if (!g_fd_table_used[i]) {
            g_fd_table_used[i] = true;
            memset(&g_fd_tables[i], 0, sizeof(g_fd_tables[i]));
            g_fd_tables[i].refcount = 1;
            return &g_fd_tables[i];
        }
    }
    struct fd_table* table = kzalloc(sizeof(*table));
    if (!table) return NULL;
    table->refcount = 1;
    table->heap_allocated = true;
    return table;
}

struct fd_table* fd_table_clone(const struct fd_table* source) {
    if (!source) return NULL;
    struct fd_table* clone = fd_table_create();
    if (!clone) return NULL;
    for (int fd = 0; fd < FD_TABLE_SIZE; fd++) {
        if (!source->entries[fd].vnode) continue;
        clone->entries[fd] = source->entries[fd];
        clone->entries[fd].vnode->refcount++;
        fd_notify_dup(clone->entries[fd].vnode);
    }
    return clone;
}

void fd_table_destroy(struct fd_table* table) {
    if (!table) {
        return;
    }
    for (int fd = 0; fd < FD_TABLE_SIZE; fd++) {
        fd_put(table, fd);
    }
    bool heap_allocated = table->heap_allocated;
    memset(table, 0, sizeof(*table));
    if (heap_allocated) {
        kfree(table);
        return;
    }
    for (size_t i = 0; i < FD_TABLE_POOL_SIZE; i++) {
        if (&g_fd_tables[i] == table) {
            g_fd_table_used[i] = false;
            return;
        }
    }
}

int fd_alloc(struct fd_table* table, struct vnode* vnode, int flags) {
    if (!table || !vnode) {
        return -EINVAL;
    }
    for (int fd = 0; fd < FD_TABLE_SIZE; fd++) {
        if (!table->entries[fd].vnode) {
            table->entries[fd].vnode = vnode;
            table->entries[fd].flags = flags;
            table->entries[fd].offset = 0;
            vnode->refcount++;
            return fd;
        }
    }
    return -EMFILE;
}

struct fd_entry* fd_get(struct fd_table* table, int fd) {
    if (!table || fd < 0 || fd >= FD_TABLE_SIZE ||
        !table->entries[fd].vnode) {
        return NULL;
    }
    return &table->entries[fd];
}

void fd_put(struct fd_table* table, int fd) {
    struct fd_entry* entry = fd_get(table, fd);
    if (!entry) {
        return;
    }
    if (entry->vnode->refcount) {
        entry->vnode->refcount--;
    }
    struct vnode* vnode = entry->vnode;
    memset(entry, 0, sizeof(*entry));
    fd_notify_release(vnode);
}

int fd_dup(struct fd_table* table, int oldfd, int newfd) {
    struct fd_entry* old = fd_get(table, oldfd);
    if (!old || newfd < 0 || newfd >= FD_TABLE_SIZE) {
        return -EBADF;
    }
    if (oldfd == newfd) {
        return newfd;
    }
    fd_put(table, newfd);
    table->entries[newfd] = *old;
    table->entries[newfd].vnode->refcount++;
    fd_notify_dup(table->entries[newfd].vnode);
    return newfd;
}
