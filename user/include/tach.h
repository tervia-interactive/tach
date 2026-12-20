#ifndef TACH_USER_H
#define TACH_USER_H

typedef __SIZE_TYPE__ size_t;
typedef __PTRDIFF_TYPE__ ssize_t;
typedef int pid_t;
typedef unsigned int uid_t;
typedef long off_t;

#define SYS_EXIT 1
#define SYS_FORK 2
#define SYS_READ 3
#define SYS_WRITE 4
#define SYS_OPEN 5
#define SYS_CLOSE 6
#define SYS_WAITPID 7
#define SYS_UNLINK 10
#define SYS_MOUNT 21
#define SYS_UMOUNT 22
#define SYS_SYNC 36
#define SYS_RENAME 38
#define SYS_MKDIR 39
#define SYS_RMDIR 40
#define SYS_EXECVE 11
#define SYS_CHDIR 12
#define SYS_BRK 17
#define SYS_LSEEK 19
#define SYS_GETPID 20
#define SYS_GETUID 24
#define SYS_SETUID 23
#define SYS_SIGACTION 27
#define SYS_KILL 37
#define SYS_DUP 41
#define SYS_PIPE 42
#define SYS_DUP2 63
#define SYS_GETPPID 64
#define SYS_STAT 106
#define SYS_FSTAT 108
#define SYS_GETDENTS 141
#define SYS_GETCWD 183
#define SYS_MMAP 90
#define SYS_MUNMAP 91
#define SYS_KQUEUE 200
#define SYS_KEVENT 201
#define SYS_KQUEUE_CLOSE 202
#define SYS_PORT_CREATE 210
#define SYS_PORT_DESTROY 211
#define SYS_PORT_SEND 212
#define SYS_PORT_RECV 213
#define SYS_PORT_REGISTER 214
#define SYS_PORT_LOOKUP 215
#define SYS_SOCKET 220
#define SYS_BIND 221
#define SYS_CONNECT 222
#define SYS_SEND 223
#define SYS_RECV 224
#define SYS_SETPRIORITY 225
#define SYS_GETPRIORITY 226
#define SYS_DLOPEN  230
#define SYS_DLSYM   231
#define SYS_DLCLOSE 232

/* Network socket ABI (include/net/net.h). */
#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define IPPROTO_ICMP 1
#define IPPROTO_TCP 6
#define IPPROTO_UDP 17

struct net_sockaddr {
    unsigned short family;
    unsigned short port;
    unsigned int address;
};

int socket(int type, int protocol);
int bind(int fd, const struct net_sockaddr* address);
int connect(int fd, const struct net_sockaddr* address);
int send(int fd, const void* data, size_t length);
int recv(int fd, void* data, size_t length);
/* nice value: -20 (highest priority) .. 19 (lowest); pid 0 = caller. */
int setpriority(int pid, int nice_value);
int getpriority(int pid);

/* Kernel message port ABI (include/kernel/ipc.h). */
#define IPC_MSG_SIZE_MAX 4096

typedef struct ipc_msg_header {
    unsigned int sender_pid;
    unsigned int msg_type;
    unsigned int data_size;
    unsigned long long timestamp;
} ipc_msg_header_t;

#define IPC_MSG_DATA_MAX (IPC_MSG_SIZE_MAX - sizeof(ipc_msg_header_t))

typedef struct ipc_msg {
    ipc_msg_header_t header;
    unsigned char data[IPC_MSG_DATA_MAX];
} ipc_msg_t;

#define PORT_TIMEOUT_INFINITE ((unsigned int)-1)

int port_create(unsigned int max_messages);
int port_destroy(int port);
int port_send(int port, const ipc_msg_t* msg);
int port_recv(int port, ipc_msg_t* msg, unsigned int timeout_ms);
int port_register(const char* name, int port);
int port_lookup(const char* name);

/* kqueue ABI: identical layout to include/kernel/kqueue.h. `ident` is an fd
 * for read/write filters, milliseconds for timer filters and a signal number
 * for signal filters. */
#define EVFILT_READ 1
#define EVFILT_WRITE 2
#define EVFILT_TIMER 3
#define EVFILT_SIGNAL 4
#define EVFILT_PROC 5

#define EV_ADD 0x0001
#define EV_DELETE 0x0002
#define EV_ENABLE 0x0004
#define EV_DISABLE 0x0008
#define EV_ONESHOT 0x0010
#define EV_CLEAR 0x0020

typedef struct kevent {
    __UINTPTR_TYPE__ ident;
    __INT16_TYPE__ filter;
    __UINT16_TYPE__ flags;
    __UINT32_TYPE__ fflags;
    __INTPTR_TYPE__ data;
    void* udata;
} kevent_t;

int kqueue_create(void);
int kevent(int kq, const kevent_t* changelist, int nchanges,
           kevent_t* eventlist, int nevents, void* timeout);
void kqueue_close(int kq);

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

#define WNOHANG 1

/* Flags de open() (mesmos valores de fs/vfs.h). */
#define O_RDONLY 0x0000
#define O_WRONLY 0x0001
#define O_RDWR 0x0002
#define O_APPEND 0x0008
#define O_CREAT 0x0200
#define O_TRUNC 0x0400

#ifndef NULL
#define NULL ((void*)0)
#endif

/* Sinais (mesmos numeros de kernel/signal.h). */
#define SIGHUP 1
#define SIGINT 2
#define SIGQUIT 3
#define SIGKILL 9
#define SIGUSR1 10
#define SIGSEGV 11
#define SIGUSR2 12
#define SIGPIPE 13
#define SIGALRM 14
#define SIGTERM 15
#define SIGCHLD 17
#define SIGCONT 18
#define SIGSTOP 19

