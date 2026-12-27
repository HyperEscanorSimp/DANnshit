#include "peers.h"

#include "json.h"
#include "models.h"
#include "remote.h"
#include "store.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <ifaddrs.h>
#include <memory>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <unistd.h>

using std::string;
using json = common_json;

namespace {

const char kMagic[] = "DANP1";
const size_t kHello = 5 + 32;
const size_t kMaxMsg = 64 * 1024;

uint32_t le32(const char *p) {
  auto b = (const unsigned char *)p;
  return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
}

uint32_t rotl(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

void quarter(uint32_t &a, uint32_t &b, uint32_t &c, uint32_t &d) {
  a += b, d ^= a, d = rotl(d, 16);
  c += d, b ^= c, b = rotl(b, 12);
  a += b, d ^= a, d = rotl(d, 8);
  c += d, b ^= c, b = rotl(b, 7);
}

string frame(const string &s) {
  uint32_t n = (uint32_t)s.size();
  string h = {(char)(n >> 24), (char)(n >> 16), (char)(n >> 8), (char)n};
  return h + s;
}

uint32_t frame_len(const string &s) {
  auto b = (const unsigned char *)s.data();
  return (uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
}

string session(const string &key, const char *dir, const string &cn, const string &sn) {
  return hmac_sha256(key, string("dan-peer-") + dir + cn + sn);
}

bool ip_of(const string &s, uint32_t &ip) {
  in_addr a;
  if (inet_pton(AF_INET, s.c_str(), &a) != 1) return false;
  ip = ntohl(a.s_addr);
  return true;
}

string ip_str(const in_addr &a) {
  char b[INET_ADDRSTRLEN] = {0};
  inet_ntop(AF_INET, &a, b, sizeof b);
  return b;
}

sockaddr_in addr_of(const string &host, int port) {
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons((uint16_t)port);
  inet_pton(AF_INET, host.c_str(), &sa.sin_addr);
  return sa;
}

bool send_all(int fd, const string &s) {
  size_t off = 0;
  while (off < s.size()) {
    ssize_t n = send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    off += n;
  }
  return true;
}

bool recv_all(int fd, size_t len, string &out) {
  out.assign(len, '\0');
  size_t off = 0;
  while (off < len) {
    ssize_t n = recv(fd, &out[off], len - off, 0);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    off += n;
  }
  return true;
}

string clean_name(const string &s) {
  string o;
  for (unsigned char c : s)
    if (o.size() < 40 && (isalnum(c) || c == '-' || c == '_' || c == '.')) o += (char)c;
  return o;
}

}  // namespace

string chacha20(const string &key, const string &nonce, uint32_t counter, const string &data) {
  uint32_t st[16] = {0x61707865, 0x3320646e, 0x79622d32, 0x6b206574};
  for (int i = 0; i < 8; i++) st[4 + i] = le32(key.data() + 4 * i);
  st[12] = counter;
  for (int i = 0; i < 3; i++) st[13 + i] = le32(nonce.data() + 4 * i);
  string out(data.size(), '\0');
  for (size_t off = 0; off < data.size(); off += 64) {
    uint32_t x[16];
    memcpy(x, st, sizeof x);
    for (int i = 0; i < 10; i++) {
      quarter(x[0], x[4], x[8], x[12]);
      quarter(x[1], x[5], x[9], x[13]);
      quarter(x[2], x[6], x[10], x[14]);
      quarter(x[3], x[7], x[11], x[15]);
      quarter(x[0], x[5], x[10], x[15]);
      quarter(x[1], x[6], x[11], x[12]);
      quarter(x[2], x[7], x[8], x[13]);
      quarter(x[3], x[4], x[9], x[14]);
    }
    for (size_t i = 0; i < 64 && off + i < data.size(); i++) {
      uint32_t w = x[i / 4] + st[i / 4];
      out[off + i] = (char)((unsigned char)data[off + i] ^ (unsigned char)(w >> (8 * (i % 4))));
    }
    st[12]++;
  }
  return out;
}

string seal(const string &key, const string &plain) {
  string nonce = secure_bytes(12);
  string body = nonce + chacha20(hmac_sha256(key, "enc"), nonce, 1, plain);
  return body + hmac_sha256(hmac_sha256(key, "mac"), body);
}

bool unseal(const string &key, const string &box, string &plain) {
  if (box.size() < 44) return false;
  string body = box.substr(0, box.size() - 32);
  if (!same_bytes(hmac_sha256(hmac_sha256(key, "mac"), body), box.substr(body.size()))) return false;
  plain = chacha20(hmac_sha256(key, "enc"), body.substr(0, 12), 1, body.substr(12));
  return true;
}

std::vector<Link> wired_links() {
  std::vector<Link> out;
  ifaddrs *list = nullptr;
  if (getifaddrs(&list) != 0) return out;
  for (ifaddrs *i = list; i; i = i->ifa_next) {
    if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK))
      continue;
    string n = i->ifa_name, sys = "/sys/class/net/" + n;
    if (access((sys + "/wireless").c_str(), F_OK) == 0) continue;
    bool skip = false;
    for (const char *p : {"tailscale", "docker", "veth", "br-", "virbr", "tun", "tap", "wg", "zt", "lxc", "lxd", "cni", "flannel"})
      if (n.rfind(p, 0) == 0) skip = true;
    if (skip) continue;
    std::ifstream t(sys + "/type");
    int type = 0;
    t >> type;
    if (type != 1) continue;  // Ethernet
    Link l;
    l.iface = n;
    l.addr = ip_str(((sockaddr_in *)i->ifa_addr)->sin_addr);
    l.mask = i->ifa_netmask ? ntohl(((sockaddr_in *)i->ifa_netmask)->sin_addr.s_addr) : 0xffffff00;
    out.push_back(l);
  }
  freeifaddrs(list);
  return out;
}

