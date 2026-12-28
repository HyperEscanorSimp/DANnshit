#pragma once
#include <stdint.h>
#include <sys/types.h>

typedef unsigned socklen_t;
struct sockaddr {
  unsigned short sa_family;
  char sa_data[14];
};
struct in_addr {
  uint32_t s_addr;
};
struct sockaddr_in {
  unsigned short sin_family;
  uint16_t sin_port;
  struct in_addr sin_addr;
  unsigned char sin_zero[8];
};
#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_NONBLOCK 0x800
#define SOCK_CLOEXEC 0x80000
#define SOL_SOCKET 1
#define SO_REUSEADDR 2
#define SO_ERROR 4
#define SO_BROADCAST 6
#define SO_RCVTIMEO 20
#define SO_SNDTIMEO 21
#define MSG_NOSIGNAL 0x4000
#define INADDR_LOOPBACK 0x7f000001
#define INET_ADDRSTRLEN 16
inline uint16_t htons(uint16_t v) { return __builtin_bswap16(v); }
inline uint32_t htonl(uint32_t v) { return __builtin_bswap32(v); }
inline uint32_t ntohl(uint32_t v) { return __builtin_bswap32(v); }

#define DAN_NET(n) __asm__("dan_" #n)
int socket(int d, int type, int proto) DAN_NET(socket);
int bind(int fd, const struct sockaddr *a, socklen_t n) DAN_NET(bind);
int listen(int fd, int backlog) DAN_NET(listen);
int accept4(int fd, struct sockaddr *a, socklen_t *n, int flags) DAN_NET(accept4);
int connect(int fd, const struct sockaddr *a, socklen_t n) DAN_NET(connect);
ssize_t send(int fd, const void *b, size_t n, int flags) DAN_NET(send);
ssize_t recv(int fd, void *b, size_t n, int flags) DAN_NET(recv);
ssize_t sendto(int fd, const void *b, size_t n, int flags, const struct sockaddr *a, socklen_t l) DAN_NET(sendto);
ssize_t recvfrom(int fd, void *b, size_t n, int flags, struct sockaddr *a, socklen_t *l) DAN_NET(recvfrom);
int setsockopt(int fd, int level, int opt, const void *v, socklen_t n) DAN_NET(setsockopt);
int getsockopt(int fd, int level, int opt, void *v, socklen_t *n) DAN_NET(getsockopt);
int inet_pton(int af, const char *s, void *dst) DAN_NET(inet_pton);
const char *inet_ntop(int af, const void *src, char *dst, socklen_t n) DAN_NET(inet_ntop);

struct ifaddrs {
  struct ifaddrs *ifa_next;
  char *ifa_name;
  unsigned ifa_flags;
  struct sockaddr *ifa_addr, *ifa_netmask;
};
#define IFF_UP 1
#define IFF_LOOPBACK 8
int getifaddrs(struct ifaddrs **out) DAN_NET(getifaddrs);
void freeifaddrs(struct ifaddrs *p) DAN_NET(freeifaddrs);
