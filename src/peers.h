#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct Peer {
  std::string addr;  // IPv4
  int port = 8766;
  std::string name;
  bool up = false;
  bool busy = false;
};

struct Link {
  std::string iface, addr;
  uint32_t mask = 0;
};

// Wired network interfaces with an IPv4 address.
std::vector<Link> wired_links();
// ChaCha20 stream cipher (RFC 8439).
std::string chacha20(const std::string &key, const std::string &nonce, uint32_t counter, const std::string &data);
// Encrypts and authenticates a message.
std::string seal(const std::string &key, const std::string &plain);
bool unseal(const std::string &key, const std::string &box, std::string &plain);
// Sends one request to a peer and waits for its reply.
bool peer_call(const std::string &key, const std::string &addr, int port, const std::string &req, std::string &reply,
               std::string &error, int timeout_ms = 5000);

// Encrypted links between DAN instances that share an access code. Off by default.
class Peers {
 public:
  ~Peers();
  void load(const std::string &config_dir);
  void save() const;
  void set_code(const std::string &code);
  bool has_code() const { return key.size() == 32; }
  // mode is "tailscale", "wired", "local" or a wired interface name.
  std::string start(const std::string &mode, int port);
  void stop();
  bool on() const { return fd_ >= 0; }
  std::string address() const { return host_ + ":" + std::to_string(port); }
  bool allowed(const std::string &addr) const;
  std::vector<int> fds() const;
  void poll(const std::function<std::string(const std::string &req, const std::string &from)> &handler);

  // Runs `work` on a background thread and `done` later on the caller's thread from finish().
  void async(std::function<void()> work, std::function<void()> done);
  void finish();
  // Looks for other instances on this link.
  void discover(std::function<void(int)> done);
  bool discovering = false;
  Peer *find(const std::string &which);
  void remember(const Peer &p);

  std::string mode = "off", key, name;
  int port = 8766;
  std::vector<Peer> list;

 private:
  struct Conn {
    int fd;
    std::string in, out, cn, sn, from;
    size_t sent = 0;
    time_t since;
  };
  void worker_loop();
  std::string path_, host_;
  uint32_t mask_ = 0;
  int fd_ = -1, udp_ = -1;
  std::vector<Conn> conns_;
  int failures_ = 0;
  time_t locked_until_ = 0;

  std::thread worker_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::pair<std::function<void()>, std::function<void()>>> todo_;
  std::vector<std::function<void()>> ready_;
  bool quit_ = false;
};

// Reads the subtasks a model listed, one per line.
std::vector<std::string> parse_subtasks(const std::string &text);
bool asks_split(const std::string &text);
