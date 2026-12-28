#include "remote.h"
#include "store.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sstream>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

using std::string;

namespace {

// ---------- SHA-256 ----------

struct Sha256 {
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  unsigned char buf[64];
  size_t n = 0;
  uint64_t total = 0;

  static uint32_t rotr(uint32_t x, int r) { return (x >> r) | (x << (32 - r)); }

  void block(const unsigned char *p) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
      w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
      uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t v[8];
    memcpy(v, h, sizeof v);
    for (int i = 0; i < 64; i++) {
      uint32_t s1 = rotr(v[4], 6) ^ rotr(v[4], 11) ^ rotr(v[4], 25);
      uint32_t ch = (v[4] & v[5]) ^ (~v[4] & v[6]);
      uint32_t t1 = v[7] + s1 + ch + k[i] + w[i];
      uint32_t s0 = rotr(v[0], 2) ^ rotr(v[0], 13) ^ rotr(v[0], 22);
      uint32_t mj = (v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]);
      uint32_t t2 = s0 + mj;
      memmove(v + 1, v, 7 * sizeof(uint32_t));
      v[4] += t1;
      v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) h[i] += v[i];
  }

  void add(const void *data, size_t len) {
    auto p = (const unsigned char *)data;
    total += len;
    while (len) {
      size_t c = std::min(len, 64 - n);
      memcpy(buf + n, p, c);
      n += c, p += c, len -= c;
      if (n == 64) block(buf), n = 0;
    }
  }

  string finish() {
    uint64_t bits = total * 8;
    unsigned char pad = 0x80, zero = 0;
    add(&pad, 1);
    while (n != 56) add(&zero, 1);
    unsigned char l[8];
    for (int i = 0; i < 8; i++) l[i] = (unsigned char)(bits >> (56 - 8 * i));
    add(l, 8);
    string o(32, '\0');
    for (int i = 0; i < 32; i++) o[i] = (char)(h[i / 4] >> (24 - 8 * (i % 4)));
    return o;
  }
};

struct Hmac {
  Sha256 in, out;
  explicit Hmac(string key) {
    if (key.size() > 64) {
      Sha256 s;
      s.add(key.data(), key.size());
      key = s.finish();
    }
    unsigned char a[64], b[64];
    for (size_t i = 0; i < 64; i++) {
      unsigned char c = i < key.size() ? (unsigned char)key[i] : 0;
      a[i] = c ^ 0x36, b[i] = c ^ 0x5c;
    }
    in.add(a, 64);
    out.add(b, 64);
  }
  string mac(const string &m) const {
    Sha256 i = in, o = out;
    i.add(m.data(), m.size());
    string d = i.finish();
    o.add(d.data(), d.size());
    return o.finish();
  }
};

string pbkdf2(const string &key, const string &salt, int rounds) {
  Hmac h(key);
  string u = h.mac(salt + string("\0\0\0\1", 4)), t = u;
  for (int r = 1; r < rounds; r++) {
    u = h.mac(u);
    for (int i = 0; i < 32; i++) t[i] ^= u[i];
  }
  return t;
}

string hex(const string &s) {
  static const char *d = "0123456789abcdef";
  string o;
  for (unsigned char c : s) o += d[c >> 4], o += d[c & 15];
  return o;
}

string unhex(const string &s) {
  string o;
  for (size_t i = 0; i + 1 < s.size(); i += 2) o += (char)strtol(s.substr(i, 2).c_str(), nullptr, 16);
  return o;
}

string random_bytes(size_t n) {
  string s(n, '\0');
  size_t got = 0;
  while (got < n) {
    ssize_t r = getrandom(&s[got], n - got, 0);
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) abort();
    got += r;
  }
  return s;
}

bool same(const string &a, const string &b) {
  if (a.size() != b.size()) return false;
  unsigned char d = 0;
  for (size_t i = 0; i < a.size(); i++) d |= (unsigned char)(a[i] ^ b[i]);
  return d == 0;
}

