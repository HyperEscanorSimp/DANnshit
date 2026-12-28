#include "win.h"

#include <iphlpapi.h>

#include <cstdarg>
#include <cstring>
#include <map>
#include <mutex>

namespace {

struct Sock {
  SOCKET s;
  bool nb;
};
std::mutex mu;
std::map<int, Sock> socks;
int next_fd = dan::kSockBase;

void init() {
  static bool once = [] {
    WSADATA d;
    return WSAStartup(MAKEWORD(2, 2), &d) == 0;
  }();
  (void)once;
}

int err() {
  switch (WSAGetLastError()) {
    case WSAEWOULDBLOCK: errno = EAGAIN; break;
    case WSAEINPROGRESS: errno = EINPROGRESS; break;
    case WSAEINTR: errno = EINTR; break;
    case WSAEADDRINUSE: errno = EADDRINUSE; break;
    case WSAECONNREFUSED: errno = ECONNREFUSED; break;
    case WSAECONNRESET: errno = ECONNRESET; break;
    case WSAETIMEDOUT: errno = ETIMEDOUT; break;
    case WSAEACCES: errno = EACCES; break;
    default: errno = EIO;
  }
  return -1;
}

void nonblock(SOCKET s, bool on) {
  u_long v = on;
  ioctlsocket(s, FIONBIO, &v);
}

int add(SOCKET s, bool nb) {
  SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
  nonblock(s, nb);
  std::lock_guard<std::mutex> l(mu);
  int fd = next_fd++;
  if (next_fd >= dan::kDisplayFd) next_fd = dan::kSockBase;
  socks[fd] = {s, nb};
  return fd;
}

}  // namespace

SOCKET dan::sock_of(int fd) {
  std::lock_guard<std::mutex> l(mu);
  auto it = socks.find(fd);
  return it == socks.end() ? INVALID_SOCKET : it->second.s;
}

bool dan::close_sock(int fd) {
  SOCKET s;
  {
    std::lock_guard<std::mutex> l(mu);
    auto it = socks.find(fd);
    if (it == socks.end()) return false;
    s = it->second.s;
    socks.erase(it);
  }
  closesocket(s);
  return true;
}

bool dan::sock_ready(int fd, bool write) {
  SOCKET s = sock_of(fd);
  if (s == INVALID_SOCKET) return false;
  fd_set set, ex;
  FD_ZERO(&set);
  FD_ZERO(&ex);
  FD_SET(s, &set);
  FD_SET(s, &ex);
  timeval tv{0, 0};
  return select(0, write ? nullptr : &set, write ? &set : nullptr, &ex, &tv) > 0;
}

using dan::sock_of;

extern "C" {

int dan_socket(int d, int type, int proto) {
  init();
  SOCKET s = ::socket(d, type & 0xf, proto);
  if (s == INVALID_SOCKET) return err();
  if ((type & 0xf) == SOCK_DGRAM) {
    BOOL off = FALSE;
    DWORD n;
    WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, nullptr, 0, &n, nullptr, nullptr);  // SIO_UDP_CONNRESET
  }
  return add(s, (type & 0x800) != 0);
}
int dan_bind(int fd, const sockaddr *a, unsigned n) { return ::bind(sock_of(fd), a, (int)n) ? err() : 0; }
int dan_listen(int fd, int backlog) { return ::listen(sock_of(fd), backlog) ? err() : 0; }
int dan_accept4(int fd, sockaddr *a, unsigned *n, int flags) {
  int len = n ? (int)*n : 0;
  SOCKET c = ::accept(sock_of(fd), a, n ? &len : nullptr);
  if (c == INVALID_SOCKET) return err();
  if (n) *n = len;
  return add(c, (flags & 0x800) != 0);
}
int dan_connect(int fd, const sockaddr *a, unsigned n) {
  if (!::connect(sock_of(fd), a, (int)n)) return 0;
  if (WSAGetLastError() == WSAEWOULDBLOCK) return errno = EINPROGRESS, -1;
  return err();
}
long long dan_send(int fd, const void *b, size_t n, int) {
  int r = ::send(sock_of(fd), (const char *)b, (int)n, 0);
  return r < 0 ? err() : r;
}
long long dan_recv(int fd, void *b, size_t n, int) {
  int r = ::recv(sock_of(fd), (char *)b, (int)n, 0);
  return r < 0 ? err() : r;
}
long long dan_sendto(int fd, const void *b, size_t n, int, const sockaddr *a, unsigned l) {
  int r = ::sendto(sock_of(fd), (const char *)b, (int)n, 0, a, (int)l);
  return r < 0 ? err() : r;
}
long long dan_recvfrom(int fd, void *b, size_t n, int, sockaddr *a, unsigned *l) {
  int len = (int)*l;
  int r = ::recvfrom(sock_of(fd), (char *)b, (int)n, 0, a, &len);
  *l = len;
  return r < 0 ? err() : r;
}
int dan_setsockopt(int fd, int, int opt, const void *v, unsigned) {
  SOCKET s = sock_of(fd);
  int o, val;
  switch (opt) {
    case 2: o = SO_EXCLUSIVEADDRUSE, val = *(const int *)v; break;  // Windows' SO_REUSEADDR allows hijacking
    case 6: o = SO_BROADCAST, val = *(const int *)v; break;
    case 20:
    case 21: {
      auto *tv = (const timeval *)v;
      o = opt == 20 ? SO_RCVTIMEO : SO_SNDTIMEO;
      val = tv->tv_sec * 1000 + tv->tv_usec / 1000;
      break;
    }
    default: return errno = ENOPROTOOPT, -1;
  }
  return ::setsockopt(s, SOL_SOCKET, o, (const char *)&val, sizeof val) ? err() : 0;
}
int dan_getsockopt(int fd, int, int opt, void *v, unsigned *) {
  if (opt != 4) return errno = ENOPROTOOPT, -1;
  int e = 0, len = sizeof e;
  if (::getsockopt(sock_of(fd), SOL_SOCKET, SO_ERROR, (char *)&e, &len)) return err();
  *(int *)v = e;
  return 0;
}
int dan_inet_pton(int af, const char *s, void *dst) {
  init();
  return ::inet_pton(af, s, dst);
}
const char *dan_inet_ntop(int af, const void *src, char *dst, unsigned n) {
  init();
  return ::inet_ntop(af, src, dst, n);
}
int dan_gethostname(char *name, size_t n) {
  wchar_t b[256];
  DWORD len = 256;
  if (!GetComputerNameExW(ComputerNameDnsHostname, b, &len)) return -1;
  std::string s = dan::utf8(b);
  strncpy(name, s.c_str(), n - 1);
  name[n - 1] = 0;
  return 0;
}

