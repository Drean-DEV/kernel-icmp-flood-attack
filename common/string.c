#include "string.h"

void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) {
        *d++ = *s++;
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    uint8_t v = (uint8_t)c;
    while (n--) {
        *d++ = v;
    }
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d == s || n == 0) {
        return dst;
    }
    if (d < s) {
        while (n--) {
            *d++ = *s++;
        }
    } else {
        d += n;
        s += n;
        while (n--) {
            *--d = *--s;
        }
    }
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0; i < n; i++) {
        if (pa[i] != pb[i]) {
            return (int)pa[i] - (int)pb[i];
        }
    }
    return 0;
}

size_t strlen(const char *s) {
    size_t len = 0;
    while (s && s[len]) {
        len++;
    }
    return len;
}

int strcmp(const char *a, const char *b) {
    while (*a && (*a == *b)) {
        a++;
        b++;
    }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

char *strncpy(char *dst, const char *src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i]; i++) {
        dst[i] = src[i];
    }
    for (; i < n; i++) {
        dst[i] = '\0';
    }
    return dst;
}

/* Software 64-bit by 32-bit unsigned division so 32-bit freestanding code
 * never depends on libgcc __udivdi3 / __umoddi3. */
uint64_t udiv64_32(uint64_t n, uint32_t d, uint32_t *rem) {
    if (d == 0) {
        if (rem) *rem = 0;
        return 0;
    }
    uint64_t q = 0;
    uint64_t r = 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1ULL);
        if (r >= (uint64_t)d) {
            r -= (uint64_t)d;
            q |= (1ULL << i);
        }
    }
    if (rem) {
        *rem = (uint32_t)r;
    }
    return q;
}

static void emit_char(char *buf, size_t size, size_t *pos, char ch) {
    if (*pos + 1 < size) {
        buf[*pos] = ch;
    }
    (*pos)++;
}

static void format_uint64(char *buf, size_t size, size_t *pos,
                          uint64_t val, uint32_t base, bool upper,
                          int width, char pad_char, bool left_align,
                          bool neg) {
    char tmp[32];
    int len = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";

    if (val == 0) {
        tmp[len++] = '0';
    } else {
        while (val > 0) {
            uint32_t rem = 0;
            val = udiv64_32(val, base, &rem);
            tmp[len++] = digits[rem];
        }
    }

    int total_len = len + (neg ? 1 : 0);
    int pad = (width > total_len) ? (width - total_len) : 0;

    if (!left_align && pad_char == ' ') {
        for (int i = 0; i < pad; i++) {
            emit_char(buf, size, pos, ' ');
        }
    }
    if (neg) {
        emit_char(buf, size, pos, '-');
    }
    if (!left_align && pad_char == '0') {
        for (int i = 0; i < pad; i++) {
            emit_char(buf, size, pos, '0');
        }
    }
    for (int i = len - 1; i >= 0; i--) {
        emit_char(buf, size, pos, tmp[i]);
    }
    if (left_align) {
        for (int i = 0; i < pad; i++) {
            emit_char(buf, size, pos, ' ');
        }
    }
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    size_t pos = 0;
    if (!buf || size == 0) {
        return 0;
    }

    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            emit_char(buf, size, &pos, *p);
            continue;
        }
        p++;
        if (*p == '%') {
            emit_char(buf, size, &pos, '%');
            continue;
        }

        bool left_align = false;
        char pad_char = ' ';
        int width = 0;

        while (*p == '-' || *p == '0') {
            if (*p == '-') left_align = true;
            if (*p == '0') pad_char = '0';
            p++;
        }
        if (left_align) {
            pad_char = ' ';
        }
        while (*p >= '0' && *p <= '9') {
            width = width * 10 + (*p - '0');
            p++;
        }

        int l_count = 0;
        while (*p == 'l') {
            l_count++;
            p++;
        }

        switch (*p) {
        case 'c': {
            char ch = (char)va_arg(ap, int);
            emit_char(buf, size, &pos, ch);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int slen = (int)strlen(s);
            int pad = (width > slen) ? (width - slen) : 0;
            if (!left_align) {
                for (int i = 0; i < pad; i++) emit_char(buf, size, &pos, ' ');
            }
            for (int i = 0; i < slen; i++) emit_char(buf, size, &pos, s[i]);
            if (left_align) {
                for (int i = 0; i < pad; i++) emit_char(buf, size, &pos, ' ');
            }
            break;
        }
        case 'd':
        case 'i': {
            int64_t sv = (l_count >= 2) ? va_arg(ap, int64_t) : (int64_t)va_arg(ap, int32_t);
            bool neg = false;
            uint64_t uv;
            if (sv < 0) {
                neg = true;
                uv = (uint64_t)(-(sv + 1)) + 1ULL;
            } else {
                uv = (uint64_t)sv;
            }
            format_uint64(buf, size, &pos, uv, 10, false, width, pad_char, left_align, neg);
            break;
        }
        case 'u': {
            uint64_t uv = (l_count >= 2) ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, uint32_t);
            format_uint64(buf, size, &pos, uv, 10, false, width, pad_char, left_align, false);
            break;
        }
        case 'x':
        case 'X': {
            uint64_t uv = (l_count >= 2) ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, uint32_t);
            format_uint64(buf, size, &pos, uv, 16, (*p == 'X'), width, pad_char, left_align, false);
            break;
        }
        case 'p': {
            uintptr_t pv = (uintptr_t)va_arg(ap, void *);
            emit_char(buf, size, &pos, '0');
            emit_char(buf, size, &pos, 'x');
            format_uint64(buf, size, &pos, (uint64_t)pv, 16, false, 8, '0', false, false);
            break;
        }
        case '\0':
            goto done;
        default:
            emit_char(buf, size, &pos, '%');
            emit_char(buf, size, &pos, *p);
            break;
        }
    }

done:
    if (pos < size) {
        buf[pos] = '\0';
    } else {
        buf[size - 1] = '\0';
    }
    return (int)pos;
}

int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}
