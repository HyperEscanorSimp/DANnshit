#pragma once
#include <ctime>
#include <functional>
#include <string>
#include <vector>

struct HttpRequest {
  std::string method, path, auth, body;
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
// The IPv4 address of the Tailscale interface, or "".
std::string tailscale_address();

// Opt-in HTTP access to the app. Off by default.
class Remote {
 public:
  ~Remote();
  void load(const std::string &config_dir);
  void save() const;
  // Starts listening in `mode` ("local" or "tailscale"). Returns "" or an error.
  std::string start(const std::string &mode, int port);
  void stop();
  bool on() const { return fd_ >= 0; }
  std::string url() const;

  // Replaces the access key and signs out every browser.
  void set_key(const std::string &key);
  bool has_key() const { return !hash.empty(); }
  // Checks a key and returns a session token, or "" with `error`.
  std::string login(const std::string &key, time_t now, std::string &error, int &status);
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
  };
  std::string path_, host_;
  int fd_ = -1;
  std::vector<Conn> conns_;
  std::vector<std::string> sessions_;
  int failures_ = 0;
  time_t locked_until_ = 0;
};

extern const char *const kRemotePage;
