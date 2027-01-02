#include "voice.h"

#include "models.h"
#include "store.h"
#include "tools.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <initializer_list>
#include <iterator>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fstream>
#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

std::vector<VisionModel> voice_models(const std::string &data_dir) {
  std::vector<VisionModel> out;
  std::error_code ec;
  std::vector<fs::path> dirs;
  for (fs::directory_iterator it(data_dir + "/voice", ec), end; !ec && it != end; it.increment(ec))
    if (it->is_directory(ec)) dirs.push_back(it->path());
  std::sort(dirs.begin(), dirs.end());
  for (auto &d : dirs) {
    std::string m, p;
    for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) {
      std::string f = it->path().string();
      if (lower(it->path().extension().string()) != ".gguf") continue;
      (is_mmproj(f) ? p : m) = f;
    }
    if (!m.empty() && !p.empty()) out.push_back({m, p});
  }
  return out;
}

static bool named(const std::string &m, std::initializer_list<const char *> l) {
  std::string b = lower(base_name(m));
  for (auto x : l)
    if (b.find(x) != std::string::npos) return true;
  return false;
}

bool voice_listens(const std::string &m) { return !named(m, {"kokoro", "soprano", "tts", "phonon", "voca", "chatterbox"}); }
bool voice_speaks(const std::string &m) { return !named(m, {"asr", "voxtral", "ultravox", "whisper"}); }

VisionModel select_voice_model(const std::vector<VisionModel> &models, const std::string &selected,
                               const std::string &speaker, bool listen) {
  std::string cur = !listen && !speaker.empty() ? speaker : selected;
  VisionModel pick;
  for (const auto &m : models) {
    if (!(listen ? voice_listens(m.path) : voice_speaks(m.path))) continue;
    if (m.path == cur) return m;
    if (pick.path.empty()) pick = m;
  }
  return pick;
}

static void write_wav(const std::string &path, const std::string &pcm, uint32_t rate) {
  std::ofstream f(path, std::ios::binary);
  auto u32 = [&](uint32_t v) { f.write((const char *)&v, 4); };
  auto u16 = [&](uint16_t v) { f.write((const char *)&v, 2); };
  f.write("RIFF", 4), u32(36 + (uint32_t)pcm.size()), f.write("WAVEfmt ", 8);
  u32(16), u16(1), u16(1), u32(rate), u32(rate * 2), u16(2), u16(16);
  f.write("data", 4), u32((uint32_t)pcm.size());
  f.write(pcm.data(), (std::streamsize)pcm.size());
}

