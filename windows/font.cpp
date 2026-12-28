#include "win.h"

#include "include/dan_ft.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <map>
#include <mutex>

using namespace dan;
using std::string;
using std::wstring;

namespace {

struct FontInfo {
  wstring family, style;
  bool mono = false;
};

uint32_t be(const string &d, size_t i, int n) {
  uint32_t v = 0;
  for (int k = 0; k < n; k++) v = v << 8 | (unsigned char)d[i + k];
  return v;
}

bool read_info(const wstring &file, FontInfo &fi) {
  HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  auto rd = [&](size_t at, size_t n) {
    string s(n, 0);
    DWORD got = 0;
    SetFilePointer(h, (LONG)at, nullptr, FILE_BEGIN);
    ReadFile(h, &s[0], (DWORD)n, &got, nullptr);
    s.resize(got);
    return s;
  };
  bool ok = false;
  string head = rd(0, 12);
  size_t base = 0;
  if (head.size() == 12 && head.compare(0, 4, "ttcf") == 0) {
    string o = rd(12, 4);
    if (o.size() == 4) base = be(o, 0, 4), head = rd(base, 12);
  }
  if (head.size() == 12 && (be(head, 0, 4) == 0x10000 || head.compare(0, 4, "OTTO") == 0 || head.compare(0, 4, "true") == 0)) {
    int n = be(head, 4, 2);
    string dir = rd(base + 12, n * 16);
    for (int i = 0; i < n && (size_t)i * 16 + 16 <= dir.size(); i++) {
      string tag = dir.substr(i * 16, 4);
      size_t off = be(dir, i * 16 + 8, 4), len = be(dir, i * 16 + 12, 4);
      if (tag == "post" && len >= 16) {
        string p = rd(off, 16);
        if (p.size() == 16) fi.mono = be(p, 12, 4) != 0;
      }
      if (tag != "name" || len < 6 || len > (1u << 20)) continue;
      string t = rd(off, len);
      if (t.size() < len) continue;
      size_t cnt = be(t, 2, 2), strs = be(t, 4, 2);
      for (size_t k = 0; k < cnt && 6 + k * 12 + 12 <= len; k++) {
        size_t r = 6 + k * 12;
        int plat = be(t, r, 2), lang = be(t, r + 4, 2), id = be(t, r + 6, 2);
        size_t sl = be(t, r + 8, 2), so = strs + be(t, r + 10, 2);
        if (plat != 3 || so + sl > len) continue;
        wstring v;
        for (size_t j = 0; j + 1 < sl; j += 2) v += (wchar_t)be(t, so + j, 2);
        if (id == 1 && (fi.family.empty() || lang == 0x409)) fi.family = v;
        if (id == 2 && (fi.style.empty() || lang == 0x409)) fi.style = v;
      }
      ok = !fi.family.empty();
    }
  }
  CloseHandle(h);
  return ok;
}

struct Installed {
  string family, style, path;
  bool mono;
};

const std::vector<Installed> &installed() {
  static std::vector<Installed> all;
  static std::once_flag once;
  std::call_once(once, [] {
    for (wstring dir : {wide(env_var("SystemRoot")) + L"\\Fonts", wide(env_var("LOCALAPPDATA")) + L"\\Microsoft\\Windows\\Fonts"}) {
      WIN32_FIND_DATAW f;
      HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &f);
      if (h == INVALID_HANDLE_VALUE) continue;
      do {
        string n = lower(utf8(f.cFileName));
        if (n.size() < 5) continue;
        string ext = n.substr(n.size() - 4);
        if (ext != ".ttf" && ext != ".otf" && ext != ".ttc") continue;
        wstring full = dir + L"\\" + f.cFileName;
        FontInfo fi;
        if (!read_info(full, fi)) continue;
        string fam = utf8(fi.family);
        string l = lower(fam);
        if (l.find("symbol") != string::npos || l.find("wingdings") != string::npos || l.find("webdings") != string::npos ||
            l.find("mdl2") != string::npos || l.find("marlett") != string::npos || l.find("emoji") != string::npos)
          continue;
        all.push_back({fam, lower(utf8(fi.style)), to_unix(full), fi.mono});
      } while (FindNextFileW(h, &f));
      FindClose(h);
    }
  });
  return all;
}

