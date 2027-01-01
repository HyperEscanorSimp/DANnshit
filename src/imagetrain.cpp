#include "imagetrain.h"

#include "chat.h"
#include "json.h"
#include "llm.h"
#include "models.h"
#include "store.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <thread>

using std::string;
using json = common_json;
namespace fs = std::filesystem;

namespace {

const char *const kTrainerRepo = "https://github.com/kohya-ss/sd-scripts";
const char *const kTrainerTag = "v0.13.1";
const char *const kTorchIndex = "https://download.pytorch.org/whl/cu124";

string low(string s) {
  for (char &c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

string strip(const string &s) {
  size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == string::npos ? "" : s.substr(a, b - a + 1);
}

string extension(const string &p) {
  string e = low(fs::path(p).extension().string());
  return e.empty() ? e : e.substr(1);
}

bool picture(const string &ext) { return ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "webp"; }

string read_file(const string &p, size_t most) {
  std::ifstream f(p, std::ios::binary);
  std::error_code ec;
  auto size = fs::file_size(p, ec);
  if (!f || ec || size > most) return "";
  std::ostringstream o;
  o << f.rdbuf();
  return o.str();
}

bool write_file(const string &p, const string &text) {
  std::ofstream f(p, std::ios::binary);
  f << text;
  f.close();
  return f.good();
}

// ---------- Embedded metadata ----------

// Numbers in a picture file; reads past the end give 0.
uint32_t number(const string &s, size_t at, int bytes, bool little) {
  if (at > s.size() || s.size() - at < (size_t)bytes) return 0;
  uint32_t v = 0;
  for (int i = 0; i < bytes; i++) v |= (uint32_t)(unsigned char)s[at + i] << 8 * (little ? i : bytes - 1 - i);
  return v;
}

void utf8(string &o, uint32_t c) {
  if (c < 0x80) o += (char)c;
  else if (c < 0x800) o += (char)(0xC0 | c >> 6), o += (char)(0x80 | (c & 63));
  else if (c < 0x10000) o += (char)(0xE0 | c >> 12), o += (char)(0x80 | (c >> 6 & 63)), o += (char)(0x80 | (c & 63));
  else o += (char)(0xF0 | c >> 18), o += (char)(0x80 | (c >> 12 & 63)), o += (char)(0x80 | (c >> 6 & 63)), o += (char)(0x80 | (c & 63));
}

string utf16(const string &s, bool little) {
  string o;
  for (size_t i = 0; i + 1 < s.size(); i += 2) {
    uint32_t c = number(s, i, 2, little);
    if (!c) break;
    if (c >= 0xD800 && c < 0xDC00 && i + 3 < s.size()) c = 0x10000 + ((c - 0xD800) << 10) + (number(s, i += 2, 2, little) - 0xDC00);
    utf8(o, c);
  }
  return o;
}

struct Meta {
  std::vector<string> keywords;  // each one is a whole tag
  std::vector<std::pair<int, string>> texts;  // free text by preference, lowest first
  void text(int rank, string t) {
    t = strip(t.substr(0, t.find('\0')));
    // Generator settings are not a description: drop the negative prompt and the JSON some tools store.
    for (const char *cut : {"Negative prompt:", "\nSteps:"}) t = strip(t.substr(0, t.find(cut)));
    if (!t.empty() && t[0] != '{') texts.push_back({rank, t});
  }
};

void read_tiff(const string &t, Meta &m) {
  if (t.size() < 8 || (t.compare(0, 2, "II") != 0 && t.compare(0, 2, "MM") != 0)) return;
  const bool le = t[0] == 'I';
  std::vector<uint32_t> dirs{number(t, 4, 4, le)};
  for (size_t d = 0; d < dirs.size() && d < 2; d++) {
    uint32_t at = dirs[d], n = number(t, at, 2, le);
    for (uint32_t i = 0; i < n && i < 512; i++) {
      size_t e = at + 2 + (size_t)i * 12;
      uint32_t tag = number(t, e, 2, le), type = number(t, e + 2, 2, le), count = number(t, e + 4, 4, le);
      if (tag == 0x8769) {
        dirs.push_back(number(t, e + 8, 4, le));
        continue;
      }
      if ((type != 1 && type != 2 && type != 7) || count > t.size()) continue;
      size_t from = count <= 4 ? e + 8 : number(t, e + 8, 4, le);
      if (from > t.size() || t.size() - from < count) continue;
      string v = t.substr(from, count);
      if (tag == 0x9C9E) {  // Windows "Tags"
        std::istringstream in(utf16(v, true));
        for (string k; std::getline(in, k, ';');) m.keywords.push_back(k);
      } else if (tag == 0x010E) m.text(5, v);
      else if (tag == 0x9C9C || tag == 0x9C9F) m.text(6, utf16(v, true));
      else if (tag == 0x9286 && v.size() > 8) {
        if (v.compare(0, 7, "UNICODE") == 0) {
          string u = v.substr(8);
          // Writers disagree on the byte order, so look where the zero bytes of Latin text fall.
          m.text(4, utf16(u, u.size() > 1 && u[1] == '\0'));
        } else m.text(4, v.substr(8));
      }
    }
  }
}

string unescape_xml(string s) {
  for (auto &[from, to] : std::initializer_list<std::pair<const char *, const char *>>{
           {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&amp;", "&"}}) {
    string f = from;
    for (size_t at = s.find(f); at != string::npos; at = s.find(f, at + 1)) s.replace(at, f.size(), to);
  }
  return s;
}

void read_xmp(const string &x, Meta &m) {
  for (const char *field : {"dc:subject", "dc:description"}) {
    size_t at = x.find(string("<") + field), end = x.find(string("</") + field);
    if (at == string::npos || end == string::npos) continue;
    for (size_t li = x.find("<rdf:li", at); li < end; li = x.find("<rdf:li", li + 1)) {
      size_t open = x.find('>', li), close = x.find("</rdf:li>", li);
      if (open == string::npos || close == string::npos || close <= open) break;
      string v = unescape_xml(x.substr(open + 1, close - open - 1));
      if (string(field) == "dc:subject") m.keywords.push_back(v);
      else m.text(7, v);
    }
  }
}

void read_png(const string &s, Meta &m) {
  for (size_t at = 8; at + 12 <= s.size();) {
    size_t n = number(s, at, 4, false);
    if (n > s.size() - at - 12) break;
    string type = s.substr(at + 4, 4), data = s.substr(at + 8, n);
    at += 12 + n;
    if (type == "eXIf") read_tiff(data, m);
    if (type != "tEXt" && type != "iTXt") continue;  // compressed text is not read
    size_t z = data.find('\0');
    if (z == string::npos) continue;
    string key = low(data.substr(0, z)), value;
    if (type == "tEXt") {
      for (unsigned char c : data.substr(z + 1)) utf8(value, c);  // Latin-1
      // Many tools write UTF-8 here anyway.
      if (value.find("\xC3\x83") != string::npos || value.find("\xC3\xA2") != string::npos) value = data.substr(z + 1);
    } else {
      if (z + 2 >= data.size() || data[z + 1]) continue;
      size_t lang = data.find('\0', z + 3), trans = lang == string::npos ? lang : data.find('\0', lang + 1);
      if (trans == string::npos) continue;
      value = data.substr(trans + 1);
    }
    if (key == "xml:com.adobe.xmp") read_xmp(value, m);
    else if (key == "tags" || key == "keywords") m.text(0, value);
    else if (key == "description") m.text(1, value);
    else if (key == "parameters" || key == "prompt") m.text(2, value);
    else if (key == "comment") m.text(3, value);
  }
}

void read_jpeg(const string &s, Meta &m) {
  static const string exif("Exif\0\0", 6), xmp("http://ns.adobe.com/xap/1.0/\0", 29);
  for (size_t at = 2; at + 4 <= s.size() && (unsigned char)s[at] == 0xFF;) {
    unsigned char marker = s[at + 1];
    if (marker == 0xFF) {
      at++;
      continue;
    }
    if (marker == 0xDA || marker == 0xD9) break;
    size_t n = number(s, at + 2, 2, false);
    if (n < 2 || n > s.size() - at - 2) break;
    string data = s.substr(at + 4, n - 2);
    at += 2 + n;
    if (marker == 0xE1 && data.compare(0, exif.size(), exif) == 0) read_tiff(data.substr(exif.size()), m);
    else if (marker == 0xE1 && data.compare(0, xmp.size(), xmp) == 0) read_xmp(data.substr(xmp.size()), m);
    else if (marker == 0xFE) m.text(8, data);
    else if (marker == 0xED)  // IPTC keywords
      for (size_t k = data.find("\x1C\x02\x19"); k != string::npos; k = data.find("\x1C\x02\x19", k + 3)) {
        size_t len = number(data, k + 3, 2, false);
        if (len && len < 256 && k + 5 + len <= data.size()) m.keywords.push_back(data.substr(k + 5, len));
      }
  }
}

void read_webp(const string &s, Meta &m) {
  for (size_t at = 12; at + 8 <= s.size();) {
    size_t n = number(s, at + 4, 4, true);
    if (n > s.size() - at - 8) break;
    string type = s.substr(at, 4), data = s.substr(at + 8, n);
    at += 8 + n + (n & 1);
    if (type == "EXIF") read_tiff(data.compare(0, 4, "Exif") == 0 && data.size() > 6 ? data.substr(6) : data, m);
    else if (type == "XMP ") read_xmp(data, m);
  }
}

// One tag as it appears in a caption: underscores become spaces, except in faces such as ^_^.
string clean_tag(string t) {
  for (char &c : t)
    if ((unsigned char)c < 32) c = ' ';
  if (t.size() > 3)
    for (char &c : t)
      if (c == '_') c = ' ';
  return strip(t);
}

string join_tags(const std::vector<string> &tags) {
  string o;
  std::set<string> seen;
  for (auto &raw : tags) {
    string t = clean_tag(raw);
    if (!t.empty() && seen.insert(low(t)).second) o += (o.empty() ? "" : ", ") + t;
  }
  return o;
}

// The picture's name with .txt for its extension. (The Windows filesystem library has no replace_extension.)
string txt_beside(const string &image) { return image.substr(0, image.size() - extension(image).size()) + "txt"; }

string sidecar_caption(const string &path) {
  for (const string &p : {txt_beside(path), path + ".txt"}) {
    string c = booru_caption(read_file(p, 1 << 20));
    if (!c.empty()) return c;
  }
  return "";
}

// The caption file for a picture, with the trigger word first.
bool write_caption(const string &image, const string &trigger, const string &caption) {
  return write_file(txt_beside(image), trigger.empty() ? caption : trigger + ", " + caption);
}

// ---------- Running programs ----------

// The app's process runners need a full path, so look the program up.
string program(const string &name) {
  const char *path = std::getenv("PATH");
#ifdef _WIN32
  const char sep = ';';
  const string file = name + ".exe";
#else
  const char sep = ':';
  const string &file = name;
#endif
  std::istringstream in(path ? path : "/usr/local/bin:/usr/bin:/bin");
  std::error_code ec;
  for (string dir; std::getline(in, dir, sep);) {
    fs::path p = fs::path(dir) / file;
    if (!dir.empty() && fs::is_regular_file(p, ec)) return p.string();
  }
  return name;
}

// The last lines a program printed, for error messages.
string tail(const string &log) {
  std::vector<string> lines;
  std::istringstream in(log);
  for (string l; std::getline(in, l);) {
    l = strip(l.substr(l.find_last_of('\r', l.size() > 1 ? l.size() - 2 : 0) + 1));
    if (!l.empty()) lines.push_back(l.substr(0, 300));
  }
  string o;
  for (size_t i = lines.size() > 4 ? lines.size() - 4 : 0; i < lines.size(); i++) o += "\n" + lines[i];
  return o;
}

bool runs(const std::vector<string> &args, std::atomic<int> *pid) {
  std::vector<string> full = args;
  full[0] = program(full[0]);
  string out;
  return capture(full, out, pid) == 0;
}

string trainer_dir(const string &data_dir) { return data_dir + "/image-trainer"; }

string venv_python(const string &data_dir) {
#ifdef _WIN32
  return trainer_dir(data_dir) + "/venv/Scripts/python.exe";
#else
  return trainer_dir(data_dir) + "/venv/bin/python";
#endif
}

// A file in `dir` whose name matches, for the text encoders and autoencoder Flux needs.
string find_part(const fs::path &dir, const std::vector<string> &names) {
  std::error_code ec;
  std::vector<string> found;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    string n = low(it->path().filename().string());
    if (extension(n) != "safetensors") continue;
    for (auto &want : names)
      if (want == "ae" ? n == "ae.safetensors" : n.find(want) != string::npos) found.push_back(it->path().string());
  }
  std::sort(found.begin(), found.end());
  return found.empty() ? "" : found[0];
}

// A TOML literal string cannot hold a quote, so use a basic string.
string toml(const string &s) {
  string o = "\"";
  for (char c : s) {
    if (c == '\\' || c == '"') o += '\\';
    o += c;
  }
  return o + "\"";
}

}  // namespace

string booru_caption(const string &raw) {
  string text = strip(raw);
  // Comma separated tags may contain spaces; without separators, booru tags are split by spaces.
  bool listed = text.find_first_of(",;\n") != string::npos;
  std::vector<string> tags;
  string cur;
  for (char c : text) {
    if (listed ? (c == ',' || c == ';' || c == '\n') : (c == ' ' || c == '\t')) tags.push_back(cur), cur.clear();
    else cur += c;
  }
  tags.push_back(cur);
  return join_tags(tags);
}

string image_tags(const string &path) {
  string s = read_file(path, 64u << 20);
  Meta m;
  if (s.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0) read_png(s, m);
  else if (s.compare(0, 2, "\xFF\xD8") == 0) read_jpeg(s, m);
  else if (s.size() > 12 && s.compare(0, 4, "RIFF") == 0 && s.compare(8, 4, "WEBP") == 0) read_webp(s, m);
  string k = join_tags(m.keywords);
  if (!k.empty() || m.texts.empty()) return k;
  std::stable_sort(m.texts.begin(), m.texts.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
  return booru_caption(m.texts[0].second);
}

int count_images(const string &set_dir) {
  std::error_code ec;
  int n = 0;
  for (fs::directory_iterator it(set_dir + "/images", ec), end; !ec && it != end; it.increment(ec))
    n += picture(extension(it->path().string()));
  return n;
}

ImageImport add_images(const string &source, const string &set_dir, const string &trigger, const std::atomic<bool> &cancel) {
  ImageImport r;
  std::error_code ec;
  std::vector<string> files;
  if (fs::is_regular_file(source, ec)) files.push_back(source);
  else if (fs::is_directory(source, ec)) {
    for (fs::recursive_directory_iterator it(source, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
      if (it->is_regular_file(ec) && picture(extension(it->path().string()))) files.push_back(it->path().string());
  } else return r.error = "No such file or folder: " + source, r;
  std::sort(files.begin(), files.end());
  fs::create_directories(set_dir + "/images", ec);
  for (auto &f : files) {
    if (cancel) break;
    if (!picture(extension(f))) continue;
    string caption = image_tags(f);
    if (caption.empty()) caption = sidecar_caption(f);
    if (caption.empty()) {
      r.untagged++;
      continue;
    }
    // Named by size and contents' hash, so adding a folder again does not repeat pictures.
    string data = read_file(f, 64u << 20);
    if (data.empty()) continue;
    string to = set_dir + "/images/" + std::to_string(data.size()) + "-" + std::to_string(std::hash<string>{}(data)) + "." + extension(f);
    bool had = fs::exists(to, ec);
    if (!write_file(to, data) || !write_caption(to, trigger, caption)) return r.error = "Could not save the pictures.", r;
    r.added += !had;
  }
  if (!r.added && !count_images(set_dir)) r.error = "No pictures with descriptive tags were found in " + source + ".";
  return r;
}

// ---------- Booru scraper ----------

static string host_of(const string &link) {
  if (link.compare(0, 8, "https://") != 0) return "";
  return low(link.substr(8, link.find_first_of("/?#", 8) - 8));
}

static string query_value(const string &link, const string &key) {
  size_t q = link.find('?');
  while (q != string::npos) {
    size_t from = q + 1;
    q = link.find('&', from);
    string pair = link.substr(from, q == string::npos ? q : q - from);
    pair = pair.substr(0, pair.find('#'));
    if (pair.compare(0, key.size() + 1, key + "=") == 0) return pair.substr(key.size() + 1);
  }
  return "";
}

static bool danbooru(const string &host) { return host.find("donmai.us") != string::npos; }
static bool moebooru(const string &host) { return host == "yande.re" || host.find("konachan.") != string::npos; }

string booru_api(const string &link, int page) {
  string host = host_of(link);
  if (host.empty() || host.find('@') != string::npos) return "";
  string tags = query_value(link, "tags"), base = "https://" + host;
  if (danbooru(host)) return base + "/posts.json?limit=100&page=" + std::to_string(page + 1) + "&tags=" + tags;
  if (moebooru(host)) return base + "/post.json?limit=100&page=" + std::to_string(page + 1) + "&tags=" + tags;
  // Gelbooru and the sites built like it, such as safebooru.org.
  string url = base + "/index.php?page=dapi&s=post&q=index&json=1&limit=100&pid=" + std::to_string(page) + "&tags=" + tags;
  for (const char *key : {"api_key", "user_id"}) {
    string v = query_value(link, key);
    if (!v.empty()) url += string("&") + key + "=" + v;
  }
  return url;
}

std::vector<BooruPost> booru_posts(const string &reply, const string &link, int *seen) {
  std::vector<BooruPost> out;
  if (seen) *seen = 0;
  json j = json::parse_no_throw(reply);
  if (j.is_object() && j.contains("post")) j = json(j["post"]);
  if (!j.is_array()) return out;
  if (seen) *seen = (int)j.size();
  const string host = host_of(link);
  for (size_t i = 0; i < j.size(); i++) {
    const json &p = j[i];
    if (!p.is_object()) continue;
    auto text = [&](const char *key) { return p.contains(key) && p[key].is_string() ? p[key].get<string>() : string(); };
    // Only general-rated pictures. "s" means safe on Moebooru but sensitive on Danbooru.
    string rating = text("rating");
    if (rating != "g" && rating != "general" && rating != "safe" && !(rating == "s" && moebooru(host))) continue;
    string tags = danbooru(host) ? text("tag_string") : text("tags");
    // Never collect sexualised depictions of children, whatever they are rated.
    std::istringstream words(low(tags));
    bool banned = false;
    for (string w; words >> w;)
      banned |= w.find("loli") == 0 || w.find("shota") == 0 || w.find("toddlercon") == 0 || w == "child_on_child";
    if (banned) continue;
    BooruPost b;
    b.url = text("file_url");
    if (b.url.compare(0, 2, "//") == 0) b.url = "https:" + b.url;
    b.ext = extension(b.url.substr(0, b.url.find('?')));
    if (b.url.compare(0, 8, "https://") != 0 || !picture(b.ext)) continue;
    if (p.contains("id")) b.id = p["id"].is_string() ? p["id"].get<string>() : p["id"].dump();
    if (b.id.empty() || b.id.find_first_not_of("0123456789") != string::npos) continue;
    std::vector<string> list;
    std::istringstream in(unescape_xml(tags));
    for (string w; in >> w;) list.push_back(w);
    b.caption = join_tags(list);
    if (!b.caption.empty()) out.push_back(b);
  }
  return out;
}

ImageImport scrape_images(const string &link, const string &set_dir, const string &trigger, int most, std::atomic<int> *pid,
                          const std::atomic<bool> &cancel) {
  ImageImport r;
  if (booru_api(link, 0).empty()) return r.error = "Give an https booru search link, such as https://safebooru.org/index.php?page=post&s=list&tags=cloud", r;
  std::error_code ec;
  fs::create_directories(set_dir + "/images", ec);
  const string host = host_of(link);
  const string curl = program("curl");
  auto fetch = [&](const string &url) {
    return std::vector<string>{curl, "-sSfL", "--proto", "=https", "--max-time", "120", "--max-filesize", "30000000", "-A", "DAN/1.0", url};
  };
  for (int page = 0; page < 50 && r.added < most && !cancel; page++) {
    string reply;
    if (capture(fetch(booru_api(link, page)), reply, pid) != 0) {
      if (!page) r.error = "Could not read the search from " + host + "." + tail(reply);
      break;
    }
    int seen = 0;
    auto posts = booru_posts(reply, link, &seen);
    if (!seen) break;
    for (auto &p : posts) {
      if (r.added >= most || cancel) break;
      string to = set_dir + "/images/" + host + "-" + p.id + "." + p.ext;
      if (fs::exists(to, ec)) continue;
      auto args = fetch(p.url);
      args.insert(args.end(), {"-o", to + ".part"});
      string log;
      if (capture(args, log, pid) == 0 && (fs::rename(to + ".part", to, ec), !ec)) {
        if (write_caption(to, trigger, p.caption)) r.added++;
        else fs::remove(to, ec);
      }
      fs::remove(to + ".part", ec);
      std::this_thread::sleep_for(std::chrono::milliseconds(500));  // be gentle with the site
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
  }
  if (!r.added && r.error.empty() && !cancel)
    r.error = "No new general-rated tagged pictures were found. Gelbooru itself also needs &api_key=...&user_id=... in the link.";
  return r;
}

// ---------- Training ----------

string image_model_family(const string &model, string &why) {
  why.clear();
  if (extension(model) != "safetensors") {
    why = "Training needs the full .safetensors checkpoint of an image model; .gguf and other formats cannot be trained.";
    return "";
  }
  std::ifstream f(model, std::ios::binary);
  char size[8];
  string head;
  if (f.read(size, 8)) {
    uint64_t n = 0;
    for (int i = 0; i < 8; i++) n |= (uint64_t)(unsigned char)size[i] << 8 * i;
    if (n && n < (64u << 20)) {
      head.resize((size_t)n);
      if (!f.read(&head[0], (std::streamsize)n)) head.clear();
    }
  }
  auto has = [&](const char *key) { return head.find(key) != string::npos; };
  if (head.empty()) why = "Could not read " + model + ".";
  else if (has("\"lora_")) why = "That file is a LoRA, not a model.";
  else if (has("conditioner.embedders.1.")) return "sdxl";
  else if (has("cond_stage_model.transformer.")) return "sd15";
  else if (has("double_blocks.0.") && has("vector_in.") && !has("distilled_guidance_layer") && !has("double_stream_modulation") &&
           !has("individual_token_refiner"))
    return "flux";
  else why = "Training supports SD 1.5, SDXL and Flux.1 checkpoints. That model is a different kind.";
  return "";
}

bool image_trainer_ready(const string &data_dir) {
  std::error_code ec;
  return fs::exists(trainer_dir(data_dir) + "/ready", ec) && fs::exists(venv_python(data_dir), ec);
}

string install_image_trainer(const string &data_dir, std::atomic<int> *pid, const std::atomic<bool> &cancel) {
  if (!runs({"nvidia-smi", "-L"}, pid)) return "Image training needs an NVIDIA GPU with its driver (nvidia-smi was not found).";
  if (!runs({"git", "--version"}, pid)) return "Install Git first.";
  string python;
  for (const char *p : {"python3.11", "python3.10", "python3.12", "python3", "python"})
    if (runs({p, "-c", "import sys, venv, ensurepip; sys.exit(sys.version_info < (3, 10))"}, pid)) {
      python = program(p);
      break;
    }
  if (python.empty()) return "Install Python 3.10 or newer, with venv, first.";
  const string dir = trainer_dir(data_dir), src = dir + "/sd-scripts", py = venv_python(data_dir);
  std::error_code ec;
  fs::remove_all(dir, ec);  // start over after a failed or partial install
  fs::create_directories(dir, ec);
  auto step = [&](const std::vector<string> &args, const string &what) -> string {
    if (cancel) return "Stopped.";
    string log;
    return capture(args, log, pid) == 0 ? "" : what + " failed." + tail(log);
  };
  string err = step({program("git"), "clone", "--depth", "1", "--branch", kTrainerTag, kTrainerRepo, src}, "Downloading the trainer");
  if (err.empty()) err = step({python, "-m", "venv", dir + "/venv"}, "Creating the Python environment");
  if (err.empty())
    err = step({py, "-m", "pip", "install", "torch==2.6.0", "torchvision==0.21.0", "--index-url", kTorchIndex}, "Installing PyTorch");
  if (!err.empty()) return err;
  // "-e ." only works from inside the checkout, and the scripts find their library there anyway.
  std::istringstream in(read_file(src + "/requirements.txt", 1 << 20));
  string req;
  for (string line; std::getline(in, line);)
    if (strip(line).rfind("-e", 0) != 0) req += line + "\n";
  if (req.empty() || !write_file(dir + "/requirements.txt", req)) return "The trainer download is incomplete.";
  err = step({py, "-m", "pip", "install", "-r", dir + "/requirements.txt"}, "Installing the trainer's packages");
  if (err.empty()) err = step({py, "-c", "import torch, sys; sys.exit(not torch.cuda.is_available())"}, "Finding the GPU from PyTorch");
  if (err.empty() && !write_file(dir + "/ready", kTrainerTag)) err = "Could not finish the install.";
  return err;
}

string train_image_lora(const string &data_dir, const string &set_dir, const string &model, const string &out, int steps,
                        std::atomic<int> *pid, const std::atomic<bool> &cancel, GenProgress &progress) {
  string why, family = image_model_family(model, why);
  if (family.empty()) return why;
  if (!image_trainer_ready(data_dir)) return "The image trainer is not installed.";
  const int images = count_images(set_dir);
  if (!images) return "That picture set is empty.";
  if (steps <= 0) steps = std::max(600, std::min(3000, images * 60));
  const bool flux = family == "flux";
  std::error_code ec;
  string images_dir = fs::absolute(set_dir + "/images", ec).string();
  // Cached text encoder outputs (needed to fit Flux in memory) rule out shuffling tags.
  string config = "[general]\ncaption_extension = \".txt\"\nkeep_tokens = 1\nshuffle_caption = " + string(flux ? "false" : "true") +
                  "\n\n[[datasets]]\nresolution = " + (family == "sd15" ? "512" : "1024") +
                  "\nbatch_size = 1\nenable_bucket = true\nbucket_no_upscale = true\n\n[[datasets.subsets]]\nimage_dir = " + toml(images_dir) +
                  "\nnum_repeats = 1\n";
  if (!write_file(set_dir + "/dataset.toml", config)) return "Could not write the training settings.";
  fs::path target(out);
  fs::create_directories(target.parent_path(), ec);
  // The trainer writes beside the target, so a stopped run leaves an earlier LoRA untouched.
  const string part = target.stem().string() + "-training";
  const string part_file = (target.parent_path() / (part + ".safetensors")).string();
  const char *script = flux ? "flux_train_network.py" : family == "sdxl" ? "sdxl_train_network.py" : "train_network.py";
  std::vector<string> args{venv_python(data_dir), "-u", trainer_dir(data_dir) + "/sd-scripts/" + script,
                           "--pretrained_model_name_or_path", model, "--dataset_config", set_dir + "/dataset.toml",
                           "--output_dir", target.parent_path().string(), "--output_name", part, "--save_model_as", "safetensors",
                           "--network_module", flux ? "networks.lora_flux" : "networks.lora", "--network_dim", "16",
                           "--network_alpha", "8", "--learning_rate", "1e-4", "--optimizer_type", "AdamW",
                           "--max_train_steps", std::to_string(steps), "--mixed_precision", "fp16", "--save_precision", "fp16",
                           "--gradient_checkpointing", "--sdpa", "--cache_latents", "--max_data_loader_n_workers", "0"};
  if (family != "sd15") args.push_back("--no_half_vae");
  if (!flux) args.insert(args.end(), {"--max_token_length", "225"});
  else {
    fs::path dir = fs::absolute(model, ec).parent_path();
    string clip = find_part(dir, {"clip_l"}), t5 = find_part(dir, {"t5xxl"}), ae = find_part(dir, {"ae"});
    if (clip.empty() || t5.empty() || ae.empty())
      return "Flux training also needs clip_l, t5xxl and ae.safetensors in " + dir.string() + ".";
    args.insert(args.end(), {"--clip_l", clip, "--t5xxl", t5, "--ae", ae, "--cache_text_encoder_outputs", "--network_train_unet_only",
                             "--fp8_base", "--guidance_scale", "1.0", "--timestep_sampling", "flux_shift", "--model_prediction_type", "raw"});
  }
  fs::remove(part_file, ec);
  string log;
  progress.phase = 0, progress.step = 0, progress.steps = 0;
  std::chrono::steady_clock::time_point first;
  int first_step = 0;
  int rc = capture_live(args, log, pid, [&](const string &chunk) {
    // Progress bars read "steps:  10%|#   | 60/600 [...".
    size_t at = chunk.rfind("steps:");
    if (at == string::npos) return;
    size_t bar = chunk.find("| ", at);
    int a = 0, b = 0;
    if (bar == string::npos || std::sscanf(chunk.c_str() + bar + 2, "%d/%d", &a, &b) != 2 || a <= 0) return;
    auto now = std::chrono::steady_clock::now();
    if (!first_step) first = now, first_step = a;
    else if (a > first_step)
      progress.sample_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - first).count() / (a - first_step);
    progress.phase = 1, progress.step = a, progress.steps = b;
  });
  if (cancel || rc != 0 || !fs::exists(part_file, ec)) {
    fs::remove(part_file, ec);
    if (cancel) return "Stopped.";
    return "Image training failed. The GPU may have run out of memory." + tail(log);
  }
  fs::rename(part_file, out, ec);
  return ec ? "Could not save the trained LoRA." : "";
}

string merge_image_lora(const string &data_dir, const string &model, const string &lora, const string &out, std::atomic<int> *pid,
                        const std::atomic<bool> &cancel) {
  string why, family = image_model_family(model, why);
  if (family.empty()) return why;
  if (!image_trainer_ready(data_dir)) return "The image trainer is not installed.";
  std::error_code ec;
  if (!fs::exists(lora, ec)) return "The LoRA " + lora + " is missing.";
  fs::path target(out);
  fs::create_directories(target.parent_path(), ec);
#ifndef _WIN32  // the Windows filesystem library cannot report free space
  auto need = fs::file_size(model, ec);
  auto space = fs::space(target.parent_path(), ec);
  if (!ec && space.available < need)
    return "Not enough disk space for a copy of the model (" + std::to_string(need >> 20) + " MB).";
#endif
  const string part_file = (target.parent_path() / (target.stem().string() + "-merging.safetensors")).string();
  const string src = trainer_dir(data_dir) + "/sd-scripts";
  const char *script = family == "flux" ? "flux_merge_lora.py" : family == "sdxl" ? "sdxl_merge_lora.py" : "merge_lora.py";
  // The scripts live in networks/ but import from the checkout, which is not installed as a package.
  const char *run = "import runpy, sys; src = sys.argv[1]; sys.path[:0] = [src, src + '/networks']; "
                    "sys.argv = sys.argv[2:]; runpy.run_path(sys.argv[0], run_name='__main__')";
  std::vector<string> args{venv_python(data_dir), "-u", "-c", run, src, src + "/networks/" + script,
                           family == "flux" ? "--flux_model" : "--sd_model", model, "--models", lora, "--ratios", "1.0",
                           "--save_precision", "fp16", "--save_to", part_file};
  fs::remove(part_file, ec);
  string log;
  int rc = capture(args, log, pid);
  if (cancel || rc != 0 || !fs::exists(part_file, ec)) {
    fs::remove(part_file, ec);
    if (cancel) return "Stopped.";
    return "Merging the LoRA into the model failed." + tail(log);
  }
  fs::rename(part_file, out, ec);
  return ec ? "Could not save the merged model." : "";
}
