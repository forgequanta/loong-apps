/*
 * Linux implementation for @baidu/electron-panel-window 1.0.6.
 *
 * The upstream project (goabstract/electron-panel-window) ships an empty
 * functions_linux.cc; Baidu's closed-source 1.0.6 build adds a small X11
 * implementation.  Symbols and string literals in the original binary show
 * exactly which libX11 calls and EWMH atoms it uses:
 *
 *   XOpenDisplay, XCloseDisplay, XInternAtom, XSendEvent, XSetInputFocus,
 *   XFlush, "_NET_ACTIVE_WINDOW", "_NET_WM_STATE", "_NET_WM_STATE_ABOVE"
 *
 * This file reproduces that behaviour with the standard EWMH client-message
 * protocol (no window manager is required for the calls to succeed):
 *
 *   makeKeyWindow(xid) -> ask the WM to activate the window and give it the
 *                         input focus.
 *   makePanel(xid)     -> EWMH _NET_WM_STATE_ADD _NET_WM_STATE_ABOVE
 *                         (always on top).
 *   makeWindow(xid)    -> EWMH _NET_WM_STATE_REMOVE _NET_WM_STATE_ABOVE
 *                         (back to a normal window).
 *
 * The JavaScript side (index.js) is unchanged: it passes the X11 window id as
 * a Number (window.getNativeWindowHandle().readUInt32LE(0)).
 */

#include "functions.h"

#include <X11/Xlib.h>
#include <string.h>

namespace electron_panel {

namespace {

/* EWMH source indication for normal applications. */
const long kSourceApplication = 1;

unsigned long WindowFromInfo(const Nan::FunctionCallbackInfo<v8::Value> &info) {
  if (info.Length() < 1 || !info[0]->IsNumber()) {
    return 0;
  }
  double value = info[0].As<v8::Number>()->Value();
  if (value <= 0) {
    return 0;
  }
  return static_cast<unsigned long>(value);
}

void SendClientMessage(Display *display, unsigned long window, Atom message_type,
                       long data0, long data1, long data2) {
  XEvent event;
  memset(&event, 0, sizeof(event));
  event.xclient.type = ClientMessage;
  event.xclient.window = static_cast<Window>(window);
  event.xclient.message_type = message_type;
  event.xclient.format = 32;
  event.xclient.data.l[0] = data0;
  event.xclient.data.l[1] = data1;
  event.xclient.data.l[2] = data2;
  event.xclient.data.l[3] = kSourceApplication;
  event.xclient.data.l[4] = 0;

  XSendEvent(display, DefaultRootWindow(display), False,
             SubstructureRedirectMask | SubstructureNotifyMask, &event);
  XFlush(display);
}

/* action: 0 = _NET_WM_STATE_REMOVE, 1 = _NET_WM_STATE_ADD */
void MakeAlwaysOnTop(Display *display, unsigned long window, unsigned long action) {
  Atom wm_state = XInternAtom(display, "_NET_WM_STATE", False);
  Atom wm_state_above = XInternAtom(display, "_NET_WM_STATE_ABOVE", False);
  SendClientMessage(display, window, wm_state, static_cast<long>(action),
                    static_cast<long>(wm_state_above), 0);
}

}  // namespace

NAN_METHOD(MakeKeyWindow) {
  unsigned long window = WindowFromInfo(info);
  if (window == 0) {
    return;
  }

  Display *display = XOpenDisplay(NULL);
  if (display == NULL) {
    return;
  }

  Atom active_window = XInternAtom(display, "_NET_ACTIVE_WINDOW", False);
  SendClientMessage(display, window, active_window, 2 /* pager */,
                    CurrentTime, 0);

  /* Also take the focus directly; harmless when a WM handles it as well. */
  XSetInputFocus(display, static_cast<Window>(window), RevertToParent,
                 CurrentTime);
  XFlush(display);
  XCloseDisplay(display);
}

NAN_METHOD(MakePanel) {
  unsigned long window = WindowFromInfo(info);
  if (window == 0) {
    return;
  }

  Display *display = XOpenDisplay(NULL);
  if (display == NULL) {
    return;
  }
  MakeAlwaysOnTop(display, window, 1 /* _NET_WM_STATE_ADD */);
  XCloseDisplay(display);
}

NAN_METHOD(MakeWindow) {
  unsigned long window = WindowFromInfo(info);
  if (window == 0) {
    return;
  }

  Display *display = XOpenDisplay(NULL);
  if (display == NULL) {
    return;
  }
  MakeAlwaysOnTop(display, window, 0 /* _NET_WM_STATE_REMOVE */);
  XCloseDisplay(display);
}

}  // namespace electron_panel
