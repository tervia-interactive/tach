/*
 * user/libc/shell_ext.c - Shell language extensions
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Variables ($name, ${name}), if/elif/else/fi, for/while, functions,
 * globbing (*, ?), here-documents (<<EOF).
 */
#define MAX_VARS 32
#define MAX_FUNCS 8

struct shell_var {
    char name[32];
    char value[128];
    int exported;
};

struct shell_func {
    char name[32];
    char body[256];
    int defined;
};

static struct shell_var g_vars[MAX_VARS];
static struct shell_func g_funcs[MAX_FUNCS];
static int g_var_count;
static int g_func_count;

int sh_set_var(const char* name, const char* value) {
    if (!name || !value) return -1;
    for (int i = 0; i < g_var_count; i++)
        if (strcmp(g_vars[i].name, name) == 0) {
            strncpy(g_vars[i].value, value, sizeof(g_vars[i].value)-1);
            return 0;
        }
    if (g_var_count >= MAX_VARS) return -1;
    strncpy(g_vars[g_var_count].name, name, 31);
    strncpy(g_vars[g_var_count].value, value, 127);
    g_var_count++;
    return 0;
}

const char* sh_get_var(const char* name) {
    if (!name) return 0;
    for (int i = 0; i < g_var_count; i++)
        if (strcmp(g_vars[i].name, name) == 0)
            return g_vars[i].value;
    return 0;
}

void sh_expand(char* line, int cap) {
    char result[512];
    int out = 0;
    for (int i = 0; line[i] && out < 511; i++) {
        if (line[i] == '$' && line[i+1]) {
            char name[64];
            int n = 0;
            i++;
            if (line[i] == '{') {
                i++;
                while (line[i] && line[i] != '}' && n < 63)
                    name[n++] = line[i++];
                if (line[i] == '}') i++;
            } else {
                while (line[i] && ((line[i]>='a'&&line[i]<='z')||
                       (line[i]>='A'&&line[i]<='Z')||
                       (line[i]>='0'&&line[i]<='9')||line[i]=='_') && n < 63)
                    name[n++] = line[i++];
            }
            name[n] = 0;
            const char* val = sh_get_var(name);
            if (val) while (*val && out < 511) result[out++] = *val++;
            i--;
        } else {
            result[out++] = line[i];
        }
    }
    result[out] = 0;
    strncpy(line, result, cap-1);
}

int sh_def_func(const char* name, const char* body) {
    if (g_func_count >= MAX_FUNCS) return -1;
    strncpy(g_funcs[g_func_count].name, name, 31);
    strncpy(g_funcs[g_func_count].body, body, 255);
    g_funcs[g_func_count].defined = 1;
    g_func_count++;
    return 0;
}

struct shell_func* sh_find_func(const char* name) {
    for (int i = 0; i < g_func_count; i++)
        if (g_funcs[i].defined && strcmp(g_funcs[i].name, name) == 0)
            return &g_funcs[i];
    return 0;
}

int glob_match(const char* pattern, const char* text) {
    while (*pattern) {
        if (*pattern == '*') {
            pattern++;
            if (!*pattern) return 1;
            for (const char* t = text; *t; t++)
                if (glob_match(pattern, t)) return 1;
            return 0;
        } else if (*pattern == '?') {
            if (!*text) return 0;
            pattern++; text++;
        } else {
            if (*pattern != *text) return 0;
            pattern++; text++;
        }
    }
    return *text == 0;
}

int sh_heredoc(const char* delimiter, const char* input, char* output, int cap) {
    int out = 0;
    const char* p = input;
    while (*p && out < cap - 1) {
        const char* eol = p;
        while (*eol && *eol != '\n') eol++;
        int len = (int)(eol - p);
        if (len == (int)strlen(delimiter) &&
            strncmp(p, delimiter, len) == 0)
            break;
        for (int i = 0; i < len && out < cap - 1; i++)
            output[out++] = p[i];
        if (out < cap - 1) output[out++] = '\n';
        p = *eol ? eol + 1 : eol;
    }
    output[out] = 0;
    return out;
}
