#include <tach.h>
#include <tachc.h>
#include "tachservice.h"

/* tachd: launchd-like supervisor.
 * - services declared in /etc/services.conf
 * - on-demand activation through ports
 * - dependencies (after=)
 * - automatic restart with exponential backoff
 * - control protocol used by `svc list/start/stop/status`
 */

#define MAX_SERVICES 8
#define MAX_ARGS 4
#define MAX_DEPS 2

#define SERVICE_STOPPED 0
#define SERVICE_RUNNING 1
#define SERVICE_BACKOFF 2

struct service {
    char name[TACH_SERVICE_NAME_MAX];
    char program[TACH_SERVICE_NAME_MAX];
    char args[MAX_ARGS][32];
    int argc;
    char after[MAX_DEPS][TACH_SERVICE_NAME_MAX];
    int after_count;
    int state;
    int pid;
    int desired;
    int restarts;
    int backoff_until;
};

static struct service g_services[MAX_SERVICES];
static int g_service_count;
static int g_tick;

static struct service* find_service(const char* name) {
    for (int i = 0; i < g_service_count; i++)
        if (strcmp(g_services[i].name, name) == 0) return &g_services[i];
    return NULL;
}

static void parse_line(char* line) {
    while (*line == ' ' || *line == '\t') line++;
    if (!*line || *line == '#') return;
    if (g_service_count >= MAX_SERVICES) return;
    struct service* service = &g_services[g_service_count];
    memset(service, 0, sizeof(*service));
    service->pid = -1;

    char* tokens[8];
    int count = 0;
    char* cursor = line;
    while (*cursor && count < 8) {
        while (*cursor == ' ' || *cursor == '\t') cursor++;
        if (!*cursor) break;
        tokens[count++] = cursor;
        while (*cursor && *cursor != ' ' && *cursor != '\t' &&
               *cursor != '\n' && *cursor != '\r') cursor++;
        if (*cursor) *cursor++ = '\0';
    }
    if (count < 2) return;
    strncpy(service->name, tokens[0], sizeof(service->name) - 1);
    strncpy(service->program, tokens[1], sizeof(service->program) - 1);
    for (int i = 2; i < count; i++) {
        if (strncmp(tokens[i], "after=", 6) == 0) {
            char* dependency = tokens[i] + 6;
            while (*dependency && service->after_count < MAX_DEPS) {
                char* comma = strchr(dependency, ',');
                size_t length = comma ? (size_t)(comma - dependency)
                                      : strlen(dependency);
                if (length >= TACH_SERVICE_NAME_MAX) length = TACH_SERVICE_NAME_MAX - 1;
                memcpy(service->after[service->after_count], dependency, length);
                service->after[service->after_count][length] = '\0';
                service->after_count++;
                if (!comma) break;
                dependency = comma + 1;
            }
        } else if (service->argc < MAX_ARGS) {
            strncpy(service->args[service->argc], tokens[i],
                    sizeof(service->args[0]) - 1);
            service->argc++;
        }
    }
    g_service_count++;
}

static int read_config(void) {
    int fd = open("/etc/services.conf", O_RDONLY);
    if (fd < 0) {
        puts_fd(2, "tachd: no /etc/services.conf\n");
        return -1;
    }
    static char text[2048];
    ssize_t count = read(fd, text, sizeof(text) - 1);
    (void)close(fd);
    if (count <= 0) return -1;
    text[count] = '\0';
    char* line = text;
    while (*line) {
        char* end = line;
        while (*end && *end != '\n') end++;
        int more = *end == '\n';
        *end = '\0';
        parse_line(line);
        if (!more) break;
        line = end + 1;
    }
    return 0;
}

static int start_service(struct service* service, int depth) {
    if (!service || depth > 4) return -1;
    if (service->state == SERVICE_RUNNING) return 0;
    for (int i = 0; i < service->after_count; i++) {
        struct service* dependency = find_service(service->after[i]);
        if (dependency && dependency->state != SERVICE_RUNNING) {
            if (start_service(dependency, depth + 1) < 0) return -1;
        }
    }
    pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0) {
        char* arguments[1 + MAX_ARGS + 1];
        int argument = 0;
        arguments[argument++] = service->program;
        for (int i = 0; i < service->argc; i++)
            arguments[argument++] = service->args[i];
        arguments[argument] = (char*)0;
        execve(service->program, arguments, (char* const*)0);
        _exit(127);
    }
    service->pid = (int)child;
    service->state = SERVICE_RUNNING;
    service->desired = 1;
    return 0;
}

static void stop_service(struct service* service) {
    if (!service) return;
    service->desired = 0;
    if (service->pid > 0) (void)kill((pid_t)service->pid, SIGTERM);
    service->pid = -1;
    service->state = SERVICE_STOPPED;
}

