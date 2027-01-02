#include "overlay.h"

#include <algorithm>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/shape.h>
#endif

std::vector<std::string> overlay_lines(const std::string &text, size_t columns, size_t rows) {
  std::vector<std::string> out;
  if (!columns || !rows) return out;
  std::string line;
  size_t count = 0;
  for (size_t i = 0; i < text.size(); i++) {
    unsigned char c = text[i];
    if (c == '\r' || (c < 32 && c != '\n')) continue;
    if (c == '\n' || ((c & 0xc0) != 0x80 && count == columns)) {
      out.push_back(line);
      line.clear(), count = 0;
      if (out.size() == rows) {
        if (i < text.size()) out.back() += "...";
        return out;
      }
    }
    if (c != '\n') {
      line += (char)c;
      if ((c & 0xc0) != 0x80) count++;
    }
  }
  if (!line.empty()) out.push_back(line);
  return out;
}

struct Overlay::Impl {
  std::string status, reply;
  bool expanded = false, listening = false, repaint = true;
  int width = 0;
  bool hotkeys = false, alternate = false;
  std::string warning;
#ifdef _WIN32
  HWND win = nullptr;
  int events = 0;
  HFONT font = nullptr;
  static LRESULT CALLBACK proc(HWND win, UINT msg, WPARAM wp, LPARAM lp) {
    auto *self = reinterpret_cast<Impl *>(GetWindowLongPtrW(win, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
      self = static_cast<Impl *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
      SetWindowLongPtrW(win, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self && msg == WM_HOTKEY) {
      self->events |= wp == 1 ? Talk : wp == 2 ? Mute : Text;
      return 0;
    }
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (self && msg == WM_PAINT) {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(win, &ps);
      RECT r;
      GetClientRect(win, &r);
      HBRUSH bg = CreateSolidBrush(RGB(12, 22, 18));
      FillRect(dc, &r, bg);
      DeleteObject(bg);
      HBRUSH circle = CreateSolidBrush(RGB(18, 42, 30));
      HPEN pen = CreatePen(PS_SOLID, 3, self->listening ? RGB(65, 240, 140) : RGB(150, 165, 155));
      auto old_brush = SelectObject(dc, circle);
      auto old_pen = SelectObject(dc, pen);
      Ellipse(dc, r.right - 63, 1, r.right - 1, 63);
      SelectObject(dc, old_brush), SelectObject(dc, old_pen);
      DeleteObject(circle), DeleteObject(pen);
      auto old_font = SelectObject(dc, self->font);
      SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, RGB(180, 255, 205));
      RECT label{r.right - 64, 0, r.right, 64};
      DrawTextW(dc, L"DAN", -1, &label, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      if (self->expanded) {
        std::string text = self->status + "\n";
        for (auto &line : overlay_lines(self->reply, 42, 6)) text += line + "\n";
        int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0);
        std::wstring wide(n, 0);
        MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), wide.data(), n);
        RECT body{10, 74, r.right - 10, r.bottom - 8};
        DrawTextW(dc, wide.data(), n, &body, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
      }
      SelectObject(dc, old_font);
      EndPaint(win, &ps);
      return 0;
    }
    return DefWindowProcW(win, msg, wp, lp);
  }
#else
  Display *dpy = nullptr;
  Window win = 0;
  GC gc = nullptr;
  XFontSet font = nullptr;
  unsigned num_lock = 0;
  int keys[3]{};
#endif
};

Overlay::Overlay() : impl_(new Impl) {}
Overlay::~Overlay() { close(); }

#ifndef _WIN32
namespace {
bool grab_failed = false;
int (*previous_error)(Display *, XErrorEvent *) = nullptr;
int grab_error(Display *dpy, XErrorEvent *e) {
  if (e->error_code == BadAccess) grab_failed = true;
  else if (previous_error) return previous_error(dpy, e);
  return 0;
}
}
#endif

