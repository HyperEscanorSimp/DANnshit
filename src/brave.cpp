#include "brave.h"

#include "json.h"
#include "remote.h"
#include "store.h"
#include "web.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

using std::string;
using json = common_json;

namespace {

string mac(const string &key, const string &msg) { return to_hex(hmac_sha256(key, msg)); }

string str(const json &j, const char *k) { return j.is_object() && j.contains(k) && j.at(k).is_string() ? j.at(k).get<string>() : ""; }
int num(const json &j, const char *k) {
  if (!j.is_object() || !j.contains(k) || !j.at(k).is_number_integer()) return 0;
  long long v = j.at(k).get<long long>();
  return v > 0 && v < 2000000000 ? (int)v : 0;
}
bool flag(const json &j, const char *k) { return j.is_object() && j.contains(k) && j.at(k).is_boolean() && j.at(k).get<bool>(); }

string field(const json &j, const char *k, size_t n) {
  string s = clean_untrusted(scrub_cards(str(j, k)), n);
  for (char &c : s)
    if (c == '\n') c = ' ';
  return trim(s);
}

string words(const string &t) {
  string o = " ";
  for (unsigned char c : t) {
    if (std::isalnum(c) || c == '\'') o += (char)std::tolower(c);
    else if (o.back() != ' ') o += ' ';
  }
  if (o.back() != ' ') o += ' ';
  return o;
}

bool any(const string &w, std::initializer_list<const char *> ks) {
  for (const char *k : ks)
    if (w.find(k) != string::npos) return true;
  return false;
}

bool hexstr(const string &s, size_t n) { return s.size() == n && s.find_first_not_of("0123456789abcdef") == string::npos; }

bool ext_origin(const string &o) {
  const string p = "chrome-extension://";
  if (o.size() != p.size() + 32 || o.compare(0, p.size(), p) != 0) return false;
  for (size_t i = p.size(); i < o.size(); i++)
    if (o[i] < 'a' || o[i] > 'p') return false;
  return true;
}

}  // namespace

string scrub_cards(const string &s) {
  string o;
  for (size_t i = 0; i < s.size();) {
    if (!std::isdigit((unsigned char)s[i]) || (i && std::isdigit((unsigned char)s[i - 1]))) {
      o += s[i++];
      continue;
    }
    string d;
    size_t j = i, end = i;
    while (j < s.size() && d.size() < 19) {
      if (std::isdigit((unsigned char)s[j])) d += s[j], end = ++j;
      else if ((s[j] == ' ' || s[j] == '-') && j + 1 < s.size() && std::isdigit((unsigned char)s[j + 1])) j++;
      else break;
    }
    int sum = 0;
    for (size_t k = 0; k < d.size(); k++) {
      int n = d[d.size() - 1 - k] - '0';
      if (k % 2 && (n *= 2) > 9) n -= 9;
      sum += n;
    }
    if (d.size() >= 13 && sum % 10 == 0) o += "[hidden]";
    else o.append(s, i, end - i);
    i = end;
  }
  return o;
}

bool secret_field(const string &label) {
  string w = words(label);
  return any(w, {"pass", "pwd", " pin ", " otp ", "one time", "cvv", "cvc", " csc ", "card number", "card no", "credit card", "debit card",
                 "cardholder", "security code", "expir", "iban", "routing", "account number", "ssn", "social security", "secret",
                 "api key", "token", "verification code", "cc num", "ccnum"});
}

Page parse_page(const string &text) {
  Page p;
  json j = json::parse_no_throw(text);
  if (!j.is_object()) return p.error = "Brave sent an unreadable reply.", p;
  p.error = field(j, "error", 200);
  if (!p.error.empty()) return p;
  p.tab = num(j, "tab");
  p.snap = str(j, "snap");
  if (!hexstr(p.snap, 16) || !p.tab) return p.error = "Brave sent an unreadable page.", p;
  p.title = field(j, "title", 120);
  p.url = field(j, "url", 160);
  p.text = field(j, "text", 4000);
  if (j.contains("items") && j.at("items").is_array()) {
    const json &a = j.at("items");
    for (size_t i = 0; i < a.size() && i < 80; i++) {
      const json &e = a[i];
      PageItem it;
      it.id = num(e, "id");
      it.kind = str(e, "kind");
      if (it.id != (int)i + 1 || (it.kind != "button" && it.kind != "link" && it.kind != "input" && it.kind != "select" && it.kind != "check"))
        return p.error = "Brave sent an unreadable page.", p;
      it.label = field(e, "label", 80);
      it.disabled = flag(e, "disabled");
      it.secret = flag(e, "secret") || ((it.kind == "input" || it.kind == "select") && secret_field(it.label));
      if (!it.secret) {
        it.value = field(e, "value", 80);
        if (e.contains("options") && e.at("options").is_array())
          for (size_t k = 0; k < e.at("options").size() && k < 12; k++)
            if (e.at("options")[k].is_string()) it.options.push_back(clean_untrusted(scrub_cards(e.at("options")[k].get<string>()), 40));
      }
      if (it.kind == "link") it.href = field(e, "href", 160);
      p.items.push_back(std::move(it));
    }
  }
  return p;
}

