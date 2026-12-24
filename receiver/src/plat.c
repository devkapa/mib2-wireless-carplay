#include <stdarg.h>
#include "plat.h"

#ifndef WCAR_HOST
int vsnprintf(char *, size_t, const char *, va_list);
#endif

int g_log_fd = 1;

/* One write() per line, timestamped; fsync every few lines so an ignition-off
 * cannot take the transcript with it (the SD is FAT; nothing else syncs). */
void wlog(const char *fmt, ...)
{
    static char line[2048];
    static int since_sync;
    long ms = now_ms();
    int n = snprintf(line, sizeof(line), "[%ld.%03ld] ", ms / 1000, ms % 1000);
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);
    if (m < 0) m = 0;
    n += m;
    if (n > (int)sizeof(line) - 1) n = sizeof(line) - 1;
    write(g_log_fd, line, n);
    if (++since_sync >= 8) { fsync(g_log_fd); since_sync = 0; }
}

void whex(const char *tag, const u8 *b, int n, int max)
{
    static const char hx[] = "0123456789abcdef";
    char buf[3 * 64 + 1];
    int shown = n < max ? n : max;
    for (int off = 0; off < shown; off += 64) {
        int k = shown - off < 64 ? shown - off : 64, p = 0;
        for (int i = 0; i < k; i++) {
            buf[p++] = hx[b[off + i] >> 4];
            buf[p++] = hx[b[off + i] & 15];
            if ((i & 3) == 3) buf[p++] = ' ';
        }
        buf[p] = 0;
        wlog("%s +%04x %s\n", tag, off, buf);
    }
    if (shown < n) wlog("%s ... (%d of %d bytes shown)\n", tag, shown, n);
}

int rand_bytes(u8 *out, int n)
{
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return -1;
    int got = 0;
    while (got < n) {
        int r = (int)read(fd, out + got, n - got);
        if (r <= 0) break;
        got += r;
    }
    close(fd);
    return got == n ? 0 : -1;
}

long now_ms(void)
{
    static long base_s = -1;
    wtimeval tv;
    gettimeofday(&tv, 0);
    if (base_s < 0) base_s = tv.tv_sec;
    return (tv.tv_sec - base_s) * 1000 + tv.tv_usec / 1000;
}

int read_file(const char *path, u8 *buf, int cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    int got = 0;
    while (got < cap) {
        int r = (int)read(fd, buf + got, cap - got);
        if (r <= 0) break;
        got += r;
    }
    close(fd);
    return got;
}

int write_file(const char *path, const u8 *buf, int n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    int w = (int)write(fd, buf, n);
    fsync(fd);
    close(fd);
    return w == n ? 0 : -1;
}

/* Field-wise construction: correct BSD layout (sin_len, sin_family) and no
 * merged multi-byte stores of unaligned data (QNX ARM faults on those). */
void make_sockaddr(struct sockaddr_in *a, u32 addr_be, u16 port)
{
    memset(a, 0, sizeof(*a));
#ifndef __linux__
    a->sin_len = sizeof(*a);
#endif
    a->sin_family = AF_INET;
    a->sin_port = htons(port);
    a->sin_addr.s_addr = addr_be;
}
