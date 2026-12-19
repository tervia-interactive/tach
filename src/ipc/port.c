/* tach - Port Implementation
 *
 * Lightweight XPC-style message ports: a bounded FIFO of ipc_msg_t per port,
 * a blocking receive path and a global name registry used by the bootstrap
 * server. Handles are global table indices (a full rights system is future
 * work), so a lookup returns a handle that can both send and receive; the
 * kernel trusts userland to cooperate for now.
 */
#include <kernel/types.h>
#include <kernel/port.h>
#include <kernel/ipc.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/spinlock.h>
#include <mm/kheap.h>
#include <proc/process.h>
#include <proc/scheduler.h>
#include <hal/time.h>

#define PORT_MAX_PORTS 256
#define PORT_MAX_NAMES 64
#define PORT_NAME_MAX 64
#define PORT_DEFAULT_MESSAGES 16

struct port_message {
    ipc_msg_t message;
    struct port_message* next;
};

static port_t ports[PORT_MAX_PORTS];
static spinlock_t port_lock = SPINLOCK_INIT;
static uint32_t next_port_id = 1;

struct port_name {
    bool used;
    char name[PORT_NAME_MAX];
    port_handle_t port;
};
static struct port_name port_names[PORT_MAX_NAMES];

#define PORT_HANDLE_INVALID ((port_handle_t)-1)

static bool port_valid(port_handle_t port) {
    return port < PORT_MAX_PORTS && ports[port].id != 0;
}

port_handle_t port_create(uint32_t max_messages) {
    spinlock_lock(&port_lock);
    for (uint32_t i = 0; i < PORT_MAX_PORTS; i++) {
        if (ports[i].id != 0) continue;
        memset(&ports[i], 0, sizeof(ports[i]));
        ports[i].id = next_port_id++;
        if (next_port_id == 0) next_port_id = 1;
        ports[i].rights = PORT_RIGHT_SEND | PORT_RIGHT_RECV;
        ports[i].max_messages = max_messages ? max_messages :
                                PORT_DEFAULT_MESSAGES;
        spinlock_unlock(&port_lock);
        return i;
    }
    spinlock_unlock(&port_lock);
    return PORT_HANDLE_INVALID;
}

void port_destroy(port_handle_t port) {
    if (port >= PORT_MAX_PORTS) return;
    spinlock_lock(&port_lock);
    struct port_message* message = (struct port_message*)ports[port].queue_head;
    while (message) {
        struct port_message* next = message->next;
        kfree(message);
        message = next;
    }
    for (uint32_t i = 0; i < PORT_MAX_NAMES; i++) {
        if (port_names[i].used && port_names[i].port == port) {
            port_names[i].used = false;
            port_names[i].name[0] = '\0';
        }
    }
    struct process* waiter = (struct process*)ports[port].waiters;
    while (waiter) {
        struct process* next = waiter->wait_next;
        waiter->wait_next = NULL;
        waiter->block_reason = NULL;
        scheduler_wake(waiter);
        waiter = next;
    }
    memset(&ports[port], 0, sizeof(ports[port]));
    spinlock_unlock(&port_lock);
}

int port_send(port_handle_t port, const ipc_msg_t* msg) {
    if (port >= PORT_MAX_PORTS || !msg) return -EINVAL;
    struct port_message* node = kmalloc(sizeof(*node));
    if (!node) return -ENOMEM;
    node->message = *msg;
    node->next = NULL;

    spinlock_lock(&port_lock);
    if (!port_valid(port)) {
        spinlock_unlock(&port_lock);
        kfree(node);
        return -EINVAL;
    }
    if (!(ports[port].rights & PORT_RIGHT_SEND)) {
        spinlock_unlock(&port_lock);
        kfree(node);
        return -EPERM;
    }
    if (ports[port].msg_count >= ports[port].max_messages) {
        spinlock_unlock(&port_lock);
        kfree(node);
        return -EAGAIN;
    }
    if (ports[port].queue_tail) {
        ((struct port_message*)ports[port].queue_tail)->next = node;
    } else {
        ports[port].queue_head = node;
    }
    ports[port].queue_tail = node;
    ports[port].msg_count++;

    struct process* waiter = (struct process*)ports[port].waiters;
    if (waiter) {
        ports[port].waiters = waiter->wait_next;
        waiter->wait_next = NULL;
        scheduler_wake(waiter);
    }
    spinlock_unlock(&port_lock);
    return 0;
}

