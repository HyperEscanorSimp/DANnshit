#pragma once
#include <atomic>
#include <ctime>
#include <functional>
#include <string>
#include <vector>

struct HttpRequest {
  std::string method, path, auth, body, peer;
};

struct HttpReply {
  int status = 200;
  std::string type = "application/json";
  std::string body;
};

// A random hex string with `bytes` bytes of entropy.
std::string random_hex(size_t bytes);
// Salted PBKDF2-SHA256 hash of a key.
std::string hash_key(const std::string &key, int rounds = 100000);
bool check_key(const std::string &key, const std::string &stored);
// Hex SHA-256 of a file, or "" if it cannot be read or `stop` is set.
std::string file_sha256(const std::string &path, const std::atomic<bool> *stop = nullptr);
std::string hmac_sha256(const std::string &key, const std::string &msg);
std::string derive_key(const std::string &code, const std::string &salt, int rounds);
std::string secure_bytes(size_t n);
bool same_bytes(const std::string &a, const std::string &b);
std::string to_hex(const std::string &s);
std::string from_hex(const std::string &s);
// The IPv4 address of the Tailscale interface, or "".
std::string tailscale_address();

// Opt-in HTTP access to the app. Off by default.
class Remote {
 public:
  ~Remote();
  void load(const std::string &config_dir, const std::string &data_dir = "");
  void save() const;
  // Starts listening in `mode` ("local" or "tailscale"). Returns "" or an error.
  std::string start(const std::string &mode, int port);
  void stop();
  bool on() const { return fd_ >= 0; }
  std::string url() const;

  // Replaces the access key and signs out every browser.
  void set_key(const std::string &key);
  bool has_key() const { return !hash.empty(); }
  // Whether `text` contains the access key, checked for a few likely words.
  bool contains_key(const std::string &text) const;
  // Checks a key and returns a session token, or "" with `error`.
  std::string login(const std::string &key, time_t now, std::string &error, int &status, const std::string &peer = "");
  // The most recent sign-in attempts, newest last.
  std::vector<std::string> sign_ins(size_t n) const;
  void clear_sign_ins();
  bool authorized(const std::string &auth) const;
  void logout(const std::string &auth);

  // Serves ready connections without blocking.
  void poll(const std::function<HttpReply(const HttpRequest &)> &handler);
  std::vector<int> fds() const;

  std::string mode = "off";
  int port = 8765;
  std::string hash;

 private:
  struct Conn {
    int fd;
    std::string in, out;
    size_t sent = 0;
    time_t since;
    std::string peer;
  };
  void log_sign_in(time_t now, const std::string &peer, bool ok);
  std::string path_, log_, host_, seen_;  // seen_ is an in-memory digest of a key used this session
  int fd_ = -1;
  std::vector<Conn> conns_;
  std::vector<std::string> sessions_;
  int failures_ = 0;
  time_t locked_until_ = 0;
};

extern const char *const kRemotePage;