static void reap_children(void) {
    int status = 0;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (int i = 0; i < g_service_count; i++) {
            struct service* service = &g_services[i];
            if (service->pid != (int)pid) continue;
            service->pid = -1;
            if (!service->desired) {
                service->state = SERVICE_STOPPED;
                continue;
            }
            int shift = service->restarts > 5 ? 5 : service->restarts;
            /* First restart is immediate; later ones back off (100 ms units,
             * capped at 3.2 s). */
            int delay = service->restarts == 0 ? 0 : (1 << shift);
            service->restarts++;
            service->backoff_until = g_tick + delay;
            service->state = SERVICE_BACKOFF;
        }
    }
}

static void run_backoff(void) {
    for (int i = 0; i < g_service_count; i++) {
        struct service* service = &g_services[i];
        if (service->state != SERVICE_BACKOFF) continue;
        if (g_tick < service->backoff_until) continue;
        service->state = SERVICE_STOPPED;
        if (service->desired) (void)start_service(service, 0);
    }
}

static const char* state_name(int state) {
    if (state == SERVICE_RUNNING) return "running";
    if (state == SERVICE_BACKOFF) return "backoff";
    return "stopped";
}

static void send_reply(int reply_port, int type, int result, int value,
                       const char* text) {
    static ipc_msg_t reply;
    memset(&reply, 0, sizeof(reply));
    reply.header.msg_type = (unsigned int)type;
    reply.header.data_size = sizeof(struct tach_service_reply);
    struct tach_service_reply payload;
    memset(&payload, 0, sizeof(payload));
    payload.result = result;
    payload.value = value;
    if (text) {
        strncpy(payload.text, text, sizeof(payload.text) - 1);
    }
    memcpy(reply.data, &payload, sizeof(payload));
    (void)port_send(reply_port, &reply);
}

static void handle_activation(const ipc_msg_t* message) {
    if (message->header.data_size < sizeof(struct tach_service_activation))
        return;
    struct tach_service_activation request;
    memcpy(&request, message->data, sizeof(request));
    request.name[TACH_SERVICE_NAME_MAX - 1] = '\0';
    struct service* service = find_service(request.name);
    int result = service ? start_service(service, 0) : -1;
    send_reply(request.reply_port, TACH_MSG_ACTIVATE_REPLY, result,
               service ? service->pid : -1,
               service ? "activated" : "unknown service");
}

static void handle_control(const ipc_msg_t* message) {
    if (message->header.data_size < sizeof(struct tach_service_control))
        return;
    struct tach_service_control request;
    memcpy(&request, message->data, sizeof(request));
    request.name[TACH_SERVICE_NAME_MAX - 1] = '\0';
    char text[512];
    int result = 0;
    int value = 0;

    if (request.action == TACH_CONTROL_LIST) {
        size_t position = 0;
        text[0] = '\0';
        for (int i = 0; i < g_service_count; i++) {
            struct service* service = &g_services[i];
            int written = snprintf(text + position, sizeof(text) - position,
                "%-20s %-8s pid %-4d restarts %d\n", service->name,
                state_name(service->state), service->pid, service->restarts);
            if (written <= 0) break;
            position += (size_t)written;
            if (position >= sizeof(text)) break;
        }
        if (!g_service_count) strcpy(text, "(no services)\n");
    } else {
        struct service* service = find_service(request.name);
        if (!service) {
            result = -1;
            snprintf(text, sizeof(text), "unknown service: %s\n", request.name);
        } else if (request.action == TACH_CONTROL_START) {
            result = start_service(service, 0);
            snprintf(text, sizeof(text), "%s: %s (pid %d)\n", service->name,
                     state_name(service->state), service->pid);
        } else if (request.action == TACH_CONTROL_STOP) {
            stop_service(service);
            snprintf(text, sizeof(text), "%s: stopped\n", service->name);
        } else if (request.action == TACH_CONTROL_STATUS) {
            value = service->pid;
            snprintf(text, sizeof(text),
                     "%s: %s pid %d restarts %d tick %d\n",
                     service->name, state_name(service->state), service->pid,
                     service->restarts, g_tick);
        } else {
            result = -1;
            strcpy(text, "unknown action\n");
        }
    }
    send_reply(request.reply_port, TACH_MSG_CONTROL_REPLY, result, value, text);
}

int main(void) {
    int port = port_create(32);
    if (port < 0) {
        puts_fd(2, "tachd: cannot create port\n");
        return 1;
    }
    if (port_register("com.tach.launchd", port) < 0) {
        puts_fd(2, "tachd: cannot register launchd port\n");
        return 1;
    }
    (void)read_config();
    for (int i = 0; i < g_service_count; i++)
        (void)port_register(g_services[i].name, port);
    puts_fd(1, "tachd: ready\n");

    static ipc_msg_t message;
    for (;;) {
        /* Reap and restart before serving the next request so `svc list` and
         * `svc status` observe the result of a service exit. */
        reap_children();
        run_backoff();
        if (port_recv(port, &message, 100) == 0) {
            if (message.header.msg_type == TACH_MSG_ACTIVATE)
                handle_activation(&message);
            else if (message.header.msg_type == TACH_MSG_CONTROL)
                handle_control(&message);
        }
        g_tick++;
    }
}