struct Face {
  FT_FaceRec_ rec{};
  FT_GlyphSlotRec_ slot{};
  FT_SizeRec_ size{};
  wstring file;
  FontInfo info;
  HDC dc = nullptr;
  HFONT font = nullptr, heavy = nullptr;
  int px = 0;
  std::vector<unsigned char> buf;
};

Face *F(FT_Face f) { return (Face *)f; }

HFONT make_font(Face *f, int px, bool heavy) {
  string st = lower(utf8(f->info.style));
  int weight = st.find("bold") != string::npos ? FW_BOLD : st.find("light") != string::npos ? FW_LIGHT : FW_NORMAL;
  if (st.find("black") != string::npos) weight = FW_BLACK;
  if (heavy) weight = std::min(900, weight + 300);
  bool italic = st.find("italic") != string::npos || st.find("oblique") != string::npos;
  return CreateFontW(-px, 0, 0, 0, weight, italic, 0, 0, DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS,
                     ANTIALIASED_QUALITY, DEFAULT_PITCH, f->info.family.c_str());
}

const MAT2 kIdentity = {{0, 1}, {0, 0}, {0, 0}, {0, 1}};

}  // namespace

string dan::font_list(bool mono) {
  string o;
  for (auto &f : installed())
    if (!mono || f.mono) o += f.family + "\n";
  return o;
}

string dan::font_match(const string &pattern) {
  string fam;
  size_t i = 0;
  for (; i < pattern.size() && pattern[i] != ':'; i++) {
    if (pattern[i] == '\\' && i + 1 < pattern.size()) i++;
    fam += pattern[i];
  }
  string rest = lower(pattern.substr(i));
  string l = lower(fam);
  std::vector<string> want;
  if (l == "monospace" || l == "mono") want = {"consolas", "cascadia mono", "lucida console", "courier new"};
  else if (l == "serif") want = {"georgia", "cambria", "times new roman"};
  else if (l == "sans-serif" || l == "sans") want = {"segoe ui", "arial", "tahoma"};
  else want = {l};
  bool bold = rest.find("bold") != string::npos || rest.find("black") != string::npos;
  bool italic = rest.find("italic") != string::npos;
  if (rest.find("light") != string::npos) want.insert(want.begin(), want[0] + " light");
  if (rest.find("black") != string::npos) want.insert(want.begin(), want[0] + " black");
  for (auto &w : want) {
    const Installed *best = nullptr;
    int score = -1;
    for (auto &f : installed()) {
      if (lower(f.family) != w) continue;
      bool b = f.style.find("bold") != string::npos, it = f.style.find("italic") != string::npos;
      int s = (b == bold) * 2 + (it == italic) * 2;
      if (s > score) score = s, best = &f;
    }
    if (best) return best->path;
  }
  return "";
}

struct FT_LibraryRec_ {};
int FT_Init_FreeType(FT_Library *l) {
  static FT_LibraryRec_ lib;
  *l = &lib;
  return 0;
}

int FT_New_Face(FT_Library, const char *path, long, FT_Face *out) {
  auto *f = new Face;
  f->file = native(path);
  if (f->file.empty() || !read_info(f->file, f->info)) return delete f, 1;
  AddFontResourceExW(f->file.c_str(), FR_PRIVATE, nullptr);
  f->dc = CreateCompatibleDC(nullptr);
  f->rec.glyph = &f->slot;
  f->slot.face = f;
  f->rec.size = &f->size;
  f->rec.fixed = f->info.mono;
  *out = &f->rec;
  FT_Set_Pixel_Sizes(&f->rec, 0, 16);
  return 0;
}