std::string Overlay::open() {
  if (active()) return "";
  auto &s = *impl_;
  s.width = 0;
#ifdef _WIN32
  WNDCLASSW wc{};
  wc.lpfnWndProc = Impl::proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"DANOverlay";
  if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    return "Could not register the DAN overlay window.";
  s.win = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_LAYERED,
                         wc.lpszClassName, L"DAN overlay", WS_POPUP, GetSystemMetrics(SM_CXSCREEN) - 84, 40,
                         64, 64, nullptr, nullptr, wc.hInstance, &s);
  if (!s.win) return "Could not create the DAN overlay window.";
  s.font = CreateFontW(16, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  if (!s.font || !SetLayeredWindowAttributes(s.win, 0, 235, LWA_ALPHA)) {
    close();
    return "Could not prepare the DAN overlay.";
  }
  auto register_keys = [&](bool alternate) {
    for (int i = 1; i <= 3; i++) {
      UINT key = alternate ? VK_F9 + i - 1 : i == 1 ? 'R' : i == 2 ? 'M' : 'O';
      UINT mods = MOD_CONTROL | (alternate ? MOD_SHIFT : MOD_ALT) | MOD_NOREPEAT;
      if (!RegisterHotKey(s.win, i, mods, key)) {
        DWORD error = GetLastError();
        for (int registered = 1; registered < i; registered++) UnregisterHotKey(s.win, registered);
        return error;
      }
    }
    return (DWORD)ERROR_SUCCESS;
  };
  DWORD hotkey_error = register_keys(false);
  if (hotkey_error == ERROR_HOTKEY_ALREADY_REGISTERED) {
    s.alternate = true;
    hotkey_error = register_keys(true);
    if (hotkey_error == ERROR_SUCCESS)
      s.warning = "Default overlay shortcuts are in use. Using Ctrl+Shift+F9 (talk), "
                  "Ctrl+Shift+F10 (mute) and Ctrl+Shift+F11 (text).";
  }
  s.hotkeys = hotkey_error == ERROR_SUCCESS;
  if (!s.hotkeys)
    s.warning = "Global overlay hotkeys could not be registered (Windows error " + std::to_string(hotkey_error) +
                "). The overlay stays visible. Use /overlay always, /overlay mute, /overlay text or /overlay off in DAN.";
  ShowWindow(s.win, SW_SHOWNOACTIVATE);
#else
  s.dpy = XOpenDisplay(nullptr);
  if (!s.dpy) return "The gaming overlay requires an X11 display (or XWayland).";
  int event, error, major, minor;
  if (!XShapeQueryExtension(s.dpy, &event, &error) || !XShapeQueryVersion(s.dpy, &major, &minor) ||
      major < 1 || (major == 1 && minor < 1)) {
    close();
    return "This display cannot create a click-through overlay.";
  }
  XSetWindowAttributes attrs{};
  attrs.override_redirect = True;
  attrs.background_pixel = 0x0c1612;
  s.win = XCreateWindow(s.dpy, DefaultRootWindow(s.dpy), DisplayWidth(s.dpy, DefaultScreen(s.dpy)) - 84,
                        40, 64, 64, 0, CopyFromParent, InputOutput, CopyFromParent,
                        CWOverrideRedirect | CWBackPixel, &attrs);
  XStoreName(s.dpy, s.win, "DAN overlay");
  XSelectInput(s.dpy, s.win, ExposureMask);
  XShapeCombineRectangles(s.dpy, s.win, ShapeInput, 0, 0, nullptr, 0, ShapeSet, Unsorted);
  s.gc = XCreateGC(s.dpy, s.win, 0, nullptr);
  char **missing = nullptr, *def = nullptr;
  int count = 0;
  s.font = XCreateFontSet(s.dpy, "fixed", &missing, &count, &def);
  if (missing) XFreeStringList(missing);
  if (!s.font) {
    close();
    return "Could not load the overlay font.";
  }
  XModifierKeymap *mods = XGetModifierMapping(s.dpy);
  KeyCode num = XKeysymToKeycode(s.dpy, XK_Num_Lock);
  for (int i = 0; i < 8; i++)
    for (int j = 0; j < mods->max_keypermod; j++)
      if (num && mods->modifiermap[i * mods->max_keypermod + j] == num) s.num_lock |= 1u << i;
  XFreeModifiermap(mods);
  XSync(s.dpy, False);
  grab_failed = false;
  previous_error = XSetErrorHandler(grab_error);
  KeySym symbols[]{XK_r, XK_m, XK_o};
  for (int i = 0; i < 3; i++) {
    s.keys[i] = XKeysymToKeycode(s.dpy, symbols[i]);
    if (!s.keys[i]) { grab_failed = true; continue; }
    for (unsigned extra : {0u, (unsigned)LockMask, s.num_lock, s.num_lock | LockMask})
      XGrabKey(s.dpy, s.keys[i], ControlMask | Mod1Mask | extra, DefaultRootWindow(s.dpy),
               False, GrabModeAsync, GrabModeAsync);
  }
  XSync(s.dpy, False);
  XSetErrorHandler(previous_error);
  if (grab_failed) {
    close();
    return "Overlay hotkeys are already in use. Free Ctrl+Alt+R, Ctrl+Alt+M and Ctrl+Alt+O.";
  }
  XMapRaised(s.dpy, s.win);
  XFlush(s.dpy);
  s.hotkeys = true;
#endif
  s.repaint = true;
  return "";
}