std::string record_audio(const std::string &out, const std::atomic<bool> &stop, bool *no_speech, int silence_ms) {
  if (no_speech) *no_speech = false;
  const int rate = 16000;
  std::string raw = out + ".raw";
  std::vector<std::string> cmd;
  std::string p;
  if (!(p = find_program("parecord")).empty())
    cmd = {p, "--raw", "--format=s16le", "--rate=16000", "--channels=1", "--latency-msec=50", raw};
  else if (!(p = find_program("pw-record")).empty())
    cmd = {p, "--format", "s16", "--rate", "16000", "--channels", "1", "--raw", raw};
  else if (!(p = find_program("arecord")).empty())
    cmd = {p, "-q", "-t", "raw", "-f", "S16_LE", "-r", "16000", "-c", "1", raw};
  else return "No audio recorder was found. Install pulseaudio-utils or alsa-utils.";
  std::remove(raw.c_str());
  std::atomic<int> pid{0};
  std::atomic<bool> ended{false};
  std::string log;
  std::thread t([&] {
    capture(cmd, log, &pid);
    ended = true;
  });
  std::string pcm;
  size_t seen = 0;
  double noise = 0;
  int windows = 0, quiet = 0;
  bool heard = false;
  const size_t win = rate / 10 * 2;  // 100 ms
  const int end_quiet = std::max(3, (silence_ms + 99) / 100);
  for (int ticks = 0; !stop && !ended && ticks < 600; ticks++) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::ifstream f(raw, std::ios::binary);
    if (!f) continue;
    f.seekg((std::streamoff)pcm.size());
    char buf[8192];
    while (f.read(buf, sizeof buf) || f.gcount() > 0) pcm.append(buf, (size_t)f.gcount());
    while (pcm.size() - seen >= win) {
      double sum = 0;
      for (size_t i = seen; i < seen + win; i += 2) {
        int16_t s = (int16_t)((unsigned char)pcm[i] | (unsigned char)pcm[i + 1] << 8);
        sum += (double)s * s;
      }
      seen += win;
      double rms = std::sqrt(sum / (win / 2));
      windows++;
      if (windows <= 3) {
        noise = std::max(noise, rms);
        continue;
      }
      double floor = std::max(300.0, std::min(noise, 1500.0) * 2.5);
      if (rms > floor) heard = true, quiet = 0;
      else if (heard) quiet++;
    }
    if (heard && quiet >= end_quiet) break;
    if (!heard && windows >= 100) break;
  }
  bool early = ended;
  for (int i = 0; i < 50 && !ended; i++) {
    int id = pid;
    if (id > 0) kill(id, SIGTERM);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  t.join();
  std::ifstream f(raw, std::ios::binary);
  pcm.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  f.close();
  std::remove(raw.c_str());
  if (early && pcm.empty()) return "Could not record from the microphone. " + trim(log);
  if (pcm.size() < (size_t)rate / 2) return "The recording was too short.";
  if (!heard && !stop) {
    if (no_speech) *no_speech = true;
    return "No speech was heard.";
  }
  pcm.resize(pcm.size() & ~(size_t)1);
  if (silence_ms < 1500 && heard && quiet >= end_quiet && quiet > 2)
    pcm.resize(std::min(pcm.size(), seen - (size_t)(quiet - 2) * win));
  write_wav(out, pcm, rate);
  return "";
}

size_t audio_cut(const float *pcm, size_t n, size_t from, int rate) {
  size_t most = (size_t)rate * 60, left = n - from;
  if (left <= most) return n;
  size_t pieces = (left + most - 1) / most;
  size_t aim = from + left / pieces, reach = std::min((size_t)rate * 8, from + most - aim);
  size_t win = std::max<size_t>(1, rate / 4), step = std::max<size_t>(1, rate / 20);
  size_t best = aim;
  double quiet = -1;
  for (size_t at = aim - reach; at + win <= aim + reach; at += step) {
    double e = 0;
    for (size_t i = at; i < at + win; i++) e += (double)pcm[i] * pcm[i];
    if (quiet < 0 || e < quiet) quiet = e, best = at + win / 2;
  }
  return best;
}

void join_transcript(std::string &text, const std::string &piece) {
  if (piece.empty()) return;
  // Chinese and Japanese put no space between sentences.
  auto wide = [](const std::string &s, size_t i) {
    unsigned char c = s[i];
    return c == 0xE3 || (c >= 0xE4 && c <= 0xE9) || (c == 0xEF && i + 1 < s.size() && (unsigned char)s[i + 1] >= 0xBC);
  };
  size_t last = text.size();
  while (last > 0 && ((unsigned char)text[last - 1] & 0xC0) == 0x80) last--;
  if (last > 0 && !(wide(text, last - 1) && wide(piece, 0))) text += ' ';
  text += piece;
}

std::string speakable(const std::string &text) {
  std::string o;
  for (size_t i = 0; i < text.size(); i++) {
    if (text.compare(i, 3, "```") == 0) {
      size_t e = text.find("```", i + 3);
      o += " code omitted. ";
      if (e == std::string::npos) break;
      i = e + 2;
      continue;
    }
    if (text.compare(i, 7, "http://") == 0 || text.compare(i, 8, "https://") == 0) {
      while (i + 1 < text.size() && !std::isspace((unsigned char)text[i + 1])) i++;
      o += "a link";
      continue;
    }
    char c = text[i];
    if (c == '*' || c == '`' || c == '#' || c == '|' || c == '_') c = ' ';
    if (c == '\n') {
      while (!o.empty() && o.back() == ' ') o.pop_back();
      if (!o.empty() && std::string(".!?,:;").find(o.back()) == std::string::npos) o += '.';
      c = ' ';
    }
    if (c == ' ' && (o.empty() || o.back() == ' ')) continue;
    o += c;
  }
  o = trim(o);
  if (o.size() > 600) {
    size_t cut = o.find_last_of(".!?", 600);
    if (cut == std::string::npos || cut < 200) cut = o.rfind(' ', 600);
    if (cut == std::string::npos) cut = 600;
    o.resize(cut + 1);
  }
  return trim(o);
}

