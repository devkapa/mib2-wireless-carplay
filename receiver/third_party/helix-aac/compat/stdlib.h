/* wcar: freestanding shim for the vendored Helix AAC decoder - ARM cross build only (route C has no libc headers).
 * Every symbol resolves against the unit's libc.so.3 (strict link against its real-name stub). */
#ifndef WCAR_HELIX_STDLIB_H
#define WCAR_HELIX_STDLIB_H
#include <stddef.h>
void *malloc(size_t);
void  free(void *);
int   abs(int);
#endif