string bearer(const string &auth) { return auth.rfind("Bearer ", 0) == 0 ? auth.substr(7) : ""; }

const char *reason(int s) {
  switch (s) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 429: return "Too Many Requests";
    case 503: return "Service Unavailable";
    default: return "Error";
  }
}

string encode(const HttpReply &r) {
  return "HTTP/1.1 " + std::to_string(r.status) + " " + reason(r.status) + "\r\nContent-Type: " + r.type +
         "; charset=utf-8\r\nContent-Length: " + std::to_string(r.body.size()) +
         "\r\nConnection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
         "X-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\n"
         "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
         "connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'\r\n\r\n" +
         r.body;
}

HttpReply err(int s, const string &m) { return {s, "application/json", "{\"error\":\"" + m + "\"}"}; }

}  // namespace

string random_hex(size_t bytes) { return hex(random_bytes(bytes)); }
string file_sha256(const string &path, const std::atomic<bool> *stop) {
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) return "";
  Sha256 s;
  std::vector<char> buf(1 << 20);
  size_t n;
  bool ok = true;
  while ((n = std::fread(buf.data(), 1, buf.size(), f)) > 0) {
    if (stop && *stop) {
      ok = false;
      break;
    }
    s.add(buf.data(), n);
  }
  ok = ok && !std::ferror(f);
  std::fclose(f);
  return ok ? hex(s.finish()) : "";
}
string hmac_sha256(const string &key, const string &msg) { return Hmac(key).mac(msg); }
string derive_key(const string &code, const string &salt, int rounds) { return pbkdf2(code, salt, rounds); }
string secure_bytes(size_t n) { return random_bytes(n); }
bool same_bytes(const string &a, const string &b) { return same(a, b); }
string to_hex(const string &s) { return hex(s); }
string from_hex(const string &s) { return unhex(s); }

string hash_key(const string &key, int rounds) {
  string salt = random_bytes(16);
  return "pbkdf2$" + std::to_string(rounds) + "$" + hex(salt) + "$" + hex(pbkdf2(key, salt, rounds));
}

bool check_key(const string &key, const string &stored) {
  size_t a = stored.find('$'), b = a == string::npos ? a : stored.find('$', a + 1),
         c = b == string::npos ? b : stored.find('$', b + 1);
  if (c == string::npos || stored.compare(0, a, "pbkdf2") != 0) return false;
  int rounds = atoi(stored.substr(a + 1, b - a - 1).c_str());
  if (rounds < 1 || rounds > 5000000) return false;
  string salt = unhex(stored.substr(b + 1, c - b - 1)), want = unhex(stored.substr(c + 1));
  if (salt.size() != 16 || want.size() != 32) return false;
  return same(pbkdf2(key, salt, rounds), want);
}

string tailscale_address() {
  ifaddrs *list = nullptr;
  if (getifaddrs(&list) != 0) return "";
  string found;
  for (ifaddrs *i = list; i && found.empty(); i = i->ifa_next) {
    if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP)) continue;
    if (strncmp(i->ifa_name, "tailscale", 9) != 0) continue;
    auto *sa = (sockaddr_in *)i->ifa_addr;
    uint32_t ip = ntohl(sa->sin_addr.s_addr);
    if ((ip & 0xffc00000) != 0x64400000) continue;  // 100.64.0.0/10
    char b[INET_ADDRSTRLEN];
    if (inet_ntop(AF_INET, &sa->sin_addr, b, sizeof b)) found = b;
  }
  freeifaddrs(list);
  return found;
}

Remote::~Remote() { stop(); }