std::string speech_chunk(const std::string &raw, size_t &from, bool finished) {
  std::string visible = visible_text(raw, !finished);
  size_t first = visible.find_first_not_of(" \n\t\r");
  if (first != std::string::npos && visible[first] == '{') return "";
  if (first != std::string::npos && visible[first] == '[') {
    size_t next = visible.find_first_not_of(" \n\t\r", first + 1);
    if (next == std::string::npos || visible[next] == '{' || visible[next] == '"') return "";
  }
  std::string text = speakable(visible);
  if (from >= text.size()) return "";
  size_t end = std::string::npos;
  for (size_t i = from; i < std::min(text.size(), from + 160); i++) {
    if (std::string(".!?").find(text[i]) != std::string::npos &&
        ((i + 1 < text.size() && std::isspace((unsigned char)text[i + 1])) || (finished && i + 1 == text.size()))) {
      end = i + 1;
      break;
    }
  }
  if (end == std::string::npos && text.size() - from >= 160) {
    end = text.rfind(' ', from + 160);
    if (end == std::string::npos || end <= from) end = std::string::npos;
  }
  if (end == std::string::npos && finished) end = text.size();
  if (end == std::string::npos) return "";
  std::string chunk = trim(text.substr(from, end - from));
  from = end;
  return chunk;
}

SpeechJob::~SpeechJob() {
  stop();
}

void SpeechJob::stop() {
  cancel();
  if (thread_.joinable()) thread_.join();
  if (!clip_.path.empty()) std::remove(clip_.path.c_str());
  clip_ = {};
  cancel_ = nullptr;
}

void SpeechJob::start(const std::string &path, std::function<std::string()> synthesize, std::function<void()> cancel) {
  clip_ = {path, "", false};
  cancel_ = std::move(cancel);
  done_ = false;
  thread_ = std::thread([this, synthesize = std::move(synthesize)] {
    clip_.error = synthesize();
    done_ = true;
  });
}

void SpeechJob::cancel() {
  if (!thread_.joinable() || clip_.canceled) return;
  clip_.canceled = true;
  cancel_();
}

bool SpeechJob::poll(SpeechClip &clip) {
  if (!thread_.joinable() || !done_) return false;
  thread_.join();
  clip = std::move(clip_);
  clip_ = {};
  cancel_ = nullptr;
  return true;
}

std::string Player::play(const std::string &file) {
  stop();
  std::string p = find_program("paplay");
  if (p.empty()) p = find_program("pw-play");
  if (p.empty()) p = find_program("aplay");
  if (p.empty()) return "No audio player was found. Install pulseaudio-utils or alsa-utils.";
  on_ = true;
  t_ = std::thread([this, p, file] {
    std::string out;
    capture({p, file}, out, &pid_);
    on_ = false;
  });
  return "";
}

