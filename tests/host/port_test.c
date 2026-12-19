/*
 * tests/host/port_test.c
 * Host test for kernel message ports: queueing, payload integrity, the name
 * registry and teardown.
 */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/port.h>
#include <kernel/ipc.h>
#include <fs/vfs.h>
#include <proc/process.h>
#include <mm/kheap.h>
#include <mm/pmm.h>

void* pmm_alloc_pages(size_t count) { (void)count; return NULL; }
void pmm_free_pages(void* pages, size_t count) { (void)pages; (void)count; }

static uint8_t g_arena[256 * 1024] __attribute__((aligned(16)));

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)

int main(void) {
    kheap_init(g_arena, sizeof(g_arena));
    vfs_init();
    process_init();
    struct process* process = process_create("port-test");
    CHECK(process != NULL);
    process_set_current(process);

    port_handle_t port = port_create(2);
    CHECK(port != (port_handle_t)-1);

    ipc_msg_t sent;
    memset(&sent, 0, sizeof(sent));
    sent.header.msg_type = 42;
    sent.header.data_size = 5;
    memcpy(sent.data, "hello", 5);
    CHECK(port_send(port, &sent) == 0);
    CHECK(port_send(port, &sent) == 0);
    CHECK(port_send(port, &sent) == -EAGAIN); /* bounded queue */

    ipc_msg_t received;
    memset(&received, 0, sizeof(received));
    CHECK(port_recv(port, &received, 0) == 0);
    CHECK(received.header.msg_type == 42);
    CHECK(received.header.data_size == 5);
    CHECK(memcmp(received.data, "hello", 5) == 0);
    CHECK(port_recv(port, &received, 0) == 0);
    CHECK(port_recv(port, &received, 0) == -EAGAIN);

    CHECK(port_register_name("com.tach.test", port) == 0);
    CHECK(port_lookup_name("com.tach.test") == port);
    CHECK(port_lookup_name("com.tach.missing") == (port_handle_t)-1);
    CHECK(port_register_name("com.tach.test", port) == 0);

    port_destroy(port);
    CHECK(port_lookup_name("com.tach.test") == (port_handle_t)-1);
    CHECK(port_send(port, &sent) == -EINVAL);
    return 0;
}