void Remote::load(const string &config_dir, const string &data_dir) {
  path_ = config_dir + "/remote";
  log_ = (data_dir.empty() ? config_dir : data_dir) + "/remote-signins.log";
  std::ifstream f(path_);
  string line;
  while (std::getline(f, line)) {
    size_t e = line.find('=');
    if (e == string::npos) continue;
    string k = line.substr(0, e), v = trim(line.substr(e + 1));
    if (k == "mode" && (v == "local" || v == "tailscale")) mode = v;
    else if (k == "port") {
      int p = atoi(v.c_str());
      if (p >= 1024 && p <= 65535) port = p;
    } else if (k == "key" && v.rfind("pbkdf2$", 0) == 0) hash = v;
  }
  if (hash.empty()) mode = "off";
}

void Remote::save() const {
  string tmp = path_ + ".tmp";
  unlink(tmp.c_str());
  int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) return;
  string s = "mode=" + mode + "\nport=" + std::to_string(port) + "\nkey=" + hash + "\n";
  bool ok = write(fd, s.data(), s.size()) == (ssize_t)s.size();
  close(fd);
  if (ok) rename(tmp.c_str(), path_.c_str());
  else unlink(tmp.c_str());
}

string Remote::start(const string &m, int p) {
  if (hash.empty()) return "Set a remote access key first.";
  if (p < 1024 || p > 65535) return "Use a port from 1024 to 65535.";
  string host;
  if (m == "local") host = "127.0.0.1";
  else if (m == "tailscale") {
    host = tailscale_address();
    if (host.empty()) return "No Tailscale interface was found. Start Tailscale with `sudo tailscale up` first.";
  } else return "Remote access can listen only on localhost or Tailscale.";
  stop();
  int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) return string("Could not open a socket: ") + strerror(errno);
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons((uint16_t)p);
  inet_pton(AF_INET, host.c_str(), &sa.sin_addr);
  if (bind(fd, (sockaddr *)&sa, sizeof sa) != 0 || listen(fd, 16) != 0) {
    string e = strerror(errno);
    close(fd);
    return "Could not listen on " + host + ":" + std::to_string(p) + ": " + e;
  }
  fd_ = fd;
  host_ = host;
  mode = m;
  port = p;
  return "";
}

void Remote::stop() {
  for (auto &c : conns_) close(c.fd);
  conns_.clear();
  if (fd_ >= 0) close(fd_);
  fd_ = -1;
  sessions_.clear();
}

string Remote::url() const { return on() ? "http://" + host_ + ":" + std::to_string(port) + "/" : ""; }

static string digest(const string &s) {
  Sha256 h;
  h.add(s.data(), s.size());
  return h.finish();
}

bool Remote::contains_key(const string &text) const {
  if (hash.empty()) return false;
  std::vector<string> words;
  std::istringstream in(text);
  string w;
  while (in >> w) {
    while (!w.empty() && string(".,;:!?\"'()").find(w.back()) != string::npos) w.pop_back();
    while (!w.empty() && string("\"'(").find(w.front()) != string::npos) w.erase(0, 1);
    if (!w.empty()) words.push_back(w);
  }
  if (!seen_.empty()) {
    if (same(digest(text), seen_)) return true;
    for (size_t i = 0; i < words.size(); i++) {
      string run;
      for (size_t j = i; j < words.size() && j < i + 8; j++) {
        run += (j > i ? " " : "") + words[j];
        if (same(digest(run), seen_)) return true;
      }
    }
    return false;
  }
  if (text.size() <= 64 && check_key(text, hash)) return true;
  int tries = 0;
  for (auto &x : words) {
    if (x.size() < 8 || x == text || x[0] == '/') continue;
    int odd = 0;
    for (unsigned char ch : x)
      if ((ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '@' || ch == '!' || ch == '#') odd++;
    if (!odd && x.size() < 14) continue;
    if (++tries > 4) break;
    if (check_key(x, hash)) return true;
  }
  return false;
}

void Remote::set_key(const string &key) {
  hash = hash_key(key);
  seen_ = digest(key);
  sessions_.clear();
  failures_ = 0;
  locked_until_ = 0;
}

std::vector<string> Remote::sign_ins(size_t n) const {
  std::vector<string> v;
  std::ifstream f(log_);
  string line;
  while (std::getline(f, line))
    if (!line.empty()) v.push_back(line);
  if (v.size() > n) v.erase(v.begin(), v.end() - n);
  return v;
}

void Remote::clear_sign_ins() { unlink(log_.c_str()); }

// Records only the time, address and outcome of an attempt.
void Remote::log_sign_in(time_t now, const string &peer, bool ok) {
  if (log_.empty()) return;
  char when[32];
  tm t{};
  localtime_r(&now, &t);
  strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &t);
  string addr;
  for (unsigned char ch : peer)
    if ((ch >= '0' && ch <= '9') || ch == '.' || ch == ':' || (ch >= 'a' && ch <= 'f')) addr += (char)ch;
  if (addr.empty()) addr = "unknown";
  auto v = sign_ins(199);
  v.push_back(string(when) + "  " + addr + "  " + (ok ? "success" : "failure"));
  string s;
  for (auto &l : v) s += l + "\n";
  string tmp = log_ + ".tmp";
  unlink(tmp.c_str());
  int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) return;
  bool done = write(fd, s.data(), s.size()) == (ssize_t)s.size();
  close(fd);
  if (done) rename(tmp.c_str(), log_.c_str());
  else unlink(tmp.c_str());
}

