// A paste/input target for the X11 tests. It maps one 200x100 window at 0,0 and prints a
// line for everything agentdotool does to it:
//   key <keysym>          a key press (modifiers are reported as their own keys)
//   button <n> <x> <y>    a button press, window-relative
//   fetched <text>        a Ctrl+V that read the CLIPBOARD
//   cached <text>         (-c only) a Ctrl+V answered from its own copy
// With -class NAME it uses that WM_CLASS (to test terminal detection). With -c it caches the clipboard the way remote-desktop clients with delayed rendering
// do: it reads the owner's data only when told the clipboard changed (XFixes) since its
// last read. test/x11-repaste.sh uses that to check agentdotool re-takes the clipboard.
// SPDX-License-Identifier: MIT
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/XKBlib.h>
#include <X11/extensions/Xfixes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
  int caching = argc > 1 && !strcmp(argv[1], "-c");
  const char *cls = argc > 2 && !strcmp(argv[1], "-class") ? argv[2] : "Probe";   // -class NAME
  Display *d = XOpenDisplay(NULL); if (!d) { fprintf(stderr, "no display\n"); return 1; }
  setvbuf(stdout, NULL, _IOLBF, 0);
  Window w = XCreateSimpleWindow(d, DefaultRootWindow(d), 0, 0, 200, 100, 0, 0, 0);
  XClassHint ch = { "probe", (char *)cls }; XSetClassHint(d, w, &ch);
  XStoreName(d, w, "agentdotool probe");
  long pid = getpid();
  XChangeProperty(d, w, XInternAtom(d, "_NET_WM_PID", False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&pid, 1);
  XSelectInput(d, w, KeyPressMask | ButtonPressMask | PropertyChangeMask);
  Atom clip = XInternAtom(d, "CLIPBOARD", False), utf8 = XInternAtom(d, "UTF8_STRING", False), prop = XInternAtom(d, "PROBE_SEL", False);
  int fev, ferr; if (!XFixesQueryExtension(d, &fev, &ferr)) { fprintf(stderr, "no XFixes\n"); return 1; }
  XFixesSelectSelectionInput(d, w, clip, XFixesSetSelectionOwnerNotifyMask);
  XMapRaised(d, w); XFlush(d);
  printf("ready 0x%lx\n", w);
  char *cache = NULL; int dirty = 1;
  for (;;) {
    XEvent e; XNextEvent(d, &e);
    if (e.type == fev + XFixesSelectionNotify) { dirty = 1; continue; }
    if (e.type == ButtonPress) { printf("button %u %d %d\n", e.xbutton.button, e.xbutton.x, e.xbutton.y); continue; }
    if (e.type != KeyPress) continue;
    KeySym ks = XkbKeycodeToKeysym(d, (KeyCode)e.xkey.keycode, 0, 0);
    if (!((e.xkey.state & ControlMask) && (ks == XK_v || ks == XK_V))) {
      const char *name = XKeysymToString(ks);
      printf("key %s\n", name ? name : "?"); continue;
    }
    if (caching && !dirty && cache) { printf("cached %s\n", cache); continue; }
    XConvertSelection(d, clip, utf8, prop, w, e.xkey.time);
    XEvent s; do XNextEvent(d, &s); while (s.type != SelectionNotify);
    if (s.xselection.property == None) { printf("failed\n"); continue; }
    Atom t; int f; unsigned long n, after; unsigned char *data = NULL;
    XGetWindowProperty(d, w, prop, 0, 1 << 20, True, AnyPropertyType, &t, &f, &n, &after, &data);
    free(cache); cache = strndup((char *)data, n); XFree(data); dirty = 0;
    printf("fetched %s\n", cache);
  }
}