bool peer_call(const string &key, const string &addr, int port, const string &req, string &reply, string &error,
               int timeout_ms) {
  uint32_t ip;
  if (key.size() != 32 || !ip_of(addr, ip)) {
    error = "Bad peer address.";
    return false;
  }
  int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (fd < 0) {
    error = strerror(errno);
    return false;
  }
  struct Closer {
    int fd;
    ~Closer() { close(fd); }
  } closer{fd};
  sockaddr_in sa = addr_of(addr, port);
  if (connect(fd, (sockaddr *)&sa, sizeof sa) != 0) {
    pollfd p{fd, POLLOUT, 0};
    int e = 0;
    socklen_t el = sizeof e;
    if (errno != EINPROGRESS || ::poll(&p, 1, timeout_ms) != 1 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) || e) {
      error = "Cannot reach " + addr + ".";
      return false;
    }
  }
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
  timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  string cn = secure_bytes(32), sn, head, box;
  error = "The peer at " + addr + " did not answer.";
  if (!send_all(fd, kMagic + cn) || !recv_all(fd, 32, sn)) return false;
  if (!send_all(fd, frame(seal(session(key, "c2s", cn, sn), req)))) return false;
  if (!recv_all(fd, 4, head)) {
    error = "The peer at " + addr + " refused the connection. Check that both use the same access code.";
    return false;
  }
  uint32_t n = frame_len(head);
  if (n > kMaxMsg + 64 || !recv_all(fd, n, box)) return false;
  if (!unseal(session(key, "s2c", cn, sn), box, reply)) {
    error = "The reply from " + addr + " could not be verified.";
    return false;
  }
  error.clear();
  return true;
}

Peers::~Peers() {
  stop();
  {
    std::lock_guard<std::mutex> l(mu_);
    quit_ = true;
    todo_.clear();
  }
  cv_.notify_all();
  if (worker_.joinable()) worker_.join();
}

void Peers::load(const string &config_dir) {
  path_ = config_dir + "/peers";
  char h[64] = {0};
  gethostname(h, sizeof h - 1);
  name = clean_name(h);
  if (name.empty()) name = "dan";
  std::ifstream f(path_);
  string line;
  while (std::getline(f, line)) {
    size_t e = line.find('=');
    if (e == string::npos) continue;
    string k = line.substr(0, e), v = trim(line.substr(e + 1));
    if (k == "mode") mode = v;
    else if (k == "port") {
      int p = atoi(v.c_str());
      if (p >= 1024 && p <= 65535) port = p;
    } else if (k == "key" && v.size() == 64) key = from_hex(v);
    else if (k == "name" && !clean_name(v).empty()) name = clean_name(v);
    else if (k == "peer") {
      std::istringstream in(v);
      Peer p;
      uint32_t ip;
      if (in >> p.addr >> p.port >> p.name && ip_of(p.addr, ip) && p.port >= 1024 && p.port <= 65535) list.push_back(p);
    }
  }
  if (!has_code()) mode = "off";
}

