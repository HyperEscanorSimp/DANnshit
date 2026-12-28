// The subset of Xlib DAN's window code uses, implemented with Win32 in windows/window.cpp.
#pragma once
#include <stdint.h>

typedef unsigned long long XID;
typedef XID Window;
typedef XID Drawable;
typedef unsigned long Atom;
typedef unsigned long KeySym;
typedef unsigned long Time;
typedef int Bool;
typedef int Status;
struct Display;
struct _XGC;
typedef struct _XGC *GC;
struct _XIC;
typedef struct _XIC *XIC;
struct _XIM;
typedef struct _XIM *XIM;
struct Visual;

#define True 1
#define False 0
#define None 0L
#define Success 0
#define CurrentTime 0L
#define AnyPropertyType 0L
#define CopyFromParent 0L
#define InputOutput 1
#define NoEventMask 0L
#define AllPlanes (~0UL)
#define ZPixmap 2
#define LSBFirst 0
#define PropModeReplace 0
#define CWBackPixel 2
#define CWOverrideRedirect 512
#define PMinSize 16

#define KeyPress 2
#define ButtonPress 4
#define ButtonRelease 5
#define MotionNotify 6
#define LeaveNotify 8
#define Expose 12
#define VisibilityNotify 15
#define UnmapNotify 18
#define MapNotify 19
#define VisibilityFullyObscured 2
#define ConfigureNotify 22
#define PropertyNotify 28
#define SelectionRequest 30
#define SelectionNotify 31
#define ClientMessage 33

#define KeyPressMask 1L
#define ButtonPressMask 4L
#define ButtonReleaseMask 8L
#define LeaveWindowMask 32L
#define PointerMotionMask 64L
#define ExposureMask 32768L
#define VisibilityChangeMask 65536L
#define StructureNotifyMask 131072L
#define SubstructureNotifyMask 524288L
#define SubstructureRedirectMask 1048576L
#define PropertyChangeMask 4194304L

#define ShiftMask 1
#define LockMask 2
#define ControlMask 4
#define Mod1Mask 8
#define Button1Mask 256
#define Button1 1
#define Button2 2
#define Button3 3
#define Button4 4
#define Button5 5

#define XNInputStyle "inputStyle"
#define XNClientWindow "clientWindow"
#define XNFocusWindow "focusWindow"
#define XIMPreeditNothing 8L
#define XIMStatusNothing 0x400L

struct XKeyEvent {
  int type;
  Window window;
  Time time;
  int x, y;
  unsigned state;
  unsigned keycode;
  KeySym sym;
  char text[8];
};
struct XButtonEvent {
  int type;
  Window window;
  Time time;
  int x, y;
  unsigned state;
  unsigned button;
};
struct XMotionEvent {
  int type;
  Window window;
  Time time;
  int x, y;
  unsigned state;
};
struct XConfigureEvent {
  int type;
  Window window;
  int x, y, width, height;
};
struct XVisibilityEvent {
  int type;
  Window window;
  int state;
};
struct XPropertyEvent {
  int type;
  Window window;
  Atom atom;
};
struct XSelectionEvent {
  int type;
  Window requestor;
  Atom selection, target, property;
  Time time;
};
struct XSelectionRequestEvent {
  int type;
  Window owner, requestor;
  Atom selection, target, property;
  Time time;
};
struct XClientMessageEvent {
  int type;
  Window window;
  Atom message_type;
  int format;
  union {
    long l[5];
  } data;
};
union XEvent {
  int type;
  XKeyEvent xkey;
  XButtonEvent xbutton;
  XMotionEvent xmotion;
  XConfigureEvent xconfigure;
  XVisibilityEvent xvisibility;
  XPropertyEvent xproperty;
  XSelectionEvent xselection;
  XSelectionRequestEvent xselectionrequest;
  XClientMessageEvent xclient;
};

struct XImage {
  int width, height;
  char *data;
  int byte_order, bits_per_pixel, bytes_per_line;
  unsigned long red_mask, green_mask, blue_mask;
};
struct XWindowAttributes {
  int x, y, width, height;
};
struct XSetWindowAttributes {
  unsigned long background_pixel;
  Bool override_redirect;
};
struct XClassHint {
  char *res_name, *res_class;
};
struct XSizeHints {
  long flags;
  int min_width, min_height;
};

Display *XOpenDisplay(const char *);
int XCloseDisplay(Display *);
int DefaultScreen(Display *);
Window DefaultRootWindow(Display *);
Window RootWindow(Display *, int);
int DefaultDepth(Display *, int);
Visual *DefaultVisual(Display *, int);
int DisplayWidth(Display *, int);
int DisplayHeight(Display *, int);
unsigned long BlackPixel(Display *, int);
int ConnectionNumber(Display *);
Window XCreateSimpleWindow(Display *, Window, int, int, unsigned, unsigned, unsigned, unsigned long, unsigned long);
Window XCreateWindow(Display *, Window, int, int, unsigned, unsigned, unsigned, int, unsigned, Visual *, unsigned long,
                     XSetWindowAttributes *);
int XDestroyWindow(Display *, Window);
int XStoreName(Display *, Window, const char *);
int XSetClassHint(Display *, Window, XClassHint *);
void XSetWMNormalHints(Display *, Window, XSizeHints *);
int XSelectInput(Display *, Window, long);
Atom XInternAtom(Display *, const char *, Bool);
Status XSetWMProtocols(Display *, Window, Atom *, int);
int XChangeProperty(Display *, Window, Atom, Atom, int, int, const unsigned char *, int);
int XGetWindowProperty(Display *, Window, Atom, long, long, Bool, Atom, Atom *, int *, unsigned long *, unsigned long *,
                       unsigned char **);
int XFree(void *);
char *XSetLocaleModifiers(const char *);
XIM XOpenIM(Display *, void *, char *, char *);
XIC XCreateIC(XIM, ...);
GC XCreateGC(Display *, Drawable, unsigned long, void *);
int XFreeGC(Display *, GC);
int XSetForeground(Display *, GC, unsigned long);
int XFillRectangle(Display *, Drawable, GC, int, int, unsigned, unsigned);
int XMapWindow(Display *, Window);
int XMapRaised(Display *, Window);
int XUnmapWindow(Display *, Window);
int XRaiseWindow(Display *, Window);
int XMoveResizeWindow(Display *, Window, int, int, unsigned, unsigned);
Bool XTranslateCoordinates(Display *, Window, Window, int, int, int *, int *, Window *);
int XSetWindowBackground(Display *, Window, unsigned long);
Status XGetWindowAttributes(Display *, Window, XWindowAttributes *);
XImage *XCreateImage(Display *, Visual *, unsigned, int, int, char *, unsigned, unsigned, int, int);
XImage *XGetImage(Display *, Drawable, int, int, unsigned, unsigned, unsigned long, int);
unsigned long XGetPixel(XImage *, int, int);
int XPutImage(Display *, Drawable, GC, XImage *, int, int, int, int, unsigned, unsigned);
int XDestroyImage(XImage *);
int XFlush(Display *);
int XSync(Display *, Bool);
int XPending(Display *);
int XNextEvent(Display *, XEvent *);
Bool XFilterEvent(XEvent *, Window);
Status XSendEvent(Display *, Window, Bool, long, XEvent *);
int XSetSelectionOwner(Display *, Atom, Window, Time);
int XConvertSelection(Display *, Atom, Atom, Atom, Window, Time);
int XLookupString(XKeyEvent *, char *, int, KeySym *, void *);
int Xutf8LookupString(XIC, XKeyEvent *, char *, int, KeySym *, Status *);
