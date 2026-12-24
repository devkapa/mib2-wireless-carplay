/* plat.h - one platform surface for the wcar trial daemon.
 *
 * WCAR_HOST: native macOS (or Linux) build for the test harness (system headers).
 * otherwise: QNX 6.5 armle target built without an SDK (route C). Every
 * prototype below resolves against the unit's libc.so.3 / libsocket.so.3,
 * verified by strict linking against real-name stubs of those libraries.
 * Constants are the QNX 6.5 values (BSD socket ABI, QNX fcntl/open flags).
 */
#ifndef WCAR_PLAT_H
#define WCAR_PLAT_H

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef long long s64;

#ifdef WCAR_HOST
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <dlfcn.h>
#include <sys/time.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#ifdef __linux__                    /* Linux host (cloud sessions): no BSD link-layer sockaddr */
#define W_AF_LINK (-1)
#else
#include <net/if_dl.h>
#define W_AF_LINK AF_LINK
#endif
typedef struct timeval wtimeval;
#else
/* ---------------- QNX 6.5 armle, no SDK ---------------- */
typedef unsigned int size_t;
typedef int ssize_t;
typedef unsigned int socklen_t;
typedef int pid_t;
typedef long time_t;
#define NULL ((void *)0)

int    printf(const char *, ...);
int    snprintf(char *, size_t, const char *, ...);
int    fflush(void *);
void  *malloc(size_t);
void  *realloc(void *, size_t);
void   free(void *);
void  *memcpy(void *, const void *, size_t);
void  *memmove(void *, const void *, size_t);
void  *memset(void *, int, size_t);
int    memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
int    strcmp(const char *, const char *);
int    strncmp(const char *, const char *, size_t);
int    strncasecmp(const char *, const char *, size_t);
char  *strstr(const char *, const char *);
char  *strchr(const char *, int);
char  *strncpy(char *, const char *, size_t);
int    atoi(const char *);
unsigned long strtoul(const char *, char **, int);
void   exit(int) __attribute__((noreturn));
int    open(const char *, int, ...);
int    close(int);
ssize_t read(int, void *, size_t);
ssize_t write(int, const void *, size_t);
int    unlink(const char *);
int    rename(const char *, const char *);
int    fsync(int);
void   sync(void);
time_t time(time_t *);
unsigned int sleep(unsigned int);
int    usleep(unsigned int);
int    system(const char *);
char  *getenv(const char *);
int    putenv(char *);
int    kill(pid_t, int);
void  *dlopen(const char *, int);
void  *dlsym(void *, const char *);
char  *dlerror(void);
int   *__get_errno_ptr(void);
#define errno (*__get_errno_ptr())

#define O_RDONLY   0x0000
#define O_WRONLY   0x0001
#define O_RDWR     0x0002
#define O_APPEND   0x0008
#define O_NONBLOCK 0x0080
#define O_CREAT    0x0100
#define O_TRUNC    0x0200
#define F_GETFL    3
#define F_SETFL    4
int fcntl(int, int, ...);

#define RTLD_LAZY   0x0001
#define RTLD_NOW    0x0002
#define RTLD_GLOBAL 0x0100
#define RTLD_DEFAULT ((void *)-2)

typedef struct { long tv_sec; long tv_usec; } wtimeval;
int gettimeofday(wtimeval *, void *);

/* fd_set: 32-bit words, bit (fd % 32) of word fd/32 (LE == byte layout) */
#define FD_SETSIZE 256
typedef struct { u32 fds_bits[FD_SETSIZE / 32]; } fd_set;
#define FD_ZERO(s)   memset((s), 0, sizeof(fd_set))
#define FD_SET(fd,s) ((s)->fds_bits[(fd) >> 5] |= (1u << ((fd) & 31)))
#define FD_ISSET(fd,s) (((s)->fds_bits[(fd) >> 5] >> ((fd) & 31)) & 1u)
int select(int, fd_set *, fd_set *, fd_set *, wtimeval *);