void Peers::save() const {
  string s = "mode=" + mode + "\nport=" + std::to_string(port) + "\nname=" + name + "\nkey=" + to_hex(key) + "\n";
  for (auto &p : list) s += "peer=" + p.addr + " " + std::to_string(p.port) + " " + (p.name.empty() ? p.addr : p.name) + "\n";
  string tmp = path_ + ".tmp";
  unlink(tmp.c_str());
  int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) return;
  bool ok = write(fd, s.data(), s.size()) == (ssize_t)s.size();
  close(fd);
  if (ok) rename(tmp.c_str(), path_.c_str());
  else unlink(tmp.c_str());
}

void Peers::set_code(const string &code) {
  key = derive_key(code, "dan-peer-link-v1", 200000);
  failures_ = 0;
  locked_until_ = 0;
  for (auto &c : conns_) close(c.fd);
  conns_.clear();
}

string Peers::start(const string &m, int p) {
  if (!has_code()) return "Set the shared access code first with /peer code <code>.";
  if (p < 1024 || p > 65535) return "Use a port from 1024 to 65535.";
  string host;
  uint32_t mask = 0;
  if (m == "local") host = "127.0.0.1", mask = 0xff000000;
  else if (m == "tailscale") {
    host = tailscale_address();
    mask = 0xffc00000;
    if (host.empty()) return "No Tailscale interface was found. Start Tailscale with `sudo tailscale up` first.";
  } else {
    auto links = wired_links();
    for (auto &l : links)
      if (m == "wired" || m == l.iface) {
        host = l.addr, mask = l.mask;
        break;
      }
    if (host.empty()) {
      string o = "No wired connection was found.";
      if (!links.empty()) {
        o = "Choose a wired interface:";
        for (auto &l : links) o += " " + l.iface + " (" + l.addr + ")";
      }
      return o;
    }
  }
  stop();
  int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) return string("Could not open a socket: ") + strerror(errno);
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in sa = addr_of(host, p);
  if (bind(fd, (sockaddr *)&sa, sizeof sa) != 0 || listen(fd, 16) != 0) {
    string e = strerror(errno);
    close(fd);
    return "Could not listen on " + host + ":" + std::to_string(p) + ": " + e;
  }
  fd_ = fd, host_ = host, mask_ = mask, mode = m, port = p;
  if (m != "local" && m != "tailscale") {
    // Answers discovery broadcasts on the wired link.
    int u = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (u >= 0) {
      setsockopt(u, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
      sockaddr_in any = addr_of("0.0.0.0", p);
      if (bind(u, (sockaddr *)&any, sizeof any) == 0) udp_ = u;
      else close(u);
    }
  }
  return "";
}

void Peers::stop() {
  for (auto &c : conns_) close(c.fd);
  conns_.clear();
  if (fd_ >= 0) close(fd_);
  if (udp_ >= 0) close(udp_);
  fd_ = udp_ = -1;
}

bool Peers::allowed(const string &addr) const {
  uint32_t a, h;
  return on() && ip_of(addr, a) && ip_of(host_, h) && (a & mask_) == (h & mask_);
}

std::vector<int> Peers::fds() const {
  std::vector<int> v;
  if (fd_ >= 0) v.push_back(fd_);
  if (udp_ >= 0) v.push_back(udp_);
  for (auto &c : conns_) v.push_back(c.fd);
  return v;
}