string page_listing(const Page &p, size_t limit) {
  string o;
  for (auto &it : p.items) {
    string l = std::to_string(it.id) + ". " + it.kind + " \"" + (it.label.empty() ? "(unlabeled)" : it.label) + "\"";
    if (it.secret) l += " (private field)";
    else if (!it.value.empty()) l += " = \"" + it.value + "\"";
    if (!it.options.empty()) {
      l += " options:";
      for (auto &x : it.options) l += " " + x + ";";
    }
    if (it.disabled) l += " (disabled)";
    if (o.size() + l.size() > limit) break;
    o += l + "\n";
  }
  return o;
}

int find_item(const Page &p, const string &what, const string &kind) {
  string w = trim(what);
  if (!w.empty() && w[0] == '#') w = w.substr(1);
  if (!w.empty() && w.size() <= 3 && w.find_first_not_of("0123456789") == string::npos) {
    int i = std::atoi(w.c_str()) - 1;
    return i >= 0 && i < (int)p.items.size() ? i : -1;
  }
  string q = trim(words(w));
  for (const char *pre : {"the ", "a "})
    if (q.rfind(pre, 0) == 0) q = q.substr(strlen(pre));
  for (const char *suf : {" button", " link", " field", " input", " box", " checkbox", " dropdown", " text box", " text"}) {
    size_t n = strlen(suf);
    if (q.size() > n && q.compare(q.size() - n, n, suf) == 0) q.resize(q.size() - n);
  }
  if (q.empty()) return -1;
  int best = -1, score = 0;
  for (size_t i = 0; i < p.items.size(); i++) {
    const PageItem &it = p.items[i];
    if (!kind.empty() && it.kind != kind) continue;
    string l = trim(words(it.label));
    if (l.empty()) continue;
    int s = l == q ? 100 : (" " + l + " ").find(" " + q + " ") != string::npos ? 60 : l.size() > 2 && (" " + q + " ").find(" " + l + " ") != string::npos ? 40 : 0;
    if (!s) {
      std::istringstream in(q);
      string t;
      int hit = 0, all = 0;
      while (in >> t) all++, hit += (" " + l + " ").find(" " + t + " ") != string::npos;
      if (all && hit * 2 > all) s = 10 + 20 * hit / all;
    }
    if (s && !it.disabled && s > score) score = s, best = (int)i;
  }
  return best;
}

int page_request(const string &text, bool follow_up) {
  if (text.size() > 400) return 0;
  string w = words(text);
  bool about = any(w, {" this page ", " the page ", " current page ", " open page ", " web page ", " webpage ", " on the page ", " on page ",
                       " in brave ", " on brave ", " brave page ", " brave tab ", " my brave ", " in the browser ", " in my browser ",
                       " this tab ", " current tab ", " the tab ", " this website ", " this site ", " on the website ", " the browser page "});
  if (any(w, {" search the web ", " search online ", " page of ", " page number "})) return 0;
  string t = w;
  for (const char *p : {" please", " can you", " could you", " dan", " now", " then"})
    if (t.rfind(string(p) + " ", 0) == 0) t = t.substr(strlen(p));
  bool act = false;
  for (const char *v : {" click ", " press ", " tap ", " type ", " enter ", " fill ", " select ", " choose ", " check the ", " uncheck ",
                        " scroll ", " go back ", " go forward ", " reload ", " refresh ", " submit ", " follow ", " open the ", " hit ", " toggle "})
    if (t.rfind(v, 0) == 0) act = true;
  if (about) return act || any(w, {" click ", " type ", " fill in ", " fill out ", " scroll ", " select "}) ? 2 : 1;
  if (follow_up && act && t.size() < 160) return 2;
  return 0;
}

