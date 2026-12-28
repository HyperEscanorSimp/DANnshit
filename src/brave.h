#pragma once
#include <atomic>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct PageItem {
  int id = 0;
  std::string kind, label, value, href;
  std::vector<std::string> options;
  bool secret = false, disabled = false;
};

struct Page {
  int tab = 0;
  std::string snap, title, url, text, error;
  std::vector<PageItem> items;
};

// Hides card numbers in text from a page.
std::string scrub_cards(const std::string &s);
bool secret_field(const std::string &label);
Page parse_page(const std::string &json);
// A numbered listing of the page's elements.
std::string page_listing(const Page &p, size_t limit);
// The element `what` names by number or label, or -1.
int find_item(const Page &p, const std::string &what, const std::string &kind = "");
// 1 when a chat message asks to read the open page, 2 when it asks to use it, else 0.
int page_request(const std::string &text, bool follow_up);
// Reads a simple page action such as "click Sign in" or "type hello into Search".
bool page_guess(const Page &p, const std::string &text, std::string &op, std::string &target, std::string &value);
// The /brave arguments for a plain-text setup request, or "".
std::string brave_request(const std::string &text);
// Writes the extension's files into `dir`. Returns "" or an error.
std::string write_extension(const std::string &dir);

// A loopback-only link to the paired Brave extension. Off until paired.
class Brave {
 public:
  static constexpr int kPort = 47821;
  ~Brave();
  void load(const std::string &config_dir);
  std::string start();
  void stop();
  bool on() const { return fd_ >= 0; }
  bool paired();
  bool connected();
  // Starts a one-time pairing and returns its code.
  std::string pair();
  void unpair();
  // True once after a pairing finished.
  // Stops listening once an unused pairing code expires.
  void expire();
  bool just_paired() { return paired_now_.exchange(false); }
  // Sends a command and waits for the reply JSON. Returns "" with `error` on failure.
  std::string call(const std::string &cmd, std::string &error, const std::atomic<bool> *cancel = nullptr, int secs = 12);
  // Handles one request body. Exposed for tests.
  std::string handle(const std::string &body, const std::string &origin, int &status);

 private:
  void serve();
  void conn(int fd);
  void save();
  std::string path_, key_, origin_, code_;
  time_t code_until_ = 0, seen_ = 0;
  int fails_ = 0;
  std::atomic<int> fd_{-1}, busy_{0};
  std::atomic<bool> paired_now_{false};
  std::thread th_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::pair<time_t, std::string>> nonces_;
  std::string cmd_, cmd_id_, reply_;
  bool sent_ = false;
  int pollers_ = 0;
};