string Remote::login(const string &key, time_t now, string &error, int &status, const string &peer) {
  if (now < locked_until_) {
    status = 429;
    error = "Too many failed attempts. Try again in " + std::to_string(locked_until_ - now) + " seconds.";
    return "";
  }
  if (key.empty() || key.size() > 512 || !check_key(key, hash)) {
    status = 401;
    error = "Wrong key.";
    log_sign_in(now, peer, false);
    if (++failures_ >= 5) {
      int wait = 30 << std::min(failures_ - 5, 5);
      locked_until_ = now + std::min(wait, 900);
      error += " Too many failed attempts. Try again in " + std::to_string(locked_until_ - now) + " seconds.";
    }
    return "";
  }
  failures_ = 0;
  seen_ = digest(key);
  log_sign_in(now, peer, true);
  string s = random_hex(32);
  sessions_.push_back(s);
  if (sessions_.size() > 8) sessions_.erase(sessions_.begin());
  status = 200;
  return s;
}

bool Remote::authorized(const string &auth) const {
  string t = bearer(auth);
  if (t.empty()) return false;
  for (auto &s : sessions_)
    if (same(s, t)) return true;
  return false;
}

void Remote::logout(const string &auth) {
  string t = bearer(auth);
  for (size_t i = 0; i < sessions_.size(); i++)
    if (same(sessions_[i], t)) {
      sessions_.erase(sessions_.begin() + i);
      return;
    }
}

std::vector<int> Remote::fds() const {
  std::vector<int> v;
  if (fd_ >= 0) v.push_back(fd_);
  for (auto &c : conns_) v.push_back(c.fd);
  return v;
}

