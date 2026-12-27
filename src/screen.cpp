#include "screen.h"

#include <X11/Xutil.h>
#include <dlfcn.h>
#include <unistd.h>

static int shift_of(unsigned long mask) {
  int s = 0;
  while (mask && !(mask & 1)) mask >>= 1, s++;
  return s;
}

bool capture_screen(Display *dpy, Image &out) {
  Window root = DefaultRootWindow(dpy);
  XWindowAttributes wa;
  if (!XGetWindowAttributes(dpy, root, &wa)) return false;
  XImage *im = XGetImage(dpy, root, 0, 0, wa.width, wa.height, AllPlanes, ZPixmap);
  if (!im) return false;
  out.w = wa.width, out.h = wa.height;
  out.rgb.resize((size_t)out.w * out.h * 3);
  unsigned long masks[3] = {im->red_mask, im->green_mask, im->blue_mask};
  int sh[3] = {shift_of(masks[0]), shift_of(masks[1]), shift_of(masks[2])};
  bool fast = im->bits_per_pixel == 32 && im->byte_order == LSBFirst;
  for (int y = 0; y < out.h; y++)
    for (int x = 0; x < out.w; x++) {
      unsigned long px = fast ? ((unsigned int *)(im->data + (size_t)y * im->bytes_per_line))[x] : XGetPixel(im, x, y);
      unsigned char *o = &out.rgb[((size_t)y * out.w + x) * 3];
      for (int c = 0; c < 3; c++) {
        unsigned long m = masks[c] >> sh[c], v = (px & masks[c]) >> sh[c];
        o[c] = m == 255 ? (unsigned char)v : m ? (unsigned char)(v * 255 / m) : 0;
      }
    }
  XDestroyImage(im);
  return true;
}

std::string xtest_click(Display *dpy, int x, int y, int button, int count) {
  // Loaded at run time so building the app needs no extra development package.
  static void *lib = dlopen("libXtst.so.6", RTLD_NOW);
  if (!lib) return "Error: libXtst is not installed.";
  using Query = Bool (*)(Display *, int *, int *, int *, int *);
  using Motion = int (*)(Display *, int, int, int, unsigned long);
  using Button = int (*)(Display *, unsigned int, Bool, unsigned long);
  auto query = (Query)dlsym(lib, "XTestQueryExtension");
  auto motion = (Motion)dlsym(lib, "XTestFakeMotionEvent");
  auto press = (Button)dlsym(lib, "XTestFakeButtonEvent");
  int a, b, c, d;
  if (!query || !motion || !press || !query(dpy, &a, &b, &c, &d)) return "Error: the X server does not support XTest.";
  motion(dpy, DefaultScreen(dpy), x, y, CurrentTime);
  XSync(dpy, False);
  usleep(80000);
  for (int i = 0; i < count; i++) {
    press(dpy, button, True, CurrentTime);
    XSync(dpy, False);
    usleep(40000);
    press(dpy, button, False, CurrentTime);
    XSync(dpy, False);
    usleep(60000);
  }
  return "";
}