void Overlay::close() {
  auto &s = *impl_;
#ifdef _WIN32
  if (s.win) {
    if (s.hotkeys)
      for (int i = 1; i <= 3; i++) UnregisterHotKey(s.win, i);
    DestroyWindow(s.win);
    s.win = nullptr;
  }
  if (s.font) DeleteObject(s.font), s.font = nullptr;
  s.events = 0;
#else
  if (s.dpy) {
    for (int key : s.keys)
      if (key)
        for (unsigned extra : {0u, (unsigned)LockMask, s.num_lock, s.num_lock | LockMask})
          XUngrabKey(s.dpy, key, ControlMask | Mod1Mask | extra, DefaultRootWindow(s.dpy));
    if (s.font) XFreeFontSet(s.dpy, s.font);
    if (s.gc) XFreeGC(s.dpy, s.gc);
    if (s.win) XDestroyWindow(s.dpy, s.win);
    XCloseDisplay(s.dpy);
  }
  s.dpy = nullptr, s.win = 0, s.gc = nullptr, s.font = nullptr;
  s.num_lock = 0;
  std::fill(std::begin(s.keys), std::end(s.keys), 0);
#endif
  s.hotkeys = s.alternate = false;
  s.warning.clear();
}

bool Overlay::active() const {
#ifdef _WIN32
  return impl_->win != nullptr;
#else
  return impl_->win != 0;
#endif
}

std::string Overlay::hotkey(Event event) const {
  if (!active() || !impl_->hotkeys) return "";
  if (impl_->alternate) {
    if (event == Talk) return "Ctrl+Shift+F9";
    if (event == Mute) return "Ctrl+Shift+F10";
    return "Ctrl+Shift+F11";
  }
  if (event == Talk) return "Ctrl+Alt+R";
  if (event == Mute) return "Ctrl+Alt+M";
  return "Ctrl+Alt+O";
}

const std::string &Overlay::warning() const { return impl_->warning; }

int Overlay::fd() const {
#ifdef _WIN32
  return -1;
#else
  return impl_->dpy ? ConnectionNumber(impl_->dpy) : -1;
#endif
}

