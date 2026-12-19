/* dlopen/dlsym/dlclose wrappers over SYS_DLOPEN/DLSYM/DLCLOSE. */
#include <tach.h>

extern long __syscall6(int call, long a, long b, long c, long d, long e, long f);

void* dlopen(const char* name, int flags) {
    long h = __syscall6(SYS_DLOPEN, (long)name, (long)flags, 0, 0, 0, 0);
    return h < 0 ? 0 : (void*)h;
}
void* dlsym(void* handle, const char* symbol) {
    long a = __syscall6(SYS_DLSYM, (long)handle, (long)symbol, 0, 0, 0, 0);
    return a < 0 ? 0 : (void*)a;
}
int dlclose(void* handle) {
    return (int)__syscall6(SYS_DLCLOSE, (long)handle, 0, 0, 0, 0, 0);
}
