#include "win.h"

#include <shellapi.h>
#include <windowsx.h>

#include "include/X11/Xatom.h"
#include "include/X11/Xlib.h"
#include "include/X11/keysym.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>

using namespace dan;
int kill(int pid, int sig);

struct _XGC {
  unsigned long fg = 0;
};
struct _XIC {};
struct _XIM {};

namespace {

struct Prop {
  Atom type = 0;
  int fmt = 0;
  std::vector<unsigned char> data;
};

struct Win {
  HWND h = nullptr;
  bool popup = false;
  unsigned long bg = 0;
  std::map<Atom, Prop> props;
  std::vector<uint32_t> px;
  int w = 0, hgt = 0;
  bool full = false;
  WINDOWPLACEMENT place{};
  int minw = 0, minh = 0;
};

const Window kRoot = 1, kDropSource = 2, kClipOwner = 3;
std::map<Window, Win> wins;
Window next_win = 16;
Window main_id = 0;
std::deque<XEvent> queue;
std::vector<std::string> atom_names(64);
std::map<Atom, std::string> selections;
std::string dropped;
wchar_t high_surrogate = 0;
bool tracking = false;

Atom atom(const char *n) {
  for (size_t i = 64; i < atom_names.size(); i++)
    if (atom_names[i] == n) return (Atom)i;
  atom_names.push_back(n);
  return (Atom)atom_names.size() - 1;
}

Win *win(Window id) {
  auto it = wins.find(id);
  return it == wins.end() ? nullptr : &it->second;
}

void push(const XEvent &e) { queue.push_back(e); }
bool iconic = false;

unsigned mods() {
  unsigned m = 0;
  if (GetKeyState(VK_SHIFT) & 0x8000) m |= ShiftMask;
  if (GetKeyState(VK_CONTROL) & 0x8000) m |= ControlMask;
  if (GetKeyState(VK_MENU) & 0x8000) m |= Mod1Mask;
  if (GetKeyState(VK_LBUTTON) & 0x8000) m |= Button1Mask;
  return m;
}

void key(KeySym sym, unsigned state, const std::string &text = "") {
  XEvent e{};
  e.xkey.type = KeyPress;
  e.xkey.window = main_id;
  e.xkey.time = GetTickCount();
  e.xkey.state = state;
  e.xkey.sym = sym;
  memcpy(e.xkey.text, text.data(), std::min<size_t>(text.size(), 7));
  push(e);
}

void button(int type, unsigned b, LPARAM lp) {
  XEvent e{};
  e.xbutton.type = type;
  e.xbutton.window = main_id;
  e.xbutton.time = GetTickCount();
  e.xbutton.x = GET_X_LPARAM(lp), e.xbutton.y = GET_Y_LPARAM(lp);
  e.xbutton.state = mods();
  e.xbutton.button = b;
  push(e);
}

void client(Atom type, long a, long b = 0, long c = 0) {
  XEvent e{};
  e.xclient.type = ClientMessage;
  e.xclient.window = main_id;
  e.xclient.message_type = type;
  e.xclient.format = 32;
  e.xclient.data.l[0] = a, e.xclient.data.l[1] = b, e.xclient.data.l[2] = c;
  push(e);
}

KeySym special(WPARAM vk, LPARAM lp) {
  bool ext = (lp >> 24) & 1;
  switch (vk) {
    case VK_BACK: return XK_BackSpace;
    case VK_TAB: return XK_Tab;
    case VK_RETURN: return ext ? XK_KP_Enter : XK_Return;
    case VK_ESCAPE: return XK_Escape;
    case VK_DELETE: return XK_Delete;
    case VK_HOME: return XK_Home;
    case VK_END: return XK_End;
    case VK_LEFT: return XK_Left;
    case VK_RIGHT: return XK_Right;
    case VK_UP: return XK_Up;
    case VK_DOWN: return XK_Down;
    case VK_PRIOR: return XK_Page_Up;
    case VK_NEXT: return XK_Page_Down;
    case VK_F11: return XK_F11;
    case VK_SHIFT: return XK_Shift_L;
    case VK_CONTROL: return ext ? XK_Control_R : XK_Control_L;
    case VK_MENU: return ext ? XK_Alt_R : XK_Alt_L;
  }
  return 0;
}

void paint(Win &w, HDC dc) {
  if (w.px.empty()) return;
  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof bi.bmiHeader;
  bi.bmiHeader.biWidth = w.w;
  bi.bmiHeader.biHeight = -w.hgt;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  SetDIBitsToDevice(dc, 0, 0, w.w, w.hgt, 0, 0, 0, w.hgt, w.px.data(), &bi, DIB_RGB_COLORS);
}

void set_prop(Window id, Atom p, Atom type, int fmt, const void *d, size_t n) {
  Win &w = wins[id];
  Prop &pr = w.props[p];
  pr.type = type, pr.fmt = fmt;
  size_t bytes = fmt == 32 ? n * sizeof(long) : n;
  pr.data.assign((const unsigned char *)d, (const unsigned char *)d + bytes);
}

void set_full(Win &w, bool on) {
  if (on == w.full) return;
  w.full = on;
  if (on) {
    w.place.length = sizeof w.place;
    GetWindowPlacement(w.h, &w.place);
    MONITORINFO mi{};
    mi.cbSize = sizeof mi;
    GetMonitorInfoW(MonitorFromWindow(w.h, MONITOR_DEFAULTTONEAREST), &mi);
    SetWindowLongPtrW(w.h, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    RECT r = mi.rcMonitor;
    SetWindowPos(w.h, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED);
  } else {
    SetWindowLongPtrW(w.h, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
    SetWindowPlacement(w.h, &w.place);
    SetWindowPos(w.h, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
  }
  Atom fs = atom("_NET_WM_STATE_FULLSCREEN");
  set_prop(main_id, atom("_NET_WM_STATE"), XA_ATOM, 32, &fs, on ? 1 : 0);
  XEvent e{};
  e.xproperty.type = PropertyNotify;
  e.xproperty.window = main_id;
  e.xproperty.atom = atom("_NET_WM_STATE");
  push(e);
}

std::string read_clipboard() {
  std::string out;
  if (!OpenClipboard(main_window())) return out;
  if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
    if (auto *p = (const wchar_t *)GlobalLock(h)) {
      out = utf8(p);
      GlobalUnlock(h);
    }
  }
  CloseClipboard();
  return out;
}

void write_clipboard(std::string s) {
  // A lone path is more useful to other Windows programs in its native form.
  if (s.size() > 1 && s[0] == '/' && s.find('\n') == std::string::npos) {
    std::wstring n = native(s);
    if (!n.empty() && s.find('/', 1) != std::string::npos && GetFileAttributesW(n.c_str()) != INVALID_FILE_ATTRIBUTES) s = utf8(n);
  }
  std::string crlf;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '\n' && (i == 0 || s[i - 1] != '\r')) crlf += '\r';
    crlf += s[i];
  }
  std::wstring w = wide(crlf);
  if (!OpenClipboard(main_window())) return;
  EmptyClipboard();
  HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
  if (g) {
    memcpy(GlobalLock(g), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(g);
    if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
  }
  CloseClipboard();
}

LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  Window id = (Window)GetWindowLongPtrW(h, GWLP_USERDATA);
  Win *w = win(id);
  if (!w) return DefWindowProcW(h, msg, wp, lp);
  if (w->popup) {
    if (msg == WM_PAINT) {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(h, &ps);
      paint(*w, dc);
      EndPaint(h, &ps);
      return 0;
    }
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(h, msg, wp, lp);
  }
  switch (msg) {
    case WM_CLOSE: client(atom("WM_PROTOCOLS"), (long)atom("WM_DELETE_WINDOW")); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SYSCOMMAND:
      if ((wp & 0xFFF0) == SC_KEYMENU && lp != ' ') return 0;
      break;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(h, &ps);
      paint(*w, dc);
      EndPaint(h, &ps);
      return 0;
    }
    case WM_SIZE:
      if ((wp == SIZE_MINIMIZED) != iconic) {
        iconic = wp == SIZE_MINIMIZED;
        XEvent e{};
        e.xvisibility.type = iconic ? UnmapNotify : MapNotify;
        e.xvisibility.window = id;
        push(e);
      }
      if (wp != SIZE_MINIMIZED && LOWORD(lp) && HIWORD(lp)) {
        XEvent e{};
        e.xconfigure.type = ConfigureNotify;
        e.xconfigure.window = id;
        e.xconfigure.width = LOWORD(lp), e.xconfigure.height = HIWORD(lp);
        push(e);
      }
      return 0;
    case WM_GETMINMAXINFO: {
      RECT r{0, 0, w->minw, w->minh};
      AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
      auto *mm = (MINMAXINFO *)lp;
      mm->ptMinTrackSize.x = r.right - r.left, mm->ptMinTrackSize.y = r.bottom - r.top;
      return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
      unsigned m = mods();
      if (msg == WM_SYSKEYDOWN && wp == VK_F4) break;
      if (wp == VK_INSERT && (m & ShiftMask)) return key(XK_v, ControlMask), 0;
      if (KeySym s = special(wp, lp)) {
        key(s, m);
        return 0;
      }
      bool altgr = (m & ControlMask) && (m & Mod1Mask);
      if ((m & ControlMask) && !altgr) {
        if (wp >= 'A' && wp <= 'Z') {
          key((m & ShiftMask) ? (KeySym)wp : (KeySym)(wp - 'A' + 'a'), m);
          return 0;
        }
        if (wp == VK_INSERT) return key(XK_c, m), 0;
      }
      if (msg == WM_SYSKEYDOWN) break;
      return 0;
    }
    case WM_CHAR: {
      wchar_t c = (wchar_t)wp;
      unsigned m = mods();
      if (c >= 0xD800 && c < 0xDC00) return high_surrogate = c, 0;
      std::wstring s;
      if (c >= 0xDC00 && c < 0xE000) {
        if (!high_surrogate) return 0;
        s = {high_surrogate, c};
        high_surrogate = 0;
      } else {
        if (c < 32 || c == 127) return 0;
        s = std::wstring(1, c);
      }
      if ((m & ControlMask) && (m & Mod1Mask)) m &= ~(ControlMask | Mod1Mask);
      if (m & ControlMask) return 0;
      uint32_t cp = s.size() == 2 ? 0x10000 + ((s[0] - 0xD800) << 10) + (s[1] - 0xDC00) : c;
      key(cp < 256 ? cp : 0x1000000 + cp, m, utf8(s));
      return 0;
    }
    case WM_LBUTTONDOWN: SetCapture(h), button(ButtonPress, Button1, lp); return 0;
    case WM_LBUTTONUP: ReleaseCapture(), button(ButtonRelease, Button1, lp); return 0;
    case WM_MBUTTONDOWN: button(ButtonPress, Button2, lp); return 0;
    case WM_MBUTTONUP: button(ButtonRelease, Button2, lp); return 0;
    case WM_RBUTTONDOWN: button(ButtonPress, Button3, lp); return 0;
    case WM_RBUTTONUP: button(ButtonRelease, Button3, lp); return 0;
    case WM_MOUSEWHEEL: {
      POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(h, &p);
      static int acc = 0;
      acc += GET_WHEEL_DELTA_WPARAM(wp);
      while (acc >= WHEEL_DELTA || acc <= -WHEEL_DELTA) {
        unsigned b = acc > 0 ? Button4 : Button5;
        button(ButtonPress, b, MAKELPARAM(p.x, p.y));
        button(ButtonRelease, b, MAKELPARAM(p.x, p.y));
        acc += acc > 0 ? -WHEEL_DELTA : WHEEL_DELTA;
      }
      return 0;
    }
    case WM_MOUSEMOVE: {
      if (!tracking) {
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
        tracking = TrackMouseEvent(&t);
      }
      if (!queue.empty() && queue.back().type == MotionNotify) queue.pop_back();
      XEvent e{};
      e.xmotion.type = MotionNotify;
      e.xmotion.window = id;
      e.xmotion.time = GetTickCount();
      e.xmotion.x = GET_X_LPARAM(lp), e.xmotion.y = GET_Y_LPARAM(lp);
      e.xmotion.state = mods();
      push(e);
      return 0;
    }
    case WM_MOUSELEAVE: {
      tracking = false;
      XEvent e{};
      e.type = LeaveNotify;
      push(e);
      return 0;
    }
    case WM_DROPFILES: {
      HDROP d = (HDROP)wp;
      std::string list;
      UINT n = DragQueryFileW(d, 0xFFFFFFFF, nullptr, 0);
      for (UINT i = 0; i < n; i++) {
        std::wstring f(32768, 0);
        f.resize(DragQueryFileW(d, i, &f[0], (UINT)f.size()));
        if (f.empty()) continue;
        std::string uri = "file://";
        for (unsigned char c : to_unix(f)) {
          if (isalnum(c) || strchr("/-_.~", c)) uri += (char)c;
          else {
            char b[4];
            snprintf(b, 4, "%%%02X", c);
            uri += b;
          }
        }
        list += uri + "\r\n";
      }
      DragFinish(d);
      if (list.empty()) return 0;
      dropped = list;
      client(atom("XdndEnter"), (long)kDropSource);
      client(atom("XdndDrop"), (long)kDropSource);
      return 0;
    }
    case WM_APP + 1:
      if (LOWORD(lp) == NIN_BALLOONUSERCLICK || LOWORD(lp) == WM_LBUTTONUP) {
        kill((int)GetCurrentProcessId(), 10);
      }
      return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

void pump() {
  MSG m;
  while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }
}

HICON icon() {
  HICON i = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
  return i ? i : LoadIconW(nullptr, IDI_APPLICATION);
}

Window create(int x, int y, int w, int h, bool popup, unsigned long bg) {
  Window id = next_win++;
  Win &wn = wins[id];
  wn.popup = popup, wn.bg = bg;
  DWORD style = popup ? WS_POPUP : WS_OVERLAPPEDWINDOW;
  DWORD ex = popup ? WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT : WS_EX_ACCEPTFILES;
  RECT r{0, 0, w, h};
  AdjustWindowRectEx(&r, style, FALSE, ex);
  int ww = r.right - r.left, wh = r.bottom - r.top;
  if (!popup) {
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    x = wa.left + std::max<int>(0, (wa.right - wa.left - ww) / 2);
    y = wa.top + std::max<int>(0, (wa.bottom - wa.top - wh) / 2);
  }
  wn.h = CreateWindowExW(ex, L"DANWindow", L"DAN", style, x, y, ww, wh, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (!wn.h) return wins.erase(id), 0;
  SetWindowLongPtrW(wn.h, GWLP_USERDATA, (LONG_PTR)id);
  if (popup) {
    wn.w = w, wn.hgt = h;
    wn.px.assign((size_t)w * h, (uint32_t)bg);
  } else {
    main_id = id;
    DragAcceptFiles(wn.h, TRUE);
    if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
      using Fn = HRESULT(WINAPI *)(HWND, DWORD, LPCVOID, DWORD);
      if (auto f = (Fn)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute")) {
        BOOL dark = TRUE;
        f(wn.h, 20, &dark, sizeof dark);
      }
    }
  }
  return id;
}

}  // namespace