void Remote::poll(const std::function<HttpReply(const HttpRequest &)> &handler) {
  if (fd_ < 0) return;
  time_t now = time(nullptr);
  for (;;) {
    sockaddr_in sa{};
    socklen_t sl = sizeof sa;
    int c = accept4(fd_, (sockaddr *)&sa, &sl, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (c < 0) break;
    if (conns_.size() >= 32) {
      close(c);
      continue;
    }
    char ip[INET_ADDRSTRLEN] = {0};
    inet_ntop(AF_INET, &sa.sin_addr, ip, sizeof ip);
    conns_.push_back({c, "", "", 0, now, ip});
  }
  for (size_t i = 0; i < conns_.size();) {
    Conn &c = conns_[i];
    bool done = now - c.since > 15;
    if (!done && c.out.empty()) {
      char buf[8192];
      for (;;) {
        ssize_t n = recv(c.fd, buf, sizeof buf, 0);
        if (n > 0) {
          c.in.append(buf, n);
          if (c.in.size() > 40000) break;
          continue;
        }
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) done = true;
        break;
      }
      size_t end = c.in.find("\r\n\r\n");
      if (end == string::npos) {
        if (c.in.size() > 8192) c.out = encode(err(413, "Request too large."));
      } else {
        string head = c.in.substr(0, end);
        HttpRequest r;
        size_t eol = head.find("\r\n");
        string first = head.substr(0, eol);
        size_t s1 = first.find(' '), s2 = s1 == string::npos ? s1 : first.find(' ', s1 + 1);
        long len = 0;
        bool bad = s2 == string::npos;
        if (!bad) {
          r.method = first.substr(0, s1);
          r.path = first.substr(s1 + 1, s2 - s1 - 1);
          size_t q = r.path.find('?');
          if (q != string::npos) r.path.resize(q);
          for (size_t p = eol; p != string::npos && p < head.size();) {
            size_t b = p + 2;
            p = head.find("\r\n", b);
            string l = head.substr(b, p == string::npos ? string::npos : p - b);
            size_t k = l.find(':');
            if (k == string::npos) continue;
            string name = lower(l.substr(0, k)), val = trim(l.substr(k + 1));
            if (name == "content-length") {
              if (val.empty() || val.size() > 7 || val.find_first_not_of("0123456789") != string::npos) bad = true;
              else len = atol(val.c_str());
            } else if (name == "transfer-encoding") bad = true;
            else if (name == "authorization") r.auth = val;
          }
        }
        if (bad) c.out = encode(err(400, "Bad request."));
        else if (len > 32000) c.out = encode(err(413, "Request too large."));
        else if (c.in.size() >= end + 4 + (size_t)len) {
          r.body = c.in.substr(end + 4, len);
          r.peer = c.peer;
          c.out = encode(handler(r));
        }
      }
      if (!c.out.empty()) done = false;
    }
    if (!done && !c.out.empty()) {
      while (c.sent < c.out.size()) {
        ssize_t n = send(c.fd, c.out.data() + c.sent, c.out.size() - c.sent, MSG_NOSIGNAL);
        if (n > 0) {
          c.sent += n;
          continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
        done = true;
        break;
      }
      if (c.sent == c.out.size()) done = true;
    }
    if (done) {
      close(c.fd);
      conns_.erase(conns_.begin() + i);
    } else {
      i++;
    }
  }
}

const char *const kRemotePage = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>DAN</title>
<style>
*{box-sizing:border-box}
body{margin:0;background:#000;color:#33ff66;font:15px/1.5 ui-monospace,Menlo,Consolas,monospace;height:100vh;height:100dvh;display:flex;flex-direction:column}
header{display:flex;justify-content:space-between;align-items:center;padding:10px 16px;border-bottom:1px solid #0f3d1c}
h1{font-size:16px;margin:0;font-weight:normal;color:#b6ff7a}
#log{flex:1;overflow:auto;padding:16px}
.m{white-space:pre-wrap;overflow-wrap:anywhere;margin:0 auto 12px;max-width:860px}
.u{color:#b8ffc9}.u:before{content:"> "}
.t{color:#4fd6a0}.t:before{content:"$ "}
.n{color:#d8e86a}.n:before{content:"# "}
#status,#send{width:min(892px,100%);align-self:center}
#status{padding:4px 16px;color:#1f9a45;font-size:13px;min-height:26px}
form{display:flex;gap:8px;padding:0 16px 16px}
input{flex:1;min-width:0;background:#000;color:#33ff66;border:1px solid #33ff66;border-radius:12px;padding:10px 12px;font:inherit;outline:none}
button{background:#000;color:#33ff66;border:1px solid #33ff66;border-radius:10px;padding:8px 14px;font:inherit;cursor:pointer}
input::placeholder{color:#1f7a3c}
button.y{background:#33ff66;color:#000}
#confirm{margin:8px auto;width:min(860px,calc(100% - 32px));padding:12px;border:1px solid #33ff66;background:#031208}
#confirm pre{white-space:pre-wrap;overflow-wrap:anywhere;margin:0 0 10px;font:inherit;max-height:40vh;overflow:auto}
#confirm button{margin-right:8px}
#login{margin:auto;width:min(420px,90vw);flex-direction:column;padding:0}
#login p{margin:0;color:#d8e86a}
[hidden]{display:none!important}
</style></head><body>
<header><h1>DAN</h1><button id="out" hidden>Sign out</button></header>
<form id="login" hidden><p>Enter your remote access key.</p>
<input id="key" type="password" autocomplete="current-password" placeholder="Access key" aria-label="Access key">
<button class="y">Sign in</button><p id="lerr"></p></form>
<div id="log" hidden></div>
<div id="confirm" hidden><div class="n" style="margin-bottom:6px">Allow this action?</div><pre id="ctext"></pre>
<button class="y" id="yes">Allow</button><button id="no">Cancel</button></div>
<div id="status" hidden></div>
<form id="send" hidden><input id="msg" maxlength="8000" autocomplete="off" placeholder="Ask anything..." aria-label="Message">
<button class="y">Send</button></form>
<script>
const $=i=>document.getElementById(i);
let tok=sessionStorage.getItem('s')||'',last='',cid=0,timer=0,note='';
function show(on){for(const i of['log','status','send','out'])$(i).hidden=!on;$('login').hidden=on;if(!on){$('confirm').hidden=true;$('key').focus()}}
async function api(p,b){let r;try{r=await fetch(p,{method:b?'POST':'GET',headers:{Authorization:'Bearer '+tok,'Content-Type':'application/json'},body:b?JSON.stringify(b):undefined})}catch(e){throw 'Cannot reach DAN.'}
const j=await r.json().catch(()=>({error:'No response.'}));if(r.status==401&&p!='/api/login'){signout();throw 0}if(!r.ok)throw j.error||'Request failed.';return j}
function signout(){tok='';sessionStorage.removeItem('s');clearTimeout(timer);last='';$('log').textContent='';show(false)}
async function tick(){clearTimeout(timer);if(!tok)return;try{const s=await api('/api/state');
const k=JSON.stringify(s.messages);if(k!=last){last=k;const L=$('log'),end=L.scrollHeight-L.scrollTop-L.clientHeight<80;L.textContent='';
for(const m of s.messages){const d=document.createElement('div');d.className='m '+m.r;d.textContent=m.t;L.appendChild(d)}if(end)L.scrollTop=L.scrollHeight}
$('status').textContent=note||s.status;cid=s.confirm?s.confirm.id:0;$('confirm').hidden=!cid;if(cid)$('ctext').textContent=s.confirm.text;
timer=setTimeout(tick,s.busy?400:1500)}catch(e){if(e){$('status').textContent='Disconnected. Retrying...';timer=setTimeout(tick,3000)}}}
function flash(t){note=t;$('status').textContent=t;setTimeout(()=>{if(note==t)note=''},4000)}
$('login').onsubmit=async e=>{e.preventDefault();$('lerr').textContent='';try{const j=await api('/api/login',{key:$('key').value});
tok=j.session;sessionStorage.setItem('s',tok);$('key').value='';show(true);$('msg').focus();tick()}catch(x){$('lerr').textContent=x||'Could not sign in.'}};
$('send').onsubmit=async e=>{e.preventDefault();const t=$('msg').value.trim();if(!t)return;
try{const j=await api('/api/send',{text:t});$('msg').value='';if(j.queued)flash('Queued.');tick()}catch(x){if(x)flash(x)}};
async function decide(yes){try{await api('/api/confirm',{id:cid,yes})}catch(x){if(x)flash(x)}tick()}
$('yes').onclick=()=>decide(true);$('no').onclick=()=>decide(false);
$('out').onclick=async()=>{try{await api('/api/logout',{})}catch(x){}signout()};
show(!!tok);tick();
</script></body></html>)HTML";