bool page_guess(const Page &p, const string &text, string &op, string &target, string &value) {
  string t = trim(text), l = lower(t);
  for (const char *pre : {"please ", "can you ", "could you ", "dan, ", "now ", "then "})
    if (l.rfind(pre, 0) == 0) t = trim(t.substr(strlen(pre))), l = lower(t);
  for (const char *cut : {" on this page", " on the page", " on the current page", " in brave", " on brave", " in the browser", " in my browser",
                          " in this tab", " on this tab", " on this website", " on this site", " on the website", " and then ", " then ", " and click ",
                          " and press ", " and submit"}) {
    size_t at = l.find(cut);
    if (at != string::npos) t.resize(at), l.resize(at);
  }
  while (!t.empty() && (t.back() == '.' || t.back() == '?' || t.back() == '!')) t.pop_back(), l.pop_back();
  auto unq = [](string s) {
    s = trim(s);
    if (s.size() > 1 && (s[0] == '"' || s[0] == '\'') && s.back() == s[0]) s = s.substr(1, s.size() - 2);
    return s;
  };
  auto starts = [&](std::initializer_list<const char *> ks, string &rest) {
    for (const char *k : ks)
      if (l.rfind(k, 0) == 0) return rest = trim(t.substr(strlen(k))), true;
    return false;
  };
  auto split = [&](const string &s, std::initializer_list<const char *> seps, string &a, string &b) {
    string ls = lower(s);
    for (const char *k : seps) {
      size_t at = ls.rfind(k);
      if (at != string::npos) return a = unq(s.substr(0, at)), b = unq(s.substr(at + strlen(k))), true;
    }
    return false;
  };
  string r, a, b;
  target.clear(), value.clear();
  if (starts({"scroll"}, r)) {
    string v = lower(r);
    op = "scroll", value = v.find("top") != string::npos ? "top" : v.find("bottom") != string::npos ? "bottom" : v.find("up") != string::npos ? "up" : "down";
    return true;
  }
  if (starts({"go back"}, r)) return op = "back", true;
  if (starts({"go forward"}, r)) return op = "forward", true;
  if (starts({"reload", "refresh"}, r)) return op = "reload", true;
  if (starts({"type ", "enter "}, r)) {
    op = "type";
    if (split(r, {" into ", " in the ", " in ", " on the "}, a, b)) return value = a, target = b, true;
    value = unq(r);
    for (auto &it : p.items)
      if (it.kind == "input" && !it.secret && !it.disabled) return target = std::to_string(it.id), true;
    return false;
  }
  if (starts({"fill in ", "fill out ", "fill "}, r) && split(r, {" with "}, a, b)) return op = "type", target = a, value = b, true;
  if (starts({"select ", "choose "}, r)) {
    op = "select";
    if (split(r, {" from ", " in "}, a, b)) return value = a, target = b, true;
    for (auto &it : p.items)
      for (auto &o : it.options)
        if (lower(o) == lower(unq(r))) return value = o, target = std::to_string(it.id), true;
    return false;
  }
  if (starts({"press enter", "hit enter", "submit"}, r)) {
    op = "enter";
    for (auto &it : p.items)
      if (it.kind == "input" && !it.secret && !it.disabled) return target = std::to_string(it.id), true;
    return false;
  }
  if (starts({"click on ", "click ", "press ", "tap ", "hit ", "follow ", "open ", "check ", "uncheck ", "toggle "}, r)) {
    op = "click", target = unq(r);
    return find_item(p, target) >= 0;
  }
  return false;
}

string brave_request(const string &text) {
  string w = trim(words(text));
  for (const char *p : {"please ", "can you ", "could you ", "dan "})
    if (w.rfind(p, 0) == 0) w = w.substr(strlen(p));
  for (const char *s : {"install the brave extension", "install brave extension", "add the brave extension", "set up the brave extension",
                        "setup the brave extension", "get the brave extension", "connect brave", "connect to brave", "connect the brave extension"})
    if (w == s) return "install";
  for (const char *s : {"pair brave", "pair with brave", "pair the brave extension", "pair brave extension"})
    if (w == s) return "pair";
  for (const char *s : {"unpair brave", "disconnect brave", "unpair the brave extension", "remove the brave extension"})
    if (w == s) return "unpair";
  for (const char *s : {"is brave connected", "brave status", "is the brave extension connected"})
    if (w == s) return "status";
  return "";
}

string write_extension(const string &dir) {
  static const char *const files[][2] = {
#include "brave_files.inc"
  };
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) return "Could not create " + dir + ".";
  for (auto &f : files) {
    std::ofstream o(dir + "/" + f[0], std::ios::binary | std::ios::trunc);
    o << f[1];
    if (!o) return "Could not write " + dir + "/" + f[0] + ".";
  }
  return "";
}

Brave::~Brave() { stop(); }

void Brave::load(const string &config_dir) {
  path_ = config_dir + "/brave";
  std::ifstream f(path_);
  string k, o;
  std::getline(f, k);
  std::getline(f, o);
  if (hexstr(k, 64)) key_ = from_hex(k), origin_ = o;
}

