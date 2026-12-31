#include "upload.h"

#include "models.h"
#include "store.h"
#include "web.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <dlfcn.h>
#include <fstream>
#include <initializer_list>
#include <cstring>
#include <iterator>
#include <map>
#include <sstream>
#include <vector>

static std::string ext_of(const std::string &p) {
  size_t d = p.rfind('.'), s = p.rfind('/');
  if (d == std::string::npos || (s != std::string::npos && d < s)) return "";
  return lower(p.substr(d + 1));
}

static bool one_of(const std::string &e, std::initializer_list<const char *> l) {
  for (auto x : l)
    if (e == x) return true;
  return false;
}

UploadKind upload_kind(const std::string &path) {
  std::string e = ext_of(path);
  if (one_of(e, {"png", "jpg", "jpeg", "gif", "bmp", "webp", "tga", "ppm"})) return UploadKind::Image;
  if (!file_exists(path)) return UploadKind::None;
  return UploadKind::Document;
}

// ---------- Decompression ----------

struct ZStream {
  const unsigned char *next_in;
  unsigned avail_in;
  unsigned long total_in;
  unsigned char *next_out;
  unsigned avail_out;
  unsigned long total_out;
  const char *msg;
  void *state, *zalloc, *zfree, *opaque;
  int data_type;
  unsigned long adler, reserved;
};

static std::string inflate_data(const std::string &in, bool raw, size_t limit = 16u << 20) {
  static void *lib = dlopen("libz.so.1", RTLD_NOW);
  if (!lib) return "";
  using Init = int (*)(ZStream *, int, const char *, int);
  using Run = int (*)(ZStream *, int);
  using End = int (*)(ZStream *);
  auto init = (Init)dlsym(lib, "inflateInit2_");
  auto run = (Run)dlsym(lib, "inflate");
  auto end = (End)dlsym(lib, "inflateEnd");
  if (!init || !run || !end) return "";
  ZStream z{};
  if (init(&z, raw ? -15 : 15, "1.2.11", (int)sizeof z) != 0) return "";
  z.next_in = (const unsigned char *)in.data();
  z.avail_in = (unsigned)in.size();
  std::string out;
  unsigned char buf[16384];
  while (out.size() < limit) {
    z.next_out = buf;
    z.avail_out = sizeof buf;
    int rc = run(&z, 0);
    out.append((char *)buf, sizeof buf - z.avail_out);
    if (rc != 0) break;
  }
  end(&z);
  return out;
}

static uint32_t le(const std::string &s, size_t i, int n) {
  uint32_t v = 0;
  for (int k = 0; k < n; k++) v |= (uint32_t)(unsigned char)s[i + k] << (8 * k);
  return v;
}

struct ZipEntry {
  std::string name;
  size_t off, csize;
  int method;
};

static std::vector<ZipEntry> zip_entries(const std::string &z) {
  std::vector<ZipEntry> v;
  size_t e = z.rfind(std::string("PK\x05\x06", 4));
  if (e == std::string::npos || e + 22 > z.size()) return v;
  size_t p = le(z, e + 16, 4);
  for (uint32_t i = 0, n = le(z, e + 10, 2); i < n && p + 46 <= z.size() && le(z, p, 4) == 0x02014b50; i++) {
    size_t nl = le(z, p + 28, 2), xl = le(z, p + 30, 2), cl = le(z, p + 32, 2);
    if (p + 46 + nl > z.size()) break;
    v.push_back({z.substr(p + 46, nl), le(z, p + 42, 4), le(z, p + 20, 4), (int)le(z, p + 10, 2)});
    p += 46 + nl + xl + cl;
  }
  return v;
}

static std::string zip_read(const std::string &z, const ZipEntry &f) {
  if (f.off + 30 > z.size() || le(z, f.off, 4) != 0x04034b50) return "";
  size_t d = f.off + 30 + le(z, f.off + 26, 2) + le(z, f.off + 28, 2);
  if (d > z.size() || f.csize > z.size() - d) return "";
  std::string c = z.substr(d, f.csize);
  if (f.method == 0) return c;
  return f.method == 8 ? inflate_data(c, true) : "";
}

