#include "rp2atu/args.h"

int ru_args_split(char *line, char **argv, int max)
{
    int n = 0;
    char *p = line;
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        argv[n++] = p;
        while (*p && *p != ' ' && *p != '\t')
            p++;
        if (*p)
            *p++ = '\0';
    }
    return n;
}

bool ru_args_u32(const char *s, uint32_t *out)
{
    uint64_t v = 0;
    unsigned base = 10;
    bool digits = false;

    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    }
    for (;; s++) {
        unsigned d;
        char c = *s;
        if (c >= '0' && c <= '9')
            d = (unsigned)(c - '0');
        else if (base == 16 && c >= 'a' && c <= 'f')
            d = (unsigned)(c - 'a') + 10u;
        else if (base == 16 && c >= 'A' && c <= 'F')
            d = (unsigned)(c - 'A') + 10u;
        else
            break;
        v = v * base + d;
        if (v > 0xFFFFFFFFull)
            return false;
        digits = true;
    }
    if (!digits)
        return false;
    if (*s == 'k' || *s == 'K') {
        v <<= 10;
        s++;
    } else if (*s == 'm' || *s == 'M') {
        v <<= 20;
        s++;
    }
    if (*s != '\0' || v > 0xFFFFFFFFull)
        return false;
    *out = (uint32_t)v;
    return true;
}
