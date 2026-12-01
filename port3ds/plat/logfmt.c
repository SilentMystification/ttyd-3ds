/* Deferred log formatting: see logfmt.h. Only plain conversions are replayed, one snprintf per conversion. */
#include "logfmt.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define SPEC_MAX 24
#define STR_MAX 240

enum { K_I32, K_I64, K_DBL, K_STR, K_BAD };

typedef struct {
    int kind;
    int is_signed;
    int lmod; /* 0 none/h/hh, 1 l z t, 2 ll j */
    int len;  /* spec length in the format, '%' to the conversion character */
} Spec;

/* Reads the conversion that starts at p (p[0] == '%', p[1] != '%'). */
static Spec parse_spec(const char* p) {
    Spec s = {K_BAD, 0, 0, 0};
    int i = 1;
    while (p[i] == '-' || p[i] == '+' || p[i] == ' ' || p[i] == '#' || p[i] == '0') {
        i++;
    }
    while (p[i] >= '0' && p[i] <= '9') {
        i++;
    }
    if (p[i] == '.') {
        i++;
        while (p[i] >= '0' && p[i] <= '9') {
            i++;
        }
    }
    for (;;) {
        if (p[i] == 'h') {
            i++;
        } else if (p[i] == 'l' && p[i + 1] == 'l') {
            s.lmod = 2;
            i += 2;
        } else if (p[i] == 'l' || p[i] == 'z' || p[i] == 't') {
            s.lmod = 1;
            i++;
        } else if (p[i] == 'j') {
            s.lmod = 2;
            i++;
        } else {
            break;
        }
    }
    char c = p[i];
    s.len = c == '\0' ? i : i + 1;
    if (i >= SPEC_MAX) {
        return s;
    }
    switch (c) {
        case 'd': case 'i': s.is_signed = 1; s.kind = s.lmod == 2 ? K_I64 : K_I32; break;
        case 'u': case 'x': case 'X': case 'o': s.kind = s.lmod == 2 ? K_I64 : K_I32; break;
        case 'c': case 'p': s.kind = s.lmod == 0 ? K_I32 : K_BAD; break;
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A':
            s.kind = s.lmod <= 1 ? K_DBL : K_BAD;
            break;
        case 's': s.kind = s.lmod == 0 ? K_STR : K_BAD; break;
        default: break; /* %n, %L..., '*', '$', end of string */
    }
    return s;
}

int logfmt_capture(const char* fmt, va_list ap, unsigned char* out, int cap, int* has_float) {
    int n = 0;
    *has_float = 0;
    for (const char* p = fmt; *p != '\0';) {
        if (*p != '%') {
            p++;
            continue;
        }
        if (p[1] == '%') {
            p += 2;
            continue;
        }
        Spec s = parse_spec(p);
        switch (s.kind) {
            case K_I32: {
                if (n + 4 > cap) {
                    return -1;
                }
                uint32_t v = s.lmod == 1 ? (uint32_t)va_arg(ap, long) : (uint32_t)va_arg(ap, int);
                memcpy(out + n, &v, 4);
                n += 4;
                break;
            }
            case K_I64: {
                if (n + 8 > cap) {
                    return -1;
                }
                uint64_t v = (uint64_t)va_arg(ap, long long);
                memcpy(out + n, &v, 8);
                n += 8;
                break;
            }
            case K_DBL: {
                if (n + 8 > cap) {
                    return -1;
                }
                *has_float = 1;
                double v = va_arg(ap, double);
                memcpy(out + n, &v, 8);
                n += 8;
                break;
            }
            case K_STR: {
                const char* str = va_arg(ap, const char*);
                if (str == NULL) {
                    if (n + 2 > cap) {
                        return -1;
                    }
                    out[n++] = 0xFF;
                    out[n++] = 0xFF;
                    break;
                }
                int room = cap - n - 2;
                room = room > STR_MAX ? STR_MAX : room;
                if (room < 0) {
                    return -1;
                }
                const char* e = memchr(str, '\0', (size_t)room + 1);
                if (e == NULL) {
                    return -1; /* longer than the slot can hold: the caller formats now */
                }
                uint16_t l = (uint16_t)(e - str);
                memcpy(out + n, &l, 2);
                memcpy(out + n + 2, str, l);
                n += 2 + l;
                break;
            }
            default:
                return -1;
        }
        p += s.len;
    }
    return n;
}