void Peers::poll(const std::function<string(const string &, const string &)> &handler) {
  if (fd_ < 0) return;
  time_t now = time(nullptr);
  while (udp_ >= 0) {
    char buf[256];
    sockaddr_in sa{};
    socklen_t sl = sizeof sa;
    ssize_t n = recvfrom(udp_, buf, sizeof buf, 0, (sockaddr *)&sa, &sl);
    if (n <= 0) break;
    string from = ip_str(sa.sin_addr), q;
    if (from == host_ || !allowed(from)) continue;
    if (!unseal(hmac_sha256(key, "discover"), string(buf, n), q) || q.size() != 16) continue;
    string r = seal(hmac_sha256(key, "here"), q + std::to_string(port));
    sendto(udp_, r.data(), r.size(), 0, (sockaddr *)&sa, sl);
  }
  for (;;) {
    sockaddr_in sa{};
    socklen_t sl = sizeof sa;
    int c = accept4(fd_, (sockaddr *)&sa, &sl, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (c < 0) break;
    string from = ip_str(sa.sin_addr);
    if (conns_.size() >= 16 || !allowed(from) || now < locked_until_) {
      close(c);
      continue;
    }
    conns_.push_back({c, "", "", "", "", from, 0, now});
  }
  for (size_t i = 0; i < conns_.size();) {
    Conn &c = conns_[i];
    bool done = now - c.since > 10;
    char buf[8192];
    while (!done) {
      ssize_t n = recv(c.fd, buf, sizeof buf, 0);
      if (n > 0) {
        c.in.append(buf, n);
        if (c.in.size() > kMaxMsg + 256) done = true;
        continue;
      }
      if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) done = true;
      break;
    }
    if (!done && c.sn.empty() && c.in.size() >= kHello) {
      if (c.in.compare(0, 5, kMagic) != 0) done = true;
      else {
        c.cn = c.in.substr(5, 32);
        c.sn = secure_bytes(32);
        c.in.erase(0, kHello);
        c.out = c.sn;
      }
    }
    if (!done && !c.cn.empty() && c.in.size() >= 4) {
      uint32_t n = frame_len(c.in);
      if (n > kMaxMsg + 64) done = true;
      else if (c.in.size() >= 4 + n) {
        string req;
        if (!unseal(session(key, "c2s", c.cn, c.sn), c.in.substr(4, n), req)) {
          done = true;
          if (++failures_ >= 5) locked_until_ = now + std::min(30 << std::min(failures_ - 5, 5), 900);
        } else {
          failures_ = 0;
          string rep = handler(req, c.from);
          if (rep.size() > kMaxMsg) rep = "{\"error\":\"Reply too large.\"}";
          c.out += frame(seal(session(key, "s2c", c.cn, c.sn), rep));
          c.in.clear();
          c.cn.clear();  // one request per connection
        }
      }
    }
    if (!done && c.sent < c.out.size()) {
      ssize_t n = send(c.fd, c.out.data() + c.sent, c.out.size() - c.sent, MSG_NOSIGNAL);
      if (n > 0) c.sent += n;
      else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) done = true;
    }
    if (!done && !c.sn.empty() && c.cn.empty() && c.sent == c.out.size()) done = true;
    if (done) {
      close(c.fd);
      conns_.erase(conns_.begin() + i);
    } else i++;
  }
}

void Peers::worker_loop() {
  for (;;) {
    std::pair<std::function<void()>, std::function<void()>> job;
    {
      std::unique_lock<std::mutex> l(mu_);
      cv_.wait(l, [this] { return quit_ || !todo_.empty(); });
      if (quit_) return;
      job = std::move(todo_.front());
      todo_.pop_front();
    }
    job.first();
    std::lock_guard<std::mutex> l(mu_);
    ready_.push_back(std::move(job.second));
  }
}

void Peers::async(std::function<void()> work, std::function<void()> done) {
  if (!worker_.joinable()) worker_ = std::thread([this] { worker_loop(); });
  {
    std::lock_guard<std::mutex> l(mu_);
    todo_.emplace_back(std::move(work), std::move(done));
  }
  cv_.notify_one();
}

void Peers::finish() {
  std::vector<std::function<void()>> r;
  {
    std::lock_guard<std::mutex> l(mu_);
    r.swap(ready_);
  }
  for (auto &f : r) f();
}

Peer *Peers::find(const string &which) {
  string w = lower(trim(which));
  if (w.empty()) return nullptr;
  for (auto &p : list)
    if (lower(p.name) == w || p.addr == w || p.addr + ":" + std::to_string(p.port) == w) return &p;
  if (w.size() <= 2 && w.find_first_not_of("0123456789") == string::npos) {
    int i = atoi(w.c_str()) - 1;
    if (i >= 0 && i < (int)list.size()) return &list[i];
  }
  Peer *hit = nullptr;
  for (auto &p : list)
    if (lower(p.name).find(w) != string::npos) {
      if (hit) return nullptr;
      hit = &p;
    }
  return hit;
}

void Peers::remember(const Peer &p) {
  Peer q = p;
  q.name = clean_name(q.name);
  if (q.name.empty()) q.name = q.addr;
  for (auto &o : list)
    if (o.addr == q.addr && o.port == q.port) {
      o = q;
      return;
    }
  if (list.size() < 32) list.push_back(q);
}