void Brave::save() {
  if (path_.empty()) return;
  if (key_.empty()) return (void)unlink(path_.c_str());
  string tmp = path_ + ".tmp";
  unlink(tmp.c_str());
  int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) return;
  string s = to_hex(key_) + "\n" + origin_ + "\n";
  bool ok = write(fd, s.data(), s.size()) == (ssize_t)s.size();
  close(fd);
  if (ok) rename(tmp.c_str(), path_.c_str());
  else unlink(tmp.c_str());
}

bool Brave::paired() {
  std::lock_guard<std::mutex> l(mu_);
  return !key_.empty();
}

bool Brave::connected() {
  std::lock_guard<std::mutex> l(mu_);
  return !key_.empty() && (pollers_ > 0 || time(nullptr) - seen_ < 20);
}

string Brave::pair() {
  static const char abc[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  string r = secure_bytes(8), c;
  for (unsigned char b : r) c += abc[b % 32];
  std::lock_guard<std::mutex> l(mu_);
  code_ = c, code_until_ = time(nullptr) + 300, fails_ = 0;
  return c.substr(0, 4) + "-" + c.substr(4);
}

void Brave::expire() {
  if (!on()) return;
  {
    std::lock_guard<std::mutex> l(mu_);
    if (!key_.empty() || (!code_.empty() && time(nullptr) <= code_until_)) return;
    code_.clear();
  }
  stop();
}

void Brave::unpair() {
  {
    std::lock_guard<std::mutex> l(mu_);
    key_.clear(), origin_.clear(), code_.clear(), seen_ = 0;
    save();
    cv_.notify_all();
  }
  stop();
}

string Brave::start() {
  if (on()) return "";
  int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return "Could not open a socket.";
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(kPort);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(fd, (sockaddr *)&a, sizeof a) != 0 || listen(fd, 8) != 0) {
    close(fd);
    return "Port " + std::to_string(kPort) + " is in use. Is another DAN window open?";
  }
  fd_ = fd;
  th_ = std::thread([this] { serve(); });
  return "";
}