/* BSD socket ABI (QNX io-pkt is NetBSD-derived: sin_len byte first) */
#define AF_INET      2
#define W_AF_LINK    18
#define SOCK_STREAM  1
#define SOCK_DGRAM   2
#define SOL_SOCKET   0xffff
#define SO_REUSEADDR 0x0004
#define SO_KEEPALIVE 0x0008
#define SO_RCVBUF    0x1002
#define SO_ERROR     0x1007
#define IPPROTO_TCP  6
#define TCP_NODELAY  1
#define INADDR_ANY   0
struct in_addr { u32 s_addr; };
struct sockaddr { u8 sa_len; u8 sa_family; char sa_data[14]; };
struct sockaddr_in { u8 sin_len; u8 sin_family; u16 sin_port; struct in_addr sin_addr; char sin_zero[8]; };
struct sockaddr_dl { u8 sdl_len; u8 sdl_family; u16 sdl_index; u8 sdl_type; u8 sdl_nlen; u8 sdl_alen; u8 sdl_slen; char sdl_data[12]; };
struct ifaddrs {
    struct ifaddrs  *ifa_next;
    char            *ifa_name;
    unsigned int     ifa_flags;
    struct sockaddr *ifa_addr;
    struct sockaddr *ifa_netmask;
    struct sockaddr *ifa_dstaddr;
    void            *ifa_data;
};
int socket(int, int, int);
int bind(int, const void *, socklen_t);
int listen(int, int);
int accept(int, void *, socklen_t *);
int connect(int, const void *, socklen_t);
ssize_t send(int, const void *, size_t, int);
ssize_t recv(int, void *, size_t, int);
ssize_t sendto(int, const void *, size_t, int, const void *, socklen_t);
ssize_t recvfrom(int, void *, size_t, int, void *, socklen_t *);
int setsockopt(int, int, int, const void *, socklen_t);
int getsockopt(int, int, int, void *, socklen_t *);
int getsockname(int, void *, socklen_t *);
int getpeername(int, void *, socklen_t *);
int shutdown(int, int);
int getifaddrs(struct ifaddrs **);
void freeifaddrs(struct ifaddrs *);
const char *inet_ntop(int, const void *, char *, socklen_t);
u32 inet_addr(const char *);
#define htons(x) ((u16)((((x) & 0xff) << 8) | (((x) >> 8) & 0xff)))
#define ntohs(x) htons(x)
#define SIGTERM 15
#define SIGKILL 9
#define SIGPIPE 13
#define SIG_IGN ((void (*)(int))1)
void (*signal(int, void (*)(int)))(int);
#endif

/* -------- IPv6 (D-058: CarPlayStartSession hands the phone uap0's fe80 link-local address) --------
 * QNX 6.5 io-pkt is NetBSD-derived: AF_INET6 = 24 (FACT-ARTIFACT: the unit's libc inet_ntop/inet_pton
 * compare the family with 0x18), BSD sockaddr_in6 layout (sin6_len first, 28 bytes); IPPROTO_IPV6 41
 * and IPV6_V6ONLY 27 are the NetBSD values (a wrong option number only makes that setsockopt fail). */
#ifdef WCAR_HOST
#define W_AF_INET6     AF_INET6
#define W_IPPROTO_IPV6 IPPROTO_IPV6
#define W_IPV6_V6ONLY  IPV6_V6ONLY
#else
#define W_AF_INET6     24
#define W_IPPROTO_IPV6 41
#define W_IPV6_V6ONLY  27
#endif
#if defined(WCAR_HOST) && defined(__linux__)
struct w_sockaddr_in6 { u16 sin6_family; u16 sin6_port; u32 sin6_flowinfo; u8 sin6_addr[16]; u32 sin6_scope_id; };
#define W_SIN6_SETLEN(a) ((void)0)
#else
struct w_sockaddr_in6 { u8 sin6_len; u8 sin6_family; u16 sin6_port; u32 sin6_flowinfo; u8 sin6_addr[16]; u32 sin6_scope_id; };
#define W_SIN6_SETLEN(a) ((a).sin6_len = (u8)sizeof(a))
#endif

/* -------- AF_LOCAL (D-071: the iAP2 tunnel engine socket) -------- */
#ifdef WCAR_HOST
#include <sys/un.h>
#define W_AF_UNIX AF_UNIX
#else
#define W_AF_UNIX 1
#endif
/* QNX 6.5 sockaddr_un: BSD layout (len byte, 1-byte family, path[104]), as iap2btd uses it */
struct w_sockaddr_un_bsd { u8 len; u8 family; char path[104]; };

/* -------- shared helpers (plat.c) -------- */
extern int g_log_fd;
void wlog(const char *fmt, ...);
void whex(const char *tag, const u8 *b, int n, int max);
int  rand_bytes(u8 *out, int n);
long now_ms(void);
int  read_file(const char *path, u8 *buf, int cap);
int  write_file(const char *path, const u8 *buf, int n);
void make_sockaddr(struct sockaddr_in *a, u32 addr_be, u16 port);
#define LOG wlog

#endif