void Peers::discover(std::function<void(int)> done) {
  if (!on() || discovering) return;
  discovering = true;
  auto found = std::make_shared<std::vector<Peer>>();
  string k = key, host = host_, m = mode;
  int p = port;
  uint32_t mask = mask_;
  std::vector<Peer> known = list;
  string hello = json::object({{"op", "hello"}, {"name", name}, {"port", port}}).dump_safe();
  async(
      [found, k, host, m, p, mask, known, hello] {
        std::vector<Peer> cand = known;
        auto add = [&](const string &a, int pt) {
          uint32_t x, h;
          if (!ip_of(a, x) || !ip_of(host, h) || (x & mask) != (h & mask) || (a == host && pt == p)) return;
          for (auto &c : cand)
            if (c.addr == a && c.port == pt) return;
          Peer q;
          q.addr = a, q.port = pt;
          cand.push_back(q);
        };
        if (m == "tailscale") {
          string ts = find_program("tailscale"), out;
          if (!ts.empty() && capture({ts, "status"}, out) == 0) {
            std::istringstream in(out);
            string line;
            while (std::getline(in, line)) {
              std::istringstream l(line);
              string a;
              l >> a;
              if (line.find("offline") == string::npos) add(a, p);
            }
          }
        } else if (m != "local") {
          int u = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
          if (u >= 0) {
            int one = 1;
            setsockopt(u, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
            sockaddr_in me = addr_of(host, 0);
            bind(u, (sockaddr *)&me, sizeof me);
            uint32_t h;
            ip_of(host, h);
            sockaddr_in bc = addr_of(host, p);
            bc.sin_addr.s_addr = htonl(h | ~mask);
            string nonce = secure_bytes(16), q = seal(hmac_sha256(k, "discover"), nonce);
            sendto(u, q.data(), q.size(), 0, (sockaddr *)&bc, sizeof bc);
            for (int i = 0; i < 32; i++) {
              pollfd pf{u, POLLIN, 0};
              if (::poll(&pf, 1, i ? 300 : 800) != 1) break;
              char buf[256];
              sockaddr_in sa{};
              socklen_t sl = sizeof sa;
              ssize_t n = recvfrom(u, buf, sizeof buf, 0, (sockaddr *)&sa, &sl);
              string r;
              if (n > 0 && unseal(hmac_sha256(k, "here"), string(buf, n), r) && r.size() > 16 && r.compare(0, 16, nonce) == 0) {
                int pt = atoi(r.c_str() + 16);
                if (pt >= 1024 && pt <= 65535) add(ip_str(sa.sin_addr), pt);
              }
            }
            close(u);
          }
        }
        for (auto &c : cand) {
          uint32_t x, h;
          if (!ip_of(c.addr, x) || !ip_of(host, h) || (x & mask) != (h & mask)) continue;
          string rep, err;
          c.up = false;
          if (peer_call(k, c.addr, c.port, hello, rep, err, 1500)) {
            try {
              json j = json::parse(rep);
              c.name = j.value("name", c.addr);
              c.busy = j.value("busy", false);
              c.up = true;
            } catch (const std::exception &) {
            }
          }
          if (c.up || !c.name.empty()) found->push_back(c);
        }
      },
      [this, found, done] {
        discovering = false;
        int n = 0;
        for (auto &q : *found) {
          remember(q);
          n += q.up;
        }
        save();
        if (done) done(n);
      });
}

std::vector<string> parse_subtasks(const string &text) {
  std::vector<string> raw, out;
  string t = trim(text);
  if (!t.empty() && t[0] == '[') {
    try {
      json j = json::parse(t);
      for (const json &e : j)
        if (e.is_string()) raw.push_back(e.get<string>());
    } catch (const std::exception &) {
    }
  }
  if (raw.empty()) {
    char sep = t.find('\n') != string::npos ? '\n' : t.find(';') != string::npos ? ';' : '|';
    std::istringstream in(t);
    string line;
    while (std::getline(in, line, sep)) raw.push_back(line);
  }
  for (string s : raw) {
    s = trim(s);
    size_t i = 0;
    while (i < s.size() && isdigit((unsigned char)s[i])) i++;
    if (i > 0 && i < s.size() && (s[i] == '.' || s[i] == ')' || s[i] == ':')) s = trim(s.substr(i + 1));
    else if (!s.empty() && (s[0] == '-' || s[0] == '*')) s = trim(s.substr(1));
    while (!s.empty() && s[0] == '/') s.erase(0, 1);
    if (s.size() < 3) continue;
    if (s.size() > 1500) s.resize(1500);
    if (std::find(out.begin(), out.end(), s) == out.end() && out.size() < 6) out.push_back(s);
  }
  return out;
}

bool asks_split(const string &text) {
  string l = lower(text);
  for (const char *k : {"subtask", "sub-task", "sub task", "subagent", "sub-agent", "sub agent", "split this", "split the",
                        "split up", "split into", "in parallel", "across my", "across the peers", "across peers",
                        "delegate", "divide this", "divide the work"})
    if (l.find(k) != string::npos) return true;
  return false;
}