struct IfAddr {
  IfAddr *next;
  char *name;
  unsigned flags;
  sockaddr *addr, *mask;
  sockaddr_in a, m;
  char label[64];
};

int dan_getifaddrs(IfAddr **out) {
  init();
  ULONG size = 32768;
  std::vector<char> buf(size);
  ULONG r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                 (IP_ADAPTER_ADDRESSES *)buf.data(), &size);
  if (r == ERROR_BUFFER_OVERFLOW) {
    buf.resize(size);
    r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                             (IP_ADAPTER_ADDRESSES *)buf.data(), &size);
  }
  if (r != NO_ERROR) return -1;
  IfAddr *head = nullptr, **tail = &head;
  int eth = 0, wifi = 0, other = 0;
  for (auto *ad = (IP_ADAPTER_ADDRESSES *)buf.data(); ad; ad = ad->Next) {
    std::string desc = dan::lower(dan::utf8(ad->Description) + " " + dan::utf8(ad->FriendlyName));
    std::string name;
    if (desc.find("tailscale") != std::string::npos) name = "tailscale0";
    else if (ad->IfType == IF_TYPE_SOFTWARE_LOOPBACK) name = "lo";
    else if (ad->IfType == IF_TYPE_IEEE80211) name = "wlan" + std::to_string(wifi++);
    else if (ad->IfType == IF_TYPE_ETHERNET_CSMACD && desc.find("virtual") == std::string::npos &&
             desc.find("hyper-v") == std::string::npos && desc.find("vmware") == std::string::npos &&
             desc.find("virtualbox") == std::string::npos)
      name = "eth" + std::to_string(eth++);
    else name = "veth" + std::to_string(other++);
    for (auto *u = ad->FirstUnicastAddress; u; u = u->Next) {
      if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
      auto *i = new IfAddr{};
      strncpy(i->label, name.c_str(), sizeof i->label - 1);
      i->name = i->label;
      i->flags = (ad->OperStatus == IfOperStatusUp ? 1 : 0) | (name == "lo" ? 8 : 0);
      i->a = *(sockaddr_in *)u->Address.lpSockaddr;
      i->m.sin_family = AF_INET;
      ConvertLengthToIpv4Mask(u->OnLinkPrefixLength, &i->m.sin_addr.s_addr);
      i->addr = (sockaddr *)&i->a, i->mask = (sockaddr *)&i->m;
      *tail = i, tail = &i->next;
    }
  }
  *out = head;
  return 0;
}
void dan_freeifaddrs(IfAddr *p) {
  while (p) {
    IfAddr *n = p->next;
    delete p;
    p = n;
  }
}

}  // extern "C"

int fcntl(int fd, int cmd, ...) {
  std::lock_guard<std::mutex> l(mu);
  auto it = socks.find(fd);
  if (it == socks.end()) return errno = EBADF, -1;
  if (cmd == 3) return it->second.nb ? 0x4000000 : 0;
  va_list ap;
  va_start(ap, cmd);
  int v = va_arg(ap, int);
  va_end(ap);
  it->second.nb = (v & 0x4000000) != 0;
  nonblock(it->second.s, it->second.nb);
  return 0;
}