#define SIG_DFL ((void (*)(int))0)
#define SIG_IGN ((void (*)(int))1)

/* Layout identico a sigaction_t do kernel (sigset de 8 x 32 bits). */
typedef struct {
    unsigned int bits[8];
} sigset_t;

struct sigaction {
    void (*sa_handler)(int);
    sigset_t sa_mask;
    int sa_flags;
};

/* stat/fstat: layout identico a struct tach_stat do kernel (fs/stat.h),
 * 32 bytes em i686 e x86_64. */
struct stat {
    unsigned int st_ino;
    unsigned int st_mode;
    unsigned int st_nlink;
    unsigned int st_uid;
    unsigned int st_gid;
    unsigned int st_reserved;
    unsigned long long st_size;
};

#define S_IFMT 0170000u
#define S_IFLNK 0120000u
#define S_IFREG 0100000u
#define S_IFBLK 0060000u
#define S_IFDIR 0040000u
#define S_IFCHR 0020000u
#define S_IFIFO 0010000u
#define S_ISREG(mode) (((mode) & S_IFMT) == S_IFREG)
#define S_ISDIR(mode) (((mode) & S_IFMT) == S_IFDIR)
#define S_ISCHR(mode) (((mode) & S_IFMT) == S_IFCHR)
#define S_ISFIFO(mode) (((mode) & S_IFMT) == S_IFIFO)

/* getdents: registros de tamanho fixo (268 bytes), identicos a struct dirent
 * do kernel (fs/vfs.h). d_type usa os valores DT_* abaixo (= VNODE_*). */
struct dirent {
    unsigned int d_ino;
    unsigned int d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[256];
};

#define DT_REG 1
#define DT_DIR 2
#define DT_LNK 3
#define DT_CHR 4
#define DT_BLK 5
#define DT_FIFO 6

/* mmap: o kernel so atende mapeamentos anonimos (flags/fd/offset ignorados). */
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#define MAP_PRIVATE 0x02
#define MAP_ANONYMOUS 0x20
#define MAP_FAILED ((void*)-1)

ssize_t read(int fd, void* buffer, size_t count);
ssize_t write(int fd, const void* buffer, size_t count);
int open(const char* path, int flags);
int close(int fd);
int unlink(const char* path);
int mkdir(const char* path, int mode);
int rmdir(const char* path);
int rename(const char* old_path, const char* new_path);
int sync(void);
int mount(const char* source, const char* target, const char* fstype);
int umount(const char* target);
pid_t fork(void);
int execve(const char* path, char* const argv[], char* const envp[]);
pid_t waitpid(pid_t pid, int* status, int options);
pid_t getpid(void);
pid_t getppid(void);
uid_t getuid(void);
int setuid(uid_t uid);
int pipe(int fds[2]);
int dup(int fd);
int dup2(int old_fd, int new_fd);
int kill(pid_t pid, int sig);
int sigaction(int sig, const struct sigaction* action,
              struct sigaction* old_action);
void* mmap(void* address, size_t length, int protection, int flags,
           int fd, off_t offset);
int munmap(void* address, size_t length);
off_t lseek(int fd, off_t offset, int whence);
int stat(const char* path, struct stat* info);
int fstat(int fd, struct stat* info);
/* Le ate count/sizeof(struct dirent) registros; devolve bytes lidos, 0 no fim
 * do diretorio ou -errno. */
ssize_t getdents(int fd, struct dirent* entries, size_t count);
int chdir(const char* path);
/* Devolve `buffer` (ou NULL se size nao comportar o cwd). */
char* getcwd(char* buffer, size_t size);
void* brk(void* address);
void* malloc(size_t size);
void free(void* pointer);
void* calloc(size_t count, size_t size);
void* realloc(void* pointer, size_t size);
void _exit(int status) __attribute__((noreturn));
void* memcpy(void* destination, const void* source, size_t count);
void* memmove(void* destination, const void* source, size_t count);
void* memset(void* destination, int value, size_t count);
int memcmp(const void* left, const void* right, size_t count);
void* memchr(const void* source, int value, size_t count);
size_t strlen(const char* text);
size_t strnlen(const char* text, size_t limit);
int strcmp(const char* left, const char* right);
int strncmp(const char* left, const char* right, size_t count);
char* strcpy(char* destination, const char* source);
char* strncpy(char* destination, const char* source, size_t count);
char* strcat(char* destination, const char* source);
char* strchr(const char* text, int ch);
char* strrchr(const char* text, int ch);
char* strstr(const char* haystack, const char* needle);
char* strdup(const char* text);
int atoi(const char* text);
void puts_fd(int fd, const char* text);

/* ---- linker dinamico (SYS_DLOPEN/DLSYM/DLCLOSE, kernel loader_dyn.c) ---- */
#ifndef RTLD_LAZY
#define RTLD_LAZY 1
#endif
#ifndef RTLD_NOW
#define RTLD_NOW  2
#endif
void* dlopen(const char* name, int flags);
void* dlsym(void* handle, const char* symbol);
int dlclose(void* handle);

/* ---- autenticacao (/etc/passwd, libc/passwd.c) ---- */
int auth_login(const char* user, const char* password);
int auth_user_info(const char* user, long* uid, long* gid,
                   char* home, size_t home_capacity,
                   char* shell, size_t shell_capacity);

#endif
