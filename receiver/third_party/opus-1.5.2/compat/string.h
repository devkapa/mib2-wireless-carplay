/* wcar: freestanding shim for the vendored Helix AAC decoder - ARM cross build only (unit libc.so.3 symbols). */
#ifndef WCAR_HELIX_STRING_H
#define WCAR_HELIX_STRING_H
#include <stddef.h>
void *memset(void *, int, size_t);
void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
#endif
