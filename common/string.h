#ifndef COMMON_STRING_H
#define COMMON_STRING_H

#include "types.h"
#include <stdarg.h>

void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int   memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int   strcmp(const char *a, const char *b);
char *strncpy(char *dst, const char *src, size_t n);

uint64_t udiv64_32(uint64_t n, uint32_t d, uint32_t *rem);
int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int snprintf(char *buf, size_t size, const char *fmt, ...);

#endif /* COMMON_STRING_H */