std::string unzip_flat(const std::string &zip, const std::string &dir) {
  std::ifstream f(zip, std::ios::binary);
  std::string z((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  auto files = zip_entries(z);
  if (files.empty()) return "The download is not a valid archive.";
  for (auto &e : files) {
    if (e.name.empty() || e.name.find('/') != std::string::npos || e.name[0] == '.') continue;
    if (e.off + 30 > z.size()) return "The archive is damaged.";
    size_t d = e.off + 30 + le(z, e.off + 26, 2) + le(z, e.off + 28, 2);
    if (d > z.size() || e.csize > z.size() - d) return "The archive is damaged.";
    std::string c = z.substr(d, e.csize);
    if (e.method == 8) c = inflate_data(c, true, 256u << 20);
    else if (e.method != 0) return "The archive uses an unsupported format.";
    std::ofstream o(dir + "/" + e.name, std::ios::binary);
    o.write(c.data(), (std::streamsize)c.size());
    if (!o) return "Could not write " + e.name + ".";
  }
  return "";
}

static std::string xml_text(const std::string &x) {
  std::string o;
  for (size_t i = 0; i < x.size(); i++) {
    if (x[i] != '<') {
      o += x[i];
      continue;
    }
    size_t e = x.find('>', i);
    if (e == std::string::npos) break;
    std::string t = x.substr(i + 1, std::min<size_t>(e - i - 1, 16));
    if (t.rfind("/w:p", 0) == 0 || t.rfind("/a:p", 0) == 0 || t.rfind("/text:p", 0) == 0 || t.rfind("/text:h", 0) == 0 ||
        t.rfind("/si", 0) == 0 || t.rfind("w:br", 0) == 0 || t.rfind("text:line-break", 0) == 0)
      o += '\n';
    else if (t.rfind("w:tab", 0) == 0 || t.rfind("text:tab", 0) == 0 || t.rfind("text:s", 0) == 0) o += ' ';
    i = e;
  }
  std::istringstream in(o);
  std::string r;
  for (std::string line; std::getline(in, line);) {
    line = html_text(line);
    if (!line.empty()) r += line + "\n";
  }
  return r;
}

// ---------- PDF ----------

struct PdfObj {
  std::string dict, stream;
  bool has_stream = false;
};

static std::string utf8_of(unsigned cp) {
  std::string o;
  if (cp == 0xFB01) return "fi";
  if (cp == 0xFB02) return "fl";
  if (cp < 0x80) o += (char)cp;
  else if (cp < 0x800) o += (char)(0xC0 | cp >> 6), o += (char)(0x80 | (cp & 63));
  else o += (char)(0xE0 | cp >> 12), o += (char)(0x80 | (cp >> 6 & 63)), o += (char)(0x80 | (cp & 63));
  return o;
}

static std::string unhex(const std::string &h) {
  std::string o;
  int hi = -1;
  for (unsigned char c : h) {
    if (!std::isxdigit(c)) continue;
    int v = std::isdigit(c) ? c - '0' : std::tolower(c) - 'a' + 10;
    if (hi < 0) hi = v;
    else o += (char)(hi << 4 | v), hi = -1;
  }
  if (hi >= 0) o += (char)(hi << 4);
  return o;
}

struct CMap {
  int width = 2;
  std::map<unsigned, std::string> m;
};

static unsigned code_of(const std::string &b) {
  unsigned v = 0;
  for (unsigned char c : b) v = v << 8 | c;
  return v;
}

static std::string utf16_of(const std::string &b) {
  std::string o;
  for (size_t i = 0; i + 1 < b.size(); i += 2) o += utf8_of((unsigned char)b[i] << 8 | (unsigned char)b[i + 1]);
  return o;
}

static CMap parse_cmap(const std::string &s) {
  CMap c;
  auto hexes = [&](size_t a, size_t e) {
    std::vector<std::string> v;
    for (size_t i = s.find('<', a); i != std::string::npos && i < e;) {
      size_t j = s.find('>', i);
      if (j == std::string::npos) break;
      v.push_back(unhex(s.substr(i + 1, j - i - 1)));
      i = s.find('<', j);
    }
    return v;
  };
  size_t cs = s.find("begincodespacerange");
  if (cs != std::string::npos) {
    auto v = hexes(cs, s.find("endcodespacerange", cs));
    if (!v.empty() && !v[0].empty()) c.width = (int)std::min<size_t>(v[0].size(), 2);
  }
  for (size_t i = s.find("beginbfchar"); i != std::string::npos; i = s.find("beginbfchar", i + 1)) {
    auto v = hexes(i, s.find("endbfchar", i));
    for (size_t k = 0; k + 1 < v.size(); k += 2) c.m[code_of(v[k])] = utf16_of(v[k + 1]);
  }
  for (size_t i = s.find("beginbfrange"); i != std::string::npos; i = s.find("beginbfrange", i + 1)) {
    size_t e = s.find("endbfrange", i);
    size_t p = i;
    auto next = [&]() -> std::string {
      size_t a = s.find('<', p);
      if (a == std::string::npos || a > e) return "";
      size_t b = s.find('>', a);
      if (b == std::string::npos) return "";
      p = b + 1;
      return unhex(s.substr(a + 1, b - a - 1));
    };
    while (p < e) {
      std::string lo = next(), hi = next();
      if (lo.empty() || hi.empty()) break;
      unsigned l = code_of(lo), h = code_of(hi);
      size_t q = s.find_first_not_of(" \r\n\t", p);
      if (q != std::string::npos && s[q] == '[') {
        size_t end = s.find(']', q);
        auto v = hexes(q, end);
        for (size_t k = 0; k < v.size() && l + k <= h; k++) c.m[l + (unsigned)k] = utf16_of(v[k]);
        p = end == std::string::npos ? e : end + 1;
        continue;
      }
      std::string d = next();
      if (d.size() < 2) break;
      unsigned base = code_of(d.substr(d.size() - 2));
      for (unsigned k = l; k <= h && k - l < 4096; k++) c.m[k] = utf16_of(d.substr(0, d.size() - 2)) + utf8_of(base + k - l);
    }
  }
  return c;
}

static int ref_after(const std::string &d, const std::string &key) {
  size_t i = d.find(key);
  if (i == std::string::npos) return -1;
  i += key.size();
  while (i < d.size() && std::isspace((unsigned char)d[i])) i++;
  return i < d.size() && std::isdigit((unsigned char)d[i]) ? std::atoi(d.c_str() + i) : -1;
}

static std::string pdf_stream_text(const std::string &s, const std::map<std::string, const CMap *> &fonts) {
  std::string o;
  const CMap *font = nullptr;
  bool in = false;
  double last_y = 1e30;
  std::vector<std::string> ops;
  auto show = [&](const std::string &b) {
    if (!font) {
      o += b;
      return;
    }
    for (size_t i = 0; i + font->width <= b.size(); i += font->width) {
      auto it = font->m.find(code_of(b.substr(i, font->width)));
      if (it != font->m.end()) o += it->second;
    }
  };
  auto brk = [&] {
    if (!o.empty() && o.back() != '\n') o += '\n';
  };
  for (size_t i = 0; i < s.size();) {
    char c = s[i];
    if (std::isspace((unsigned char)c) || c == '[' || c == ']') {
      i++;
    } else if (c == '(') {
      std::string b;
      int depth = 1;
      for (i++; i < s.size() && depth; i++) {
        char d = s[i];
        if (d == '\\' && i + 1 < s.size()) {
          char n = s[++i];
          if (n >= '0' && n <= '7') {
            int v = n - '0';
            for (int k = 0; k < 2 && i + 1 < s.size() && s[i + 1] >= '0' && s[i + 1] <= '7'; k++) v = v * 8 + s[++i] - '0';
            b += (char)v;
          } else if (n == 'n') b += '\n';
          else if (n == 'r') b += '\r';
          else if (n == 't') b += '\t';
          else if (n != '\n' && n != '\r') b += n;
          continue;
        }
        if (d == '(') depth++;
        if (d == ')' && --depth == 0) {
          i++;
          break;
        }
        b += d;
      }
      if (in) show(b);
    } else if (c == '<') {
      if (i + 1 < s.size() && s[i + 1] == '<') {
        size_t e = s.find(">>", i);
        i = e == std::string::npos ? s.size() : e + 2;
        continue;
      }
      size_t e = s.find('>', i);
      if (e == std::string::npos) break;
      if (in) show(unhex(s.substr(i + 1, e - i - 1)));
      i = e + 1;
    } else if (c == '%') {
      i = s.find('\n', i);
      if (i == std::string::npos) break;
    } else {
      size_t j = i + 1;
      while (j < s.size() && !std::isspace((unsigned char)s[j]) && !std::strchr("()<>[]/%", s[j])) j++;
      std::string t = s.substr(i, j - i);
      i = j;
      if (t == "BT") in = true;
      else if (t == "ET") in = false, brk();
      else if (t == "Tf" && ops.size() >= 2) {
        auto it = fonts.find(ops[ops.size() - 2]);
        font = it == fonts.end() ? nullptr : it->second;
      } else if ((t == "Td" || t == "TD") && !ops.empty()) {
        if (std::atof(ops.back().c_str()) != 0) brk();
      } else if (t == "T*") brk();
      else if (t == "Tm" && !ops.empty()) {
        double y = std::atof(ops.back().c_str());
        if (y != last_y) brk();
        last_y = y;
      }
      else if (in && t[0] == '-' && std::atof(t.c_str()) < -200 && !o.empty() && o.back() != ' ') o += ' ';
      if (std::isalpha((unsigned char)t[0]) || t[0] == '\'' || t[0] == '"') ops.clear();
      else {
        ops.push_back(t);
        if (ops.size() > 8) ops.erase(ops.begin());
      }
    }
  }
  return o;
}

static std::string pdf_text(const std::string &path, const std::string &data) {
  std::string tool = find_program("pdftotext");
  if (!tool.empty()) {
    std::string out;
    if (capture({tool, "-q", "-enc", "UTF-8", "-l", "40", path, "-"}, out) == 0 && !trim(out).empty()) return out;
  }
  std::map<int, PdfObj> objs;
  std::vector<int> order;
  size_t budget = 64u << 20;
  for (size_t i = data.find(" 0 obj"); i != std::string::npos; i = data.find(" 0 obj", i + 6)) {
    size_t n = i;
    while (n > 0 && std::isdigit((unsigned char)data[n - 1])) n--;
    if (n == i) continue;
    int id = std::atoi(data.c_str() + n);
    size_t e = data.find("endobj", i);
    if (e == std::string::npos) break;
    size_t st = data.find("stream", i);
    PdfObj o;
    if (st != std::string::npos && st < e) {
      o.dict = data.substr(i + 6, st - i - 6);
      size_t b = st + 6;
      if (b < data.size() && data[b] == '\r') b++;
      if (b < data.size() && data[b] == '\n') b++;
      size_t se = data.find("endstream", b);
      if (se == std::string::npos) break;
      e = data.find("endobj", se);
      if (e == std::string::npos) break;
      const std::string &d = o.dict;
      bool skip = d.find("/Image") != std::string::npos || d.find("/Length1") != std::string::npos ||
                  d.find("/XRef") != std::string::npos || d.find("/Metadata") != std::string::npos ||
                  d.find("/Subtype /Type1C") != std::string::npos || d.find("/Subtype/Type1C") != std::string::npos ||
                  d.find("/OpenType") != std::string::npos || (d.find("/N ") != std::string::npos && d.find("/ObjStm") == std::string::npos);
      if (!skip && budget) {
        std::string body = data.substr(b, se - b);
        o.stream = d.find("/FlateDecode") != std::string::npos ? inflate_data(body, false, std::min<size_t>(budget, 8u << 20)) : body;
        budget -= std::min(budget, o.stream.size());
        o.has_stream = true;
      }
    } else o.dict = data.substr(i + 6, e - i - 6);
    if (o.has_stream && o.dict.find("/ObjStm") != std::string::npos) {
      int cnt = ref_after(o.dict, "/N"), first = ref_after(o.dict, "/First");
      std::istringstream hdr(o.stream.substr(0, std::max(0, first)));
      std::vector<std::pair<int, int>> idx;
      for (int k = 0, a, off; k < cnt && hdr >> a >> off; k++) idx.push_back({a, off});
      for (size_t k = 0; k < idx.size(); k++) {
        size_t a = (size_t)first + idx[k].second, b = k + 1 < idx.size() ? (size_t)first + idx[k + 1].second : o.stream.size();
        if (a <= b && b <= o.stream.size()) objs[idx[k].first].dict = o.stream.substr(a, b - a);
      }
    } else {
      if (!objs.count(id)) order.push_back(id);
      objs[id] = std::move(o);
    }
    i = e;
  }
  std::map<int, CMap> cmaps;
  std::map<std::string, const CMap *> fonts;
  for (auto &kv : objs) {
    const std::string &d = kv.second.dict;
    size_t f = d.find("/Font");
    while (f != std::string::npos && f + 5 < d.size() && std::isalnum((unsigned char)d[f + 5])) f = d.find("/Font", f + 5);
    if (f == std::string::npos) continue;
    std::string fd = d.substr(f + 5);
    int r = ref_after(d.substr(f), "/Font");
    if (r >= 0 && objs.count(r)) fd = objs[r].dict;
    size_t a = fd.find("<<"), b = a == std::string::npos ? a : fd.find(">>", a);
    if (b == std::string::npos) continue;
    std::string body = fd.substr(a + 2, b - a - 2);
    for (size_t p = body.find('/'); p != std::string::npos; p = body.find('/', p + 1)) {
      size_t q = p + 1;
      while (q < body.size() && !std::isspace((unsigned char)body[q]) && body[q] != '/') q++;
      int fid = std::atoi(body.c_str() + q);
      auto fo = objs.find(fid);
      if (fo == objs.end()) continue;
      int tu = ref_after(fo->second.dict, "/ToUnicode");
      if (tu < 0 || !objs.count(tu)) continue;
      if (!cmaps.count(tu)) cmaps[tu] = parse_cmap(objs[tu].stream);
      fonts.emplace(body.substr(p, q - p), &cmaps[tu]);
    }
  }
  std::string o;
  for (int id : order) {
    const PdfObj &ob = objs[id];
    if (!ob.has_stream || ob.stream.find("BT") == std::string::npos || ob.stream.find("begincmap") != std::string::npos) continue;
    o += pdf_stream_text(ob.stream, fonts);
    if (o.size() > 200000) break;
  }
  // Reject output that is mostly unreadable glyph codes.
  size_t good = 0;
  for (unsigned char c : o) good += c >= 32 || c == '\n' || c == '\t';
  if (o.empty() || good * 10 < o.size() * 9) return "";
  return o;
}

static std::string tidy(const std::string &s) {
  std::string o;
  int nl = 0;
  for (size_t i = 0; i < s.size(); i++) {
    char c = s[i];
    if (c == '\r' && i + 1 < s.size() && s[i + 1] == '\n') continue;
    if (c == '\r' || c == '\f') c = '\n';
    if (c == '\n') {
      while (!o.empty() && o.back() == ' ') o.pop_back();
      if (++nl > 2 || o.empty()) continue;
    } else nl = 0;
    o += c;
  }
  return trim(o);
}

std::string read_document(const std::string &path, std::string &error, size_t epub_limit) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    error = "Could not open " + path + ".";
    return "";
  }
  f.seekg(0, std::ios::end);
  auto size = (long long)f.tellg();
  f.seekg(0);
  if (size > (50ll << 20)) {
    error = "That file is larger than 50 MB.";
    return "";
  }
  std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  std::string e = ext_of(path), text;
  if (data.rfind("%PDF", 0) == 0) {
    text = pdf_text(path, data);
    if (trim(text).empty()) {
      error = find_program("pdftotext").empty()
                  ? "Could not read the text of this PDF. Installing poppler-utils lets DAN read more PDFs."
                  : "This PDF has no readable text.";
      return "";
    }
  } else if (data.rfind("PK\x03\x04", 0) == 0) {
    auto files = zip_entries(data);
    std::vector<const ZipEntry *> want;
    for (auto &z : files) {
      const std::string &n = z.name;
      if (n == "word/document.xml" || n == "content.xml" || n == "xl/sharedStrings.xml" ||
          (n.rfind("ppt/slides/slide", 0) == 0 && ext_of(n) == "xml") ||
          (e == "epub" && one_of(ext_of(n), {"xhtml", "html", "htm"})))
        want.push_back(&z);
    }
    std::sort(want.begin(), want.end(), [](const ZipEntry *a, const ZipEntry *b) {
      return a->name.size() != b->name.size() ? a->name.size() < b->name.size() : a->name < b->name;
    });
    for (auto z : want) {
      std::string x = zip_read(data, *z);
      text += (e == "epub" ? html_text(x) : xml_text(x)) + "\n";
      if (text.size() > (e == "epub" ? epub_limit : 200000)) break;
    }
    if (trim(text).empty()) {
      error = "DAN can read .docx, .odt, .pptx, .xlsx and .epub files, but found no text in this one.";
      return "";
    }
  } else {
    size_t bad = 0, n = std::min<size_t>(data.size(), 4096);
    for (size_t i = 0; i < n; i++) {
      unsigned char c = data[i];
      if (c == 0 || (c < 32 && c != '\n' && c != '\r' && c != '\t' && c != '\f' && c != 27)) bad++;
    }
    if (bad > n / 50) {
      error = "DAN cannot read that kind of file. Try a text, PDF, Word, OpenDocument or image file.";
      return "";
    }
    text = one_of(e, {"html", "htm", "xhtml"}) ? html_text(data) : data;
  }
  text = tidy(text);
  if (text.empty()) error = "That file is empty.";
  return text;
}

