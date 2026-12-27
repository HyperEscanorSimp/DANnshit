#pragma once
#include "vision.h"

#include <X11/Xlib.h>

// Captures the whole X11 screen.
bool capture_screen(Display *dpy, Image &out);
// Moves the pointer to (x, y) and clicks with XTest. `button` is 1 for left or 3 for right.
std::string xtest_click(Display *dpy, int x, int y, int button, int count);
