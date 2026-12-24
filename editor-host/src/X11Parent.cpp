#include "X11Parent.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>

bool setX11TransientFor(unsigned long window, unsigned long parent)
{
    // A connection of its own: a window property can be set from any client.
    Display* display = XOpenDisplay(nullptr);
    if (display == nullptr) return false;
    XSetTransientForHint(display, window, parent);
    XCloseDisplay(display);   // flushes
    return true;
}