static void port_wait_remove_locked(port_t* port, struct process* process) {
    struct process** link = (struct process**)&port->waiters;
    while (*link && *link != process) link = &(*link)->wait_next;
    if (*link) *link = process->wait_next;
    process->wait_next = NULL;
}

int port_recv(port_handle_t port, ipc_msg_t* msg, uint32_t timeout_ms) {
    if (port >= PORT_MAX_PORTS || !msg) return -EINVAL;
    uint64_t start = hal_timer_get_ticks();
    for (;;) {
        spinlock_lock(&port_lock);
        if (!port_valid(port)) {
            spinlock_unlock(&port_lock);
            return -EINVAL;
        }
        if (!(ports[port].rights & PORT_RIGHT_RECV)) {
            spinlock_unlock(&port_lock);
            return -EPERM;
        }
        struct port_message* node =
            (struct port_message*)ports[port].queue_head;
        if (node) {
            ports[port].queue_head = node->next;
            if (!ports[port].queue_head) ports[port].queue_tail = NULL;
            ports[port].msg_count--;
            spinlock_unlock(&port_lock);
            *msg = node->message;
            kfree(node);
            return 0;
        }
        if (timeout_ms == 0) {
            spinlock_unlock(&port_lock);
            return -EAGAIN;
        }

        struct process* current = process_get_current();
        if (!current) {
            spinlock_unlock(&port_lock);
            return -EINVAL;
        }
        if (timeout_ms == UINT32_MAX) {
            /* Infinite: sleep on the port's waiter list. */
            current->wait_next = (struct process*)ports[port].waiters;
            ports[port].waiters = current;
            current->block_reason = &ports[port];
            current->state = PROCESS_STATE_BLOCKED;
            spinlock_unlock(&port_lock);
            scheduler_yield();
            /* Spurious wake (signal): drop ourselves if still queued. */
            spinlock_lock(&port_lock);
            if (port_valid(port)) port_wait_remove_locked(&ports[port], current);
            spinlock_unlock(&port_lock);
            continue;
        }
        spinlock_unlock(&port_lock);

        uint64_t elapsed = hal_timer_get_ticks() - start;
        uint64_t timeout_ticks = ((uint64_t)timeout_ms + 9u) / 10u;
        if (elapsed >= timeout_ticks) return -ETIMEOUT;
        uint64_t remaining = (timeout_ticks - elapsed) * 10u;
        hal_timer_sleep(remaining < 10u ? remaining : 10u);
    }
}

int port_register_name(const char* name, port_handle_t port) {
    if (!name || !*name || port >= PORT_MAX_PORTS) return -EINVAL;
    size_t length = strlen(name);
    if (length >= PORT_NAME_MAX) return -ENAMETOOLONG;
    spinlock_lock(&port_lock);
    if (!port_valid(port)) {
        spinlock_unlock(&port_lock);
        return -EINVAL;
    }
    int free_slot = -1;
    for (uint32_t i = 0; i < PORT_MAX_NAMES; i++) {
        if (!port_names[i].used) {
            if (free_slot < 0) free_slot = (int)i;
            continue;
        }
        if (strcmp(port_names[i].name, name) != 0) continue;
        port_names[i].port = port;
        spinlock_unlock(&port_lock);
        return 0;
    }
    if (free_slot < 0) {
        spinlock_unlock(&port_lock);
        return -ENOSPC;
    }
    port_names[free_slot].used = true;
    memcpy(port_names[free_slot].name, name, length + 1);
    port_names[free_slot].port = port;
    spinlock_unlock(&port_lock);
    return 0;
}

port_handle_t port_lookup_name(const char* name) {
    if (!name) return PORT_HANDLE_INVALID;
    spinlock_lock(&port_lock);
    port_handle_t result = PORT_HANDLE_INVALID;
    for (uint32_t i = 0; i < PORT_MAX_NAMES; i++) {
        if (!port_names[i].used) continue;
        if (strcmp(port_names[i].name, name) != 0) continue;
        if (port_valid(port_names[i].port)) result = port_names[i].port;
        break;
    }
    spinlock_unlock(&port_lock);
    return result;
}

int port_clone_rights(port_handle_t src, port_handle_t dst, uint32_t rights) {
    (void)src;
    (void)dst;
    (void)rights;
    return -ENOSYS;
}
