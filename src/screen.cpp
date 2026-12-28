#include "screen.h"

#include <X11/Xutil.h>
#include <cstdlib>
#include <dlfcn.h>
#ifndef _WIN32
#include <sys/ipc.h>
#include <sys/shm.h>
#endif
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

#ifndef _WIN32
namespace {
struct Shm {
  Bool (*query)(Display *) = nullptr;
  XImage *(*create)(Display *, Visual *, unsigned, int, char *, void *, unsigned, unsigned) = nullptr;
  Status (*attach)(Display *, void *) = nullptr;
  Status (*detach)(Display *, void *) = nullptr;
  Status (*put)(Display *, Drawable, GC, XImage *, int, int, int, int, unsigned, unsigned, Bool) = nullptr;
  bool ok = false;
  Shm() {
    void *lib = dlopen("libXext.so.6", RTLD_NOW);
    if (!lib) return;
    query = (decltype(query))dlsym(lib, "XShmQueryExtension");
    create = (decltype(create))dlsym(lib, "XShmCreateImage");
    attach = (decltype(attach))dlsym(lib, "XShmAttach");
    detach = (decltype(detach))dlsym(lib, "XShmDetach");
    put = (decltype(put))dlsym(lib, "XShmPutImage");
    ok = query && create && attach && detach && put;
  }
};
Shm &shm() {
  static Shm s;
  return s;
}
bool attach_failed = false;
int on_attach_error(Display *, XErrorEvent *) { return attach_failed = true, 0; }
}  // namespace
#endif

XImage *FrameBuffer::create(Display *dpy, int w, int h) {
  destroy(dpy);
  int scr = DefaultScreen(dpy);
#ifndef _WIN32
  Shm &s = shm();
  if (s.ok && s.query(dpy)) {
    seg_ = Seg();
    XImage *im = s.create(dpy, DefaultVisual(dpy, scr), DefaultDepth(dpy, scr), ZPixmap, nullptr, &seg_, w, h);
    if (im && im->bits_per_pixel == 32 && im->bytes_per_line == w * 4) {
      seg_.shmid = shmget(IPC_PRIVATE, (size_t)w * h * 4, IPC_CREAT | 0600);
      void *addr = seg_.shmid >= 0 ? shmat(seg_.shmid, nullptr, 0) : (void *)-1;
      if (addr != (void *)-1) {
        seg_.shmaddr = im->data = (char *)addr;
        XSync(dpy, False);
        attach_failed = false;
        auto old = XSetErrorHandler(on_attach_error);
        bool ok = s.attach(dpy, &seg_);
        XSync(dpy, False);
        XSetErrorHandler(old);
        // Freed once both sides let go of it.
        shmctl(seg_.shmid, IPC_RMID, nullptr);
        if (ok && !attach_failed) {
          shared_ = true;
          return img_ = im;
        }
        shmdt(addr);
      } else if (seg_.shmid >= 0) {
        shmctl(seg_.shmid, IPC_RMID, nullptr);
      }
      im->data = nullptr;
    }
    if (im) XDestroyImage(im);
    s.ok = false;
  }
#endif
  char *data = (char *)std::calloc((size_t)w * h, 4);
  return img_ = XCreateImage(dpy, DefaultVisual(dpy, scr), DefaultDepth(dpy, scr), ZPixmap, 0, data, w, h, 32, 0);
}

void FrameBuffer::wait(Display *dpy) {
  if (pending_) XSync(dpy, False), pending_ = false;
}

void FrameBuffer::present(Display *dpy, Window win, GC gc) {
#ifndef _WIN32
  if (shared_) {
    shm().put(dpy, win, gc, img_, 0, 0, 0, 0, img_->width, img_->height, False);
    pending_ = true;
    XFlush(dpy);
    return;
  }
#endif
  XPutImage(dpy, win, gc, img_, 0, 0, 0, 0, img_->width, img_->height);
  XFlush(dpy);
}

void FrameBuffer::destroy([[maybe_unused]] Display *dpy) {
  if (!img_) return;
#ifndef _WIN32
  if (shared_) {
    shm().detach(dpy, &seg_);
    XSync(dpy, False);
    shmdt(seg_.shmaddr);
    img_->data = nullptr;
    shared_ = pending_ = false;
  }
#endif
  XDestroyImage(img_);
  img_ = nullptr;
}