int Overlay::poll() {
  if (!active()) return 0;
  auto &s = *impl_;
#ifdef _WIN32
  MSG msg;
  while (PeekMessageW(&msg, s.win, 0, 0, PM_REMOVE)) TranslateMessage(&msg), DispatchMessageW(&msg);
  int events = s.events;
  s.events = 0;
  return events;
#else
  int events = 0;
  XRaiseWindow(s.dpy, s.win);
  XFlush(s.dpy);
  while (XPending(s.dpy)) {
    XEvent e;
    XNextEvent(s.dpy, &e);
    if (e.type == Expose) s.repaint = true;
    if (e.type == KeyPress)
      for (int i = 0; i < 3; i++)
        if ((int)e.xkey.keycode == s.keys[i]) events |= 1 << i;
  }
  return events;
#endif
}

void Overlay::draw(const std::string &status, const std::string &reply, bool expanded, bool listening) {
  if (!active()) return;
  auto &s = *impl_;
  if (!s.repaint && s.status == status && s.reply == reply && s.expanded == expanded && s.listening == listening) return;
  s.status = status, s.reply = reply, s.expanded = expanded, s.listening = listening, s.repaint = false;
  int w = expanded ? 360 : 64, h = expanded ? 220 : 64;
  bool layout = s.width != w;
  s.width = w;
#ifdef _WIN32
  if (layout) {
    SetWindowPos(s.win, HWND_TOPMOST, GetSystemMetrics(SM_CXSCREEN) - w - 20, 40, w, h, SWP_NOACTIVATE);
    HRGN region = CreateEllipticRgn(w - 64, 0, w, 64);
    if (expanded) {
      HRGN body = CreateRoundRectRgn(0, 68, w, h, 12, 12);
      CombineRgn(region, region, body, RGN_OR);
      DeleteObject(body);
    }
    SetWindowRgn(s.win, region, TRUE);
  }
  InvalidateRect(s.win, nullptr, FALSE);
#else
  if (layout) {
    XMoveResizeWindow(s.dpy, s.win, DisplayWidth(s.dpy, DefaultScreen(s.dpy)) - w - 20, 40, w, h);
    Pixmap mask = XCreatePixmap(s.dpy, s.win, w, h, 1);
    GC shape = XCreateGC(s.dpy, mask, 0, nullptr);
    XSetForeground(s.dpy, shape, 0);
    XFillRectangle(s.dpy, mask, shape, 0, 0, w, h);
    XSetForeground(s.dpy, shape, 1);
    XFillArc(s.dpy, mask, shape, w - 64, 0, 64, 64, 0, 360 * 64);
    if (expanded) XFillRectangle(s.dpy, mask, shape, 0, 68, w, h - 68);
    XShapeCombineMask(s.dpy, s.win, ShapeBounding, 0, 0, mask, ShapeSet);
    XFreeGC(s.dpy, shape), XFreePixmap(s.dpy, mask);
  }
  XSetForeground(s.dpy, s.gc, 0x0c1612);
  XFillRectangle(s.dpy, s.win, s.gc, 0, 0, w, h);
  XSetForeground(s.dpy, s.gc, listening ? 0x41f08c : 0x96a59b);
  XSetLineAttributes(s.dpy, s.gc, 3, LineSolid, CapRound, JoinRound);
  XDrawArc(s.dpy, s.win, s.gc, w - 62, 2, 59, 59, 0, 360 * 64);
  XSetForeground(s.dpy, s.gc, 0xb4ffcd);
  int label = Xutf8TextEscapement(s.font, "DAN", 3);
  Xutf8DrawString(s.dpy, s.win, s.font, s.gc, w - 32 - label / 2, 37, "DAN", 3);
  if (expanded) {
    auto lines = overlay_lines(status + "\n" + reply, 42, 8);
    int y = 88;
    for (auto &line : lines) {
      Xutf8DrawString(s.dpy, s.win, s.font, s.gc, 10, y, line.data(), (int)line.size());
      y += 17;
    }
  }
  XFlush(s.dpy);
#endif
}