std::string uri_path(const std::string &uri) {
  std::string u = trim(uri);
  if (u.rfind("file://", 0) != 0) return "";
  u = u.substr(7);
  if (u.rfind("localhost/", 0) == 0) u = u.substr(9);
  if (u.empty() || u[0] != '/') return "";
  std::string o;
  for (size_t i = 0; i < u.size(); i++) {
    if (u[i] == '%' && i + 2 < u.size() && std::isxdigit((unsigned char)u[i + 1]) && std::isxdigit((unsigned char)u[i + 2])) {
      o += (char)std::strtol(u.substr(i + 1, 2).c_str(), nullptr, 16);
      i += 2;
    } else o += u[i];
  }
#ifdef _WIN32
  return dan_user_path(o);
#else
  return o;
#endif
}

std::string upload_request(const std::string &text) {
  std::string t = trim(text), l = lower(t);
  for (const char *p : {"upload ", "attach ", "upload the file ", "attach the file "}) {
    std::string k = p;
    if (l.rfind(k, 0) != 0) continue;
    std::string rest = trim(t.substr(k.size()));
    for (const char *w : {"the file ", "file ", "the image ", "image ", "the document ", "document "})
      if (lower(rest).rfind(w, 0) == 0) {
        rest = trim(rest.substr(std::string(w).size()));
        break;
      }
    if (rest.size() > 1 && (rest[0] == '"' || rest[0] == '\'') && rest.back() == rest[0]) rest = rest.substr(1, rest.size() - 2);
    std::string path = expand_path(rest);
    if (!path.empty() && path[0] != '/') {
      const char *home = std::getenv("HOME");
      if (home) path = std::string(home) + "/" + path;
    }
    if (file_exists(path)) return path;
  }
  return "";
}

std::string pick_upload() {
  std::string z = find_program("zenity"), out;
  if (z.empty()) return "";
  const char *home = std::getenv("HOME");
  int rc = capture({z, "--file-selection", "--title=Upload an image or document",
                    "--file-filter=Images and documents | *.png *.jpg *.jpeg *.gif *.bmp *.webp *.pdf *.docx *.odt *.pptx *.xlsx *.epub *.txt *.md *.csv *.html *.json *.log *.py *.c *.cpp *.h *.js *.sh",
                    "--file-filter=All files | *", std::string("--filename=") + (home ? home : "/") + "/"},
                   out);
  if (rc != 0) return "";
  out = trim(out);
  size_t nl = out.find_last_of('\n');
  return nl == std::string::npos ? out : out.substr(nl + 1);
}
