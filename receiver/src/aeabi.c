/* ARM EABI runtime helpers the compiler emits for struct copies / zeroing.
 * The unit's libc does not export them, and route C links against it only.
 * Byte loops are deliberate: always alignment safe, speed is irrelevant here. */
typedef unsigned int size_t_;
typedef unsigned char u8_;

void __aeabi_memcpy(void *d, const void *s, size_t_ n)
{
    volatile u8_ *dd = (volatile u8_ *)d; const u8_ *ss = (const u8_ *)s;
    while (n--) *dd++ = *ss++;
}
void __aeabi_memcpy4(void *d, const void *s, size_t_ n) { __aeabi_memcpy(d, s, n); }
void __aeabi_memcpy8(void *d, const void *s, size_t_ n) { __aeabi_memcpy(d, s, n); }
void __aeabi_memmove(void *d, const void *s, size_t_ n)
{
    u8_ *dd = (u8_ *)d; const u8_ *ss = (const u8_ *)s;
    if (dd < ss) { while (n--) *dd++ = *ss++; }
    else { dd += n; ss += n; while (n--) *--dd = *--ss; }
}
void __aeabi_memmove4(void *d, const void *s, size_t_ n) { __aeabi_memmove(d, s, n); }
void __aeabi_memmove8(void *d, const void *s, size_t_ n) { __aeabi_memmove(d, s, n); }
/* note: AEABI memset takes (dest, n, c) - count before value */
void __aeabi_memset(void *d, size_t_ n, int c)
{
    volatile u8_ *dd = (volatile u8_ *)d;
    while (n--) *dd++ = (u8_)c;
}
void __aeabi_memset4(void *d, size_t_ n, int c) { __aeabi_memset(d, n, c); }
void __aeabi_memset8(void *d, size_t_ n, int c) { __aeabi_memset(d, n, c); }
void __aeabi_memclr(void *d, size_t_ n) { __aeabi_memset(d, n, 0); }
void __aeabi_memclr4(void *d, size_t_ n) { __aeabi_memset(d, n, 0); }
void __aeabi_memclr8(void *d, size_t_ n) { __aeabi_memset(d, n, 0); }
