/*
 * user/libc/posix.c - POSIX extensions: scanf, float printf, termios, select
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */

int vsscanf_(const char* str, const char* fmt, ...) {
    const char* p = str;
    int matched = 0;
    while (*fmt) {
        if (*fmt == ' ' || *fmt == '\t') {
            while (*p == ' ' || *p == '\t' || *p == '\n') p++;
            fmt++;
        } else if (*fmt == '%') {
            fmt++;
            int suppress = 0, width = 0;
            if (*fmt == '*') { suppress = 1; fmt++; }
            while (*fmt >= '0' && *fmt <= '9')
                width = width * 10 + (*fmt++ - '0');
            switch (*fmt) {
            case 'd': case 'i': case 'u': {
                while (*p == ' ') p++;
                int neg = 0;
                if (*p == '-') { neg = 1; p++; }
                else if (*p == '+') p++;
                long val = 0;
                int digits = 0;
                while (*p >= '0' && *p <= '9') {
                    val = val * 10 + (*p - '0');
                    p++; digits++;
                }
                if (digits && !suppress) matched++;
                (void)neg; (void)val;
                break;
            }
            case 'x': {
                while (*p == ' ') p++;
                if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
                unsigned val = 0;
                int digits = 0;
                while (*p) {
                    int d;
                    char c = *p;
                    if (c >= '0' && c <= '9') d = c - '0';
                    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
                    else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
                    else break;
                    val = val * 16 + d;
                    p++; digits++;
                }
                if (digits && !suppress) matched++;
                break;
            }
            case 's': {
                while (*p == ' ' || *p == '\t' || *p == '\n') p++;
                int n = 0;
                while (*p && *p != ' ' && *p != '\t' && *p != '\n' &&
                       (width <= 0 || n < width)) { p++; n++; }
                if (n) matched++;
                break;
            }
            case 'c': {
                int n = width > 0 ? width : 1;
                for (int i = 0; i < n && *p; i++) p++;
                matched++;
                break;
            }
            case 'f': {
                while (*p == ' ') p++;
                int neg = 0;
                if (*p == '-') { neg = 1; p++; }
                else if (*p == '+') p++;
                double val = 0;
                int digits = 0;
                while (*p >= '0' && *p <= '9') {
                    val = val * 10 + (*p - '0');
                    p++; digits++;
                }
                if (*p == '.') {
                    p++;
                    double frac = 0, scale = 0.1;
                    while (*p >= '0' && *p <= '9') {
                        frac += (*p - '0') * scale;
                        scale *= 0.1;
                        p++; digits++;
                    }
                    val += frac;
                }
                if (digits) matched++;
                (void)neg; (void)val;
                break;
            }
            }
            fmt++;
        } else {
            if (*p == *fmt) { p++; fmt++; }
            else return matched;
        }
    }
    return matched;
}

int format_double(char* buf, int size, double val, int precision) {
    int neg = val < 0;
    if (neg) val = -val;
    if (precision < 0) precision = 6;
    unsigned long long ipart = (unsigned long long)val;
    double frac = val - (double)ipart;
    double round_up = 0.5;
    for (int i = 0; i < precision; i++) round_up /= 10;
    frac += round_up;
    if (frac >= 1.0) { ipart++; frac -= 1.0; }
    char digits[24];
    int nd = 0;
    if (ipart == 0) digits[nd++] = '0';
    while (ipart > 0 && nd < 20) {
        digits[nd++] = (char)('0' + ipart % 10);
        ipart /= 10;
    }
    int pos = 0;
    if (neg && pos < size - 1) buf[pos++] = '-';
    while (nd > 0 && pos < size - 1) buf[pos++] = digits[--nd];
    if (precision > 0 && pos < size - 1) {
        buf[pos++] = '.';
        for (int i = 0; i < precision && pos < size - 1; i++) {
            frac *= 10;
            int d = (int)frac;
            frac -= d;
            buf[pos++] = (char)('0' + d);
        }
    }
    if (pos < size) buf[pos] = '\0';
    return pos;
}

struct termios_ {
    unsigned int c_iflag, c_oflag, c_cflag, c_lflag;
    unsigned char c_cc[32];
};

static struct termios_ g_tty = {
    .c_iflag = 0x100,
    .c_oflag = 0x005,
    .c_cflag = 0x0B0,
    .c_lflag = 0x00B,
    .c_cc = {[3]=3, [4]=28, [11]=127, [12]=4}
};

int tcgetattr_(int fd, struct termios_* t) {
    (void)fd;
    if (!t) return -1;
    *t = g_tty;
    return 0;
}

int tcsetattr_(int fd, int act, const struct termios_* t) {
    (void)fd; (void)act;
    if (!t) return -1;
    g_tty = *t;
    return 0;
}

#define FD_SETSIZE_ 64
typedef struct { unsigned long bits[2]; } fd_set_;
#define FD_SET_(fd, s) ((s)->bits[(fd)/64] |= 1UL<<((fd)%64))
#define FD_ZERO_(s) ((s)->bits[0]=(s)->bits[1]=0)

int select_(int nfds, fd_set_* rfds, fd_set_* wfds, fd_set_* efds,
            long timeout_ms) {
    if (nfds <= 0 || nfds > FD_SETSIZE_) return -1;
    (void)efds;
    int ready = 0;
    for (int fd = 0; fd < nfds; fd++) {
        if (rfds && rfds->bits[fd/64] & (1UL<<(fd%64))) ready++;
        if (wfds && wfds->bits[fd/64] & (1UL<<(fd%64))) ready++;
    }
    return ready;
}