struct Display {};
static Display the_display;

HWND dan::main_window() {
  Win *w = win(main_id);
  return w ? w->h : nullptr;
}

bool dan::wait_display(int ms) {
  if (ms > 0 && queue.empty()) MsgWaitForMultipleObjectsEx(0, nullptr, ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
  pump();
  return !queue.empty();
}

void dan::notify(const std::string &title, const std::string &body) {
  static std::mutex mu;
  static bool added = false;
  std::lock_guard<std::mutex> l(mu);
  HWND h = main_window();
  if (!h) return;
  NOTIFYICONDATAW n{};
  n.cbSize = sizeof n;
  n.hWnd = h;
  n.uID = 1;
  n.uFlags = NIF_ICON | NIF_TIP | NIF_INFO | NIF_MESSAGE;
  n.uCallbackMessage = WM_APP + 1;
  n.hIcon = icon();
  wcscpy(n.szTip, L"DAN");
  wcsncpy(n.szInfoTitle, wide(title).c_str(), 63);
  wcsncpy(n.szInfo, wide(body).c_str(), 255);
  n.dwInfoFlags = NIIF_INFO;
  if (!added) added = Shell_NotifyIconW(NIM_ADD, &n);
  else Shell_NotifyIconW(NIM_MODIFY, &n);
}

Display *XOpenDisplay(const char *) {
  SetProcessDPIAware();
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof wc;
  wc.lpfnWndProc = proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = wc.hIconSm = icon();
  wc.lpszClassName = L"DANWindow";
  RegisterClassExW(&wc);
  Atom fs = atom("_NET_WM_STATE_FULLSCREEN");
  set_prop(kRoot, atom("_NET_SUPPORTED"), XA_ATOM, 32, &fs, 1);
  return &the_display;
}
int XCloseDisplay(Display *) {
  if (HWND h = main_window()) {
    NOTIFYICONDATAW n{};
    n.cbSize = sizeof n, n.hWnd = h, n.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &n);
  }
  for (auto &kv : wins)
    if (kv.second.h) SetWindowLongPtrW(kv.second.h, GWLP_USERDATA, 0), DestroyWindow(kv.second.h);
  wins.clear();
  main_id = 0;
  return 0;
}
int DefaultScreen(Display *) { return 0; }
Window DefaultRootWindow(Display *) { return kRoot; }
Window RootWindow(Display *, int) { return kRoot; }
int DefaultDepth(Display *, int) { return 24; }
Visual *DefaultVisual(Display *, int) { return nullptr; }
int DisplayWidth(Display *, int) { return GetSystemMetrics(SM_CXSCREEN); }
int DisplayHeight(Display *, int) { return GetSystemMetrics(SM_CYSCREEN); }
unsigned long BlackPixel(Display *, int) { return 0; }
int ConnectionNumber(Display *) { return kDisplayFd; }
Window XCreateSimpleWindow(Display *, Window, int x, int y, unsigned w, unsigned h, unsigned, unsigned long, unsigned long bg) {
  return create(x, y, w, h, false, bg);
}
Window XCreateWindow(Display *, Window, int x, int y, unsigned w, unsigned h, unsigned, int, unsigned, Visual *, unsigned long,
                     XSetWindowAttributes *a) {
  return create(x, y, w, h, true, a ? a->background_pixel : 0);
}
int XDestroyWindow(Display *, Window id) {
  if (Win *w = win(id)) {
    if (w->h) SetWindowLongPtrW(w->h, GWLP_USERDATA, 0), DestroyWindow(w->h);
    wins.erase(id);
  }
  return 0;
}
int XStoreName(Display *, Window id, const char *n) {
  if (Win *w = win(id)) SetWindowTextW(w->h, wide(n).c_str());
  return 0;
}
int XSetClassHint(Display *, Window, XClassHint *) { return 0; }
void XSetWMNormalHints(Display *, Window id, XSizeHints *s) {
  if (Win *w = win(id)) w->minw = s->min_width, w->minh = s->min_height;
}
int XSelectInput(Display *, Window, long) { return 0; }
Atom XInternAtom(Display *, const char *n, Bool) { return atom(n); }
Status XSetWMProtocols(Display *, Window, Atom *, int) { return 1; }
int XChangeProperty(Display *, Window id, Atom p, Atom type, int fmt, int, const unsigned char *d, int n) {
  if (id == kClipOwner) {
    if (fmt == 8) write_clipboard(std::string((const char *)d, n));
    return 0;
  }
  set_prop(id, p, type, fmt, d, n);
  return 0;
}
int XGetWindowProperty(Display *, Window id, Atom p, long, long len, Bool del, Atom, Atom *type, int *fmt, unsigned long *n,
                       unsigned long *rest, unsigned char **out) {
  *type = 0, *fmt = 0, *n = 0, *rest = 0, *out = nullptr;
  Win *w = win(id);
  if (!w) return 0;
  auto it = w->props.find(p);
  if (it == w->props.end()) return 0;
  Prop &pr = it->second;
  size_t unit = pr.fmt == 32 ? sizeof(long) : 1;
  size_t bytes = std::min(pr.data.size(), (size_t)len * 4);
  *type = pr.type, *fmt = pr.fmt, *n = (unsigned long)(bytes / unit), *rest = (unsigned long)(pr.data.size() - bytes);
  *out = (unsigned char *)calloc(bytes + 1, 1);
  if (bytes) memcpy(*out, pr.data.data(), bytes);
  if (del) w->props.erase(it);
  return 0;
}
int XFree(void *p) { return free(p), 0; }
char *XSetLocaleModifiers(const char *) { return (char *)""; }
XIM XOpenIM(Display *, void *, char *, char *) {
  static _XIM im;
  return &im;
}
XIC XCreateIC(XIM, ...) {
  static _XIC ic;
  return &ic;
}
GC XCreateGC(Display *, Drawable, unsigned long, void *) { return new _XGC; }
int XFreeGC(Display *, GC g) { return delete g, 0; }
int XSetForeground(Display *, GC g, unsigned long c) { return g->fg = c, 0; }
int XFillRectangle(Display *, Drawable id, GC g, int x, int y, unsigned w, unsigned h) {
  Win *wn = win(id);
  if (!wn || wn->px.empty()) return 0;
  for (int j = std::max(0, y); j < std::min(wn->hgt, y + (int)h); j++)
    for (int i = std::max(0, x); i < std::min(wn->w, x + (int)w); i++) wn->px[(size_t)j * wn->w + i] = (uint32_t)g->fg;
  InvalidateRect(wn->h, nullptr, FALSE);
  return 0;
}
int XMapWindow(Display *, Window id) {
  if (Win *w = win(id)) ShowWindow(w->h, w->popup ? SW_SHOWNOACTIVATE : SW_SHOW);
  return 0;
}
int XMapRaised(Display *d, Window id) {
  XMapWindow(d, id);
  return XRaiseWindow(d, id);
}
int XUnmapWindow(Display *, Window id) {
  if (Win *w = win(id)) {
    if (w->full) set_full(*w, false);
    ShowWindow(w->h, SW_HIDE);
  }
  return 0;
}
int XRaiseWindow(Display *, Window id) {
  Win *w = win(id);
  if (!w) return 0;
  if (w->popup) return SetWindowPos(w->h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE), 0;
  if (IsIconic(w->h)) ShowWindow(w->h, SW_RESTORE);
  SetForegroundWindow(w->h);
  return 0;
}
int XMoveResizeWindow(Display *, Window id, int x, int y, unsigned w, unsigned h) {
  if (Win *wn = win(id)) {
    RECT r{0, 0, (LONG)w, (LONG)h};
    AdjustWindowRect(&r, (DWORD)GetWindowLongPtrW(wn->h, GWL_STYLE), FALSE);
    MoveWindow(wn->h, x + r.left, y + r.top, r.right - r.left, r.bottom - r.top, TRUE);
  }
  return 0;
}
Bool XTranslateCoordinates(Display *, Window src, Window, int x, int y, int *ox, int *oy, Window *child) {
  POINT p{x, y};
  if (Win *w = win(src)) ClientToScreen(w->h, &p);
  *ox = p.x, *oy = p.y, *child = 0;
  return 1;
}
int XSetWindowBackground(Display *, Window id, unsigned long c) {
  if (Win *w = win(id)) w->bg = c;
  return 0;
}
Status XGetWindowAttributes(Display *d, Window id, XWindowAttributes *a) {
  if (id == kRoot) return *a = {0, 0, DisplayWidth(d, 0), DisplayHeight(d, 0)}, 1;
  Win *w = win(id);
  if (!w) return 0;
  RECT r;
  GetClientRect(w->h, &r);
  *a = {0, 0, r.right, r.bottom};
  return 1;
}
XImage *XCreateImage(Display *, Visual *, unsigned, int, int, char *data, unsigned w, unsigned h, int, int) {
  auto *im = new XImage{(int)w, (int)h, data, LSBFirst, 32, (int)w * 4, 0xff0000, 0xff00, 0xff};
  return im;
}
XImage *XGetImage(Display *d, Drawable, int x, int y, unsigned w, unsigned h, unsigned long, int) {
  char *data = (char *)calloc((size_t)w * h, 4);
  if (!data) return nullptr;
  HDC scr = GetDC(nullptr), mem = CreateCompatibleDC(scr);
  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof bi.bmiHeader;
  bi.bmiHeader.biWidth = w, bi.bmiHeader.biHeight = -(LONG)h;
  bi.bmiHeader.biPlanes = 1, bi.bmiHeader.biBitCount = 32;
  void *bits = nullptr;
  HBITMAP bm = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (bm) {
    HGDIOBJ old = SelectObject(mem, bm);
    BitBlt(mem, 0, 0, w, h, scr, x, y, SRCCOPY | CAPTUREBLT);
    GdiFlush();
    memcpy(data, bits, (size_t)w * h * 4);
    SelectObject(mem, old);
    DeleteObject(bm);
  }
  DeleteDC(mem);
  ReleaseDC(nullptr, scr);
  if (!bm) return free(data), nullptr;
  return XCreateImage(d, nullptr, 24, ZPixmap, 0, data, w, h, 32, 0);
}
unsigned long XGetPixel(XImage *im, int x, int y) { return ((uint32_t *)im->data)[(size_t)y * im->width + x]; }
int XPutImage(Display *, Drawable id, GC, XImage *im, int, int, int, int, unsigned w, unsigned h) {
  Win *wn = win(id);
  if (!wn) return 0;
  wn->w = w, wn->hgt = h;
  wn->px.assign((uint32_t *)im->data, (uint32_t *)im->data + (size_t)w * h);
  HDC dc = GetDC(wn->h);
  paint(*wn, dc);
  ReleaseDC(wn->h, dc);
  return 0;
}
int XDestroyImage(XImage *im) {
  if (im) free(im->data), delete im;
  return 0;
}
int XFlush(Display *) { return GdiFlush(), 0; }
int XSync(Display *, Bool) { return GdiFlush(), 0; }
int XPending(Display *) {
  if (queue.empty()) pump();
  return (int)queue.size();
}
int XNextEvent(Display *, XEvent *e) {
  while (queue.empty()) wait_display(100);
  *e = queue.front();
  queue.pop_front();
  return 0;
}
Bool XFilterEvent(XEvent *, Window) { return 0; }
Status XSendEvent(Display *, Window to, Bool, long, XEvent *e) {
  if (to == kRoot && e->type == ClientMessage && e->xclient.message_type == atom("_NET_WM_STATE")) {
    if (Win *w = win(e->xclient.window)) {
      long op = e->xclient.data.l[0];
      set_full(*w, op == 2 ? !w->full : op == 1);
    }
  }
  return 1;
}
int XSetSelectionOwner(Display *, Atom sel, Window owner, Time) {
  if (sel != atom("CLIPBOARD")) return 0;
  XEvent e{};
  e.xselectionrequest.type = SelectionRequest;
  e.xselectionrequest.owner = owner;
  e.xselectionrequest.requestor = kClipOwner;
  e.xselectionrequest.selection = sel;
  e.xselectionrequest.target = atom("UTF8_STRING");
  e.xselectionrequest.property = atom("DAN_CLIP");
  push(e);
  return 0;
}
int XConvertSelection(Display *, Atom sel, Atom target, Atom prop, Window req, Time t) {
  XEvent e{};
  e.xselection.type = SelectionNotify;
  e.xselection.requestor = req;
  e.xselection.selection = sel;
  e.xselection.target = target;
  e.xselection.time = t;
  std::string text;
  if (sel == atom("XdndSelection")) text.swap(dropped);
  else if (sel == XA_PRIMARY) {
    // Middle-click pastes the app's own selection.
    XEvent r{};
    r.xselectionrequest.type = SelectionRequest;
    r.xselectionrequest.owner = req;
    r.xselectionrequest.requestor = req;
    r.xselectionrequest.selection = sel;
    r.xselectionrequest.target = target;
    r.xselectionrequest.property = prop;
    push(r);
    e.xselection.property = prop;
    push(e);
    return 0;
  } else text = read_clipboard();
  if (!text.empty()) {
    set_prop(req, prop, target, 8, text.data(), text.size());
    e.xselection.property = prop;
  }
  push(e);
  return 0;
}
int XLookupString(XKeyEvent *e, char *buf, int n, KeySym *ks, void *) {
  if (ks) *ks = e->sym;
  int len = (int)strnlen(e->text, sizeof e->text);
  len = std::min(len, n);
  memcpy(buf, e->text, len);
  return len;
}
int Xutf8LookupString(XIC, XKeyEvent *e, char *buf, int n, KeySym *ks, Status *st) {
  if (st) *st = 0;
  return XLookupString(e, buf, n, ks, nullptr);
}

static int xt_query(Display *, int *, int *, int *, int *) { return 1; }
static int xt_motion(Display *, int, int x, int y, unsigned long) { return SetCursorPos(x, y); }
static int xt_button(Display *, unsigned b, Bool down, unsigned long) {
  INPUT in{};
  in.type = INPUT_MOUSE;
  in.mi.dwFlags = b == 3 ? (down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP)
                  : b == 2 ? (down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP)
                           : (down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP);
  return SendInput(1, &in, sizeof in) == 1;
}
void *dan::xtest_symbol(const char *n) {
  if (!strcmp(n, "XTestQueryExtension")) return (void *)xt_query;
  if (!strcmp(n, "XTestFakeMotionEvent")) return (void *)xt_motion;
  if (!strcmp(n, "XTestFakeButtonEvent")) return (void *)xt_button;
  return nullptr;
}