int FT_Done_Face(FT_Face face) {
  Face *f = F(face);
  DeleteDC(f->dc);
  if (f->font) DeleteObject(f->font);
  if (f->heavy) DeleteObject(f->heavy);
  RemoveFontResourceExW(f->file.c_str(), FR_PRIVATE, nullptr);
  delete f;
  return 0;
}

int FT_Set_Pixel_Sizes(FT_Face face, unsigned, unsigned px) {
  Face *f = F(face);
  if (!px) return 1;
  if (f->px == (int)px) return 0;
  HFONT nf = make_font(f, px, false);
  SelectObject(f->dc, nf);
  if (f->font) DeleteObject(f->font);
  if (f->heavy) DeleteObject(f->heavy), f->heavy = nullptr;
  f->font = nf, f->px = px;
  TEXTMETRICW tm;
  GetTextMetricsW(f->dc, &tm);
  f->size.metrics.y_ppem = (unsigned short)px;
  f->size.metrics.ascender = tm.tmAscent << 6;
  f->size.metrics.height = (tm.tmHeight + tm.tmExternalLeading) << 6;
  return 0;
}

unsigned FT_Get_Char_Index(FT_Face face, unsigned long cp) {
  if (cp > 0xffff) return 0;
  wchar_t c = (wchar_t)cp;
  WORD g = 0xffff;
  if (GetGlyphIndicesW(F(face)->dc, &c, 1, &g, GGI_MARK_NONEXISTING_GLYPHS) == GDI_ERROR || g == 0xffff) return 0;
  return g;
}

int FT_Load_Char(FT_Face face, unsigned long cp, int flags) {
  Face *f = F(face);
  if (cp > 0xffff) return 1;
  SelectObject(f->dc, f->font);
  GLYPHMETRICS gm{};
  if (GetGlyphOutlineW(f->dc, cp, GGO_METRICS, &gm, 0, nullptr, &kIdentity) == GDI_ERROR) return 1;
  f->slot.advance = {gm.gmCellIncX << 6, 0};
  f->slot.format = FT_GLYPH_FORMAT_OUTLINE;
  f->slot.outline.bold = 0;
  f->slot.cp = cp;
  return flags & FT_LOAD_RENDER ? FT_Render_Glyph(&f->slot, 0) : 0;
}

int FT_Outline_Embolden(FT_Outline *o, FT_Pos) { return o->bold = 1, 0; }

int FT_Render_Glyph(FT_GlyphSlot s, int) {
  Face *f = (Face *)s->face;
  if (s->outline.bold) {
    if (!f->heavy) f->heavy = make_font(f, f->px, true);
    SelectObject(f->dc, f->heavy);
  }
  GLYPHMETRICS gm{};
  DWORD n = GetGlyphOutlineW(f->dc, s->cp, GGO_GRAY8_BITMAP, &gm, 0, nullptr, &kIdentity);
  s->bitmap = {0, 0, 0, nullptr, FT_PIXEL_MODE_GRAY};
  s->bitmap_left = s->bitmap_top = 0;
  if (n != GDI_ERROR && n > 0) {
    f->buf.resize(n);
    GetGlyphOutlineW(f->dc, s->cp, GGO_GRAY8_BITMAP, &gm, n, f->buf.data(), &kIdentity);
    for (auto &b : f->buf) b = (unsigned char)std::min(255, b * 255 / 64);
    s->bitmap = {gm.gmBlackBoxY, gm.gmBlackBoxX, (int)((gm.gmBlackBoxX + 3) & ~3u), f->buf.data(), FT_PIXEL_MODE_GRAY};
    s->bitmap_left = gm.gmptGlyphOrigin.x, s->bitmap_top = gm.gmptGlyphOrigin.y;
  }
  SelectObject(f->dc, f->font);
  return n == GDI_ERROR ? 1 : 0;
}
