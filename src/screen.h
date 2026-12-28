#pragma once
#include "vision.h"

#include <X11/Xlib.h>

// Captures the whole X11 screen.
bool capture_screen(Display *dpy, Image &out);
// Moves the pointer to (x, y) and clicks with XTest. `button` is 1 for left or 3 for right.
std::string xtest_click(Display *dpy, int x, int y, int button, int count);

// A window's frame buffer. On Linux it is shared with the X server when possible, so frames need no copy.
class FrameBuffer {
 public:
  XImage *create(Display *dpy, int w, int h);
  // Waits until the X server has finished reading the last frame.
  void wait(Display *dpy);
  void present(Display *dpy, Window win, GC gc);
  void destroy(Display *dpy);

 private:
  XImage *img_ = nullptr;
#ifndef _WIN32
  struct Seg {
    unsigned long shmseg;
    int shmid;
    char *shmaddr;
    Bool readOnly;
  } seg_{};
  bool shared_ = false;
#endif
  bool pending_ = false;
};
