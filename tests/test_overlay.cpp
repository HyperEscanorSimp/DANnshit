#include "overlay.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdio>
#include <string>
#include <chrono>
#include <thread>
#ifndef _WIN32
#include <X11/Xlib.h>
#include <X11/extensions/shape.h>
#include <X11/keysym.h>
#endif

int main(int argc, char **) {
  assert(overlay_lines("hello world", 6, 3) == (std::vector<std::string>{"hello ", "world"}));
  assert(overlay_lines("one\ntwo\nthree", 42, 2) == (std::vector<std::string>{"one", "two..."}));
  assert(overlay_lines("a\n\nb", 42, 4) == (std::vector<std::string>{"a", "", "b"}));
  assert(overlay_lines("abcd", 2, 1) == (std::vector<std::string>{"ab..."}));
  assert(overlay_lines("\xc3\xa9\xc3\xa9\xc3\xa9", 2, 2) == (std::vector<std::string>{"\xc3\xa9\xc3\xa9", "\xc3\xa9"}));
  assert(overlay_lines("abc", 0, 1).empty());
  assert(overlay_lines("abc", 1, 0).empty());
  assert(overlay_lines("", 42, 6).empty());
  Overlay overlay;
  assert(!overlay.active());
  assert(overlay.poll() == 0);
  if (argc > 1) {
    std::string error = overlay.open();
    if (!error.empty()) {
      std::fprintf(stderr, "%s\n", error.c_str());
      return 1;
    }
    assert(overlay.active());
    overlay.draw("Listening...", "A reply", false, true);
    overlay.draw("Working...", "A longer reply\nsecond line", true, false);
#ifndef _WIN32
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    Display *dpy = XOpenDisplay(nullptr);
    assert(dpy);
    Window root, parent, *children = nullptr;
    unsigned count = 0;
    assert(XQueryTree(dpy, DefaultRootWindow(dpy), &root, &parent, &children, &count));
    bool found = false;
    Window overlay_window = 0;
    for (unsigned i = 0; i < count; i++) {
      char *name = nullptr;
      if (XFetchName(dpy, children[i], &name) && name) {
        if (std::string(name) == "DAN overlay") {
          found = true;
          overlay_window = children[i];
          int n, ordering;
          XRectangle *rects = XShapeGetRectangles(dpy, children[i], ShapeInput, &n, &ordering);
          assert(n == 0);
          if (rects) XFree(rects);
          XWindowAttributes attrs;
          assert(XGetWindowAttributes(dpy, children[i], &attrs));
          assert(attrs.override_redirect);
          assert(attrs.width == 360 && attrs.height == 220);
        }
        XFree(name);
      }
    }
    if (children) XFree(children);
    assert(found);
    // A second instance must fail cleanly instead of terminating on BadAccess.
    Overlay second;
    assert(!second.open().empty());
    assert(!second.active());
    XEvent e{};
    e.xkey.type = KeyPress;
    e.xkey.display = dpy;
    e.xkey.window = overlay_window;
    e.xkey.keycode = XKeysymToKeycode(dpy, XK_m);
    e.xkey.state = ControlMask | Mod1Mask;
    XSendEvent(dpy, e.xkey.window, False, NoEventMask, &e);
    XSync(dpy, False);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    assert(overlay.poll() == Overlay::Mute);
    XCloseDisplay(dpy);
#endif
    overlay.close();
    assert(!overlay.active());
    assert(overlay.fd() == -1);
    assert(overlay.open().empty());
    overlay.close();
  }
  std::puts("test_overlay: OK");
}
