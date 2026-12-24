#pragma once
// Linux only. Marks one X11 window as a dialog of another client's window
// (WM_TRANSIENT_FOR): the window manager keeps it above that window and minimises it
// along with it, like an owned popup on Windows. In its own file because Xlib.h
// defines macros (None, Status, Bool, ...) that JUCE headers do not survive.
bool setX11TransientFor(unsigned long window, unsigned long parent);