void Brave::stop() {
  int fd = fd_.exchange(-1);
  if (fd < 0) return;
  {
    std::lock_guard<std::mutex> l(mu_);
    cv_.notify_all();
  }
  if (th_.joinable()) th_.join();
  close(fd);
  while (busy_ > 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

void Brave::serve() {
  while (on()) {
    pollfd p{fd_, POLLIN, 0};
    if (poll(&p, 1, 200) <= 0) continue;
    int c = accept4(fd_, nullptr, nullptr, SOCK_CLOEXEC);
    if (c < 0) continue;
    if (busy_ >= 6) {
      close(c);
      continue;
    }
    busy_++;
    std::thread([this, c] {
      conn(c);
      close(c);
      busy_--;
    }).detach();
  }
}

void Brave::conn(int c) {
  timeval tv{3, 0};
  setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  string in;
  char buf[8192];
  size_t head = string::npos, len = 0;
  time_t until = time(nullptr) + 5;
  while (time(nullptr) <= until && on()) {
    if (head != string::npos && in.size() >= head + len) break;
    ssize_t n = recv(c, buf, sizeof buf, 0);
    if (n <= 0) return;
    in.append(buf, n);
    if (in.size() > 300000) return;
    if (head == string::npos) {
      size_t e = in.find("\r\n\r\n");
      if (e == string::npos) {
        if (in.size() > 8192) return;
        continue;
      }
      head = e + 4;
      string h = lower(in.substr(0, e));
      size_t at = h.find("\r\ncontent-length:");
      if (at == string::npos) return;
      len = strtoul(h.c_str() + at + 17, nullptr, 10);
      if (len > 280000) return;
    }
  }
  if (head == string::npos || in.size() < head + len) return;
  string h = lower(in.substr(0, head));
  auto header = [&](const char *k) {
    string key = string("\r\n") + k + ":";
    size_t at = h.find(key);
    if (at == string::npos) return string();
    at += key.size();
    return trim(h.substr(at, h.find("\r\n", at) - at));
  };
  int status = 403;
  string out = "{}";
  if (h.rfind("post /dan http/1.1\r\n", 0) == 0 && header("host") == "127.0.0.1:" + std::to_string(kPort))
    out = handle(in.substr(head, len), header("origin"), status);
  string r = "HTTP/1.1 " + std::to_string(status) + (status == 200 ? " OK" : " Forbidden") +
             "\r\nContent-Type: application/json\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: " +
             std::to_string(out.size()) + "\r\n\r\n" + out;
  for (size_t s = 0; s < r.size();) {
    ssize_t n = send(c, r.data() + s, r.size() - s, MSG_NOSIGNAL);
    if (n <= 0) break;
    s += n;
  }
}

string Brave::handle(const string &body, const string &origin, int &status) {
  status = 403;
  if (!origin.empty() && !ext_origin(origin)) return "{}";
  json j = json::parse_no_throw(body);
  if (!j.is_object()) return "{}";
  string n = str(j, "n"), s = str(j, "s");
  if (!hexstr(n, 32) || !hexstr(s, 64)) return "{}";
  std::unique_lock<std::mutex> l(mu_);
  time_t now = time(nullptr);
  if (str(j, "op") == "pair") {
    if (code_.empty() || now > code_until_) return code_.clear(), "{}";
    if (!same_bytes(s, mac(code_, "dan-pair|" + n))) {
      if (++fails_ >= 5) code_.clear();
      return "{}";
    }
    string n2 = random_hex(16), key = secure_bytes(32), pad = hmac_sha256(code_, "dan-key|" + n + "|" + n2), k = key;
    for (size_t i = 0; i < 32; i++) k[i] ^= pad[i];
    k = to_hex(k);
    string sig = mac(code_, "dan-paired|" + n + "|" + n2 + "|" + k);
    key_ = key, origin_ = origin, code_.clear(), seen_ = 0;
    nonces_.clear();
    save();
    paired_now_ = true;
    cv_.notify_all();
    status = 200;
    return json::object({{"n", n2}, {"k", k}, {"s", sig}}).dump_safe();
  }
  if (key_.empty() || (!origin_.empty() && origin != origin_)) return "{}";
  if (!j.contains("t") || !j.at("t").is_number_integer()) return "{}";
  long long t = j.at("t").get<long long>();
  if (t < now - 60 || t > now + 60) return "{}";
  string b = str(j, "b");
  if (!same_bytes(s, mac(key_, "dan-req|" + n + "|" + std::to_string(t) + "|" + b))) return "{}";
  while (!nonces_.empty() && nonces_.front().first < now - 130) nonces_.pop_front();
  for (auto &x : nonces_)
    if (x.second == n) return "{}";
  if (nonces_.size() > 2000) return "{}";
  nonces_.push_back({now, n});
  seen_ = now;
  json m = json::parse_no_throw(b);
  if (str(m, "op") != "poll") return "{}";
  if (m.contains("result") && m.at("result").is_object() && !cmd_id_.empty() && sent_ && str(m.at("result"), "id") == cmd_id_) {
    reply_ = m.at("result").dump_safe();
    cv_.notify_all();
  }
  string key = key_;
  if (!flag(m, "hello") && on()) {
    pollers_++;
    cv_.wait_for(l, std::chrono::seconds(15), [&] { return (!cmd_.empty() && !sent_) || !on() || key_ != key; });
    pollers_--;
    if (key_ != key) return "{}";
    seen_ = time(nullptr);
  }
  json r = json::object();
  if (!cmd_.empty() && !sent_) {
    sent_ = true;
    r["cmd"] = json::parse_no_throw(cmd_);
  }
  string rb = r.dump_safe();
  status = 200;
  return json::object({{"b", rb}, {"s", mac(key, "dan-res|" + n + "|" + rb)}}).dump_safe();
}

string Brave::call(const string &cmd, string &error, const std::atomic<bool> *cancel, int secs) {
  json c = json::parse_no_throw(cmd);
  std::unique_lock<std::mutex> l(mu_);
  if (key_.empty()) return error = "Brave is not paired. /brave pair connects it.", "";
  auto live = [&] { return pollers_ > 0 || time(nullptr) - seen_ < 20; };
  for (int i = 0; i < 40 && !live() && on() && !(cancel && *cancel); i++) cv_.wait_for(l, std::chrono::milliseconds(100));
  if (!live()) return error = "Brave is not connected. Open Brave and check the DAN extension.", "";
  cmd_id_ = random_hex(8);
  c["id"] = cmd_id_;
  cmd_ = c.dump_safe();
  sent_ = false;
  reply_.clear();
  cv_.notify_all();
  auto end = std::chrono::steady_clock::now() + std::chrono::seconds(secs);
  while (reply_.empty() && on() && !key_.empty() && !(cancel && *cancel) && std::chrono::steady_clock::now() < end)
    cv_.wait_for(l, std::chrono::milliseconds(100));
  string r;
  r.swap(reply_);
  cmd_.clear(), cmd_id_.clear();
  if (r.empty()) error = cancel && *cancel ? "Stopped." : "Brave did not answer.";
  return r;
}