void Player::stop() {
  if (!t_.joinable()) {
    std::lock_guard<std::mutex> l(mu_);
    armed_ = false;
    return;
  }
  {
    std::lock_guard<std::mutex> l(mu_);
    armed_ = false, quit_ = true;
  }
  cv_.notify_all();
  for (int i = 0; i < 50 && on_; i++) {
    int id = pid_;
    if (id > 0) kill(id, SIGTERM);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  t_.join();
}

double speech_length(const std::string &text) {
  double n = 0;
  for (unsigned char ch : text) n += std::isdigit(ch) ? 6 : (ch & 0xC0) == 0x80 ? 0 : ch >= 0xE0 ? 3 : 1;
  return n / 12 + 1;  // slower than most speech, so the buffer errs on the long side
}

bool speech_ready(double have, double spent, double expect) {
  if (have < 1.5 || spent <= 0) return false;
  double cost = spent / have * 1.15;  // seconds of work per second of audio, with room for slowdowns
  double left = std::max(expect - have, cost > 1 ? 1.0 : 0.0);
  return have >= std::max(0.0, cost - 1) * left + 0.5;
}

static std::vector<std::string> stream_cmd(int rate) {
#ifdef _WIN32
  (void)rate;
  return {};
#else
  std::string r = std::to_string(rate), p;
  if (!(p = find_program("paplay")).empty())
    return {p, "--raw", "--format=s16le", "--rate=" + r, "--channels=1", "--client-name=DAN"};
  if (!(p = find_program("pw-play")).empty()) return {p, "--raw", "--format", "s16", "--rate", r, "--channels", "1", "-"};
  if (!(p = find_program("aplay")).empty()) return {p, "-q", "-t", "raw", "-f", "S16_LE", "-r", r, "-c", "1", "-"};
  return {};
#endif
}

bool Player::arm() {
  stop();
  std::lock_guard<std::mutex> l(mu_);
  queue_.clear();
  fed_ = closed_ = quit_ = failed_ = false;
  armed_ = !stream_cmd(24000).empty();
  return armed_;
}

void Player::feed(const std::string &pcm, int rate) {
  {
    std::lock_guard<std::mutex> l(mu_);
    if (!armed_ || failed_) return;
    queue_ += pcm;
    if (!fed_) {
      fed_ = on_ = true;
      t_ = std::thread([this, cmd = stream_cmd(rate)] {
        stream(cmd);
        on_ = false;
      });
    }
  }
  cv_.notify_all();
}

bool Player::finish() {
  bool ok;
  {
    std::lock_guard<std::mutex> l(mu_);
    closed_ = true, armed_ = false;
    ok = fed_ && !failed_;
  }
  cv_.notify_all();
  return ok;
}

void Player::stream(std::vector<std::string> cmd) {
#ifdef _WIN32
  (void)cmd;
#else
  auto fail = [&] {
    std::lock_guard<std::mutex> l(mu_);
    failed_ = !quit_;
    queue_.clear();
  };
  int sv[2];
  if (cmd.empty() || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) return fail();
  std::vector<char *> argv;
  for (auto &a : cmd) argv.push_back(const_cast<char *>(a.c_str()));
  argv.push_back(nullptr);
  pid_t pid = fork();
  if (pid == 0) {
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    int null = open("/dev/null", O_WRONLY);
    dup2(sv[1], 0);
    dup2(null, 1);
    dup2(null, 2);
    execv(argv[0], argv.data());
    _exit(127);
  }
  close(sv[1]);
  if (pid < 0) {
    close(sv[0]);
    return fail();
  }
  pid_ = pid;
  int st = 0;
  bool gone = false;
  auto quitting = [&] {
    std::lock_guard<std::mutex> l(mu_);
    return quit_;
  };
  for (;;) {
    std::string chunk;
    {
      std::unique_lock<std::mutex> l(mu_);
      while (queue_.empty() && !closed_ && !quit_) {
        if (waitpid(pid, &st, WNOHANG) == pid) {
          gone = true;
          break;
        }
        cv_.wait_for(l, std::chrono::milliseconds(200));
      }
      if (gone || quit_ || queue_.empty()) break;
      chunk.swap(queue_);
    }
    for (size_t at = 0; at < chunk.size() && !quitting();) {
      ssize_t n = send(sv[0], chunk.data() + at, chunk.size() - at, MSG_NOSIGNAL | MSG_DONTWAIT);
      if (n > 0) at += (size_t)n;
      else if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
        pollfd f{sv[0], POLLOUT, 0};
        poll(&f, 1, 50);
      } else break;
    }
    if (waitpid(pid, &st, WNOHANG) == pid) {
      gone = true;
      break;
    }
  }
  close(sv[0]);
  while (!gone && waitpid(pid, &st, WNOHANG) == 0) {
    if (quitting()) kill(pid, SIGTERM);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  pid_ = 0;
  if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) fail();
#endif
}