/* Appends to out at *w (capacity cap, NUL kept): *w counts the full length even when the text is cut. */
static void put(char* out, int cap, int* w, const char* s, int n) {
    if (*w < cap - 1) {
        int room = cap - 1 - *w;
        memcpy(out + *w, s, (size_t)(n < room ? n : room));
    }
    *w += n;
}

int logfmt_render(const char* fmt, const unsigned char* args, int argn, char* out, int cap) {
    int w = 0, a = 0;
    char tmp[256];
    for (const char* p = fmt; *p != '\0';) {
        if (*p != '%') {
            const char* q = strchr(p, '%');
            int n = q != NULL ? (int)(q - p) : (int)strlen(p);
            put(out, cap, &w, p, n);
            p += n;
            continue;
        }
        if (p[1] == '%') {
            put(out, cap, &w, "%", 1);
            p += 2;
            continue;
        }
        Spec s = parse_spec(p);
        char spec[SPEC_MAX + 4];
        int sl = s.len < SPEC_MAX ? s.len : SPEC_MAX;
        memcpy(spec, p, (size_t)sl);
        spec[sl] = '\0';
        int tn = 0;
        if (s.kind == K_I32 && a + 4 <= argn) {
            uint32_t v;
            memcpy(&v, args + a, 4);
            a += 4;
            if (s.lmod == 1) {
                tn = s.is_signed ? snprintf(tmp, sizeof(tmp), spec, (long)(int32_t)v)
                                 : snprintf(tmp, sizeof(tmp), spec, (unsigned long)v);
            } else if (spec[sl - 1] == 'p') {
                tn = snprintf(tmp, sizeof(tmp), spec, (void*)(uintptr_t)v);
            } else {
                tn = s.is_signed ? snprintf(tmp, sizeof(tmp), spec, (int)v) : snprintf(tmp, sizeof(tmp), spec, (unsigned)v);
            }
        } else if (s.kind == K_I64 && a + 8 <= argn) {
            uint64_t v;
            memcpy(&v, args + a, 8);
            a += 8;
            tn = s.is_signed ? snprintf(tmp, sizeof(tmp), spec, (long long)v)
                             : snprintf(tmp, sizeof(tmp), spec, (unsigned long long)v);
        } else if (s.kind == K_DBL && a + 8 <= argn) {
            double v;
            memcpy(&v, args + a, 8);
            a += 8;
            tn = snprintf(tmp, sizeof(tmp), spec, v);
        } else if (s.kind == K_STR && a + 2 <= argn) {
            uint16_t l;
            memcpy(&l, args + a, 2);
            a += 2;
            if (l == 0xFFFF) {
                tn = snprintf(tmp, sizeof(tmp), spec, (const char*)NULL);
            } else if (a + l <= argn) {
                char str[STR_MAX + 1];
                memcpy(str, args + a, l);
                str[l] = '\0';
                a += l;
                tn = snprintf(tmp, sizeof(tmp), spec, str);
            }
        } else {
            put(out, cap, &w, "?", 1); /* the arguments ended early: cannot happen with a matching capture */
        }
        if (tn > 0) {
            put(out, cap, &w, tmp, tn < (int)sizeof(tmp) ? tn : (int)sizeof(tmp) - 1);
        }
        p += s.len;
    }
    if (cap > 0) {
        out[w < cap - 1 ? w : cap - 1] = '\0';
    }
    return w;
}
