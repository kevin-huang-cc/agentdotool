// A clipboard owner for the X11 tests: it takes CLIPBOARD the way an ordinary app does,
// offering TEXT as UTF8_STRING and HTML as text/html, and serves them until it is killed
// or loses the selection. test/x11-keep.sh uses it to check --keep-clipboard puts
// somebody else's clipboard back, every type of it.
//   owner TEXT HTML
// SPDX-License-Identifier: MIT
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
  if (argc < 3) { fprintf(stderr, "usage: owner TEXT HTML\n"); return 2; }
  Display *d = XOpenDisplay(NULL); if (!d) { fprintf(stderr, "no display\n"); return 1; }
  setvbuf(stdout, NULL, _IOLBF, 0);
  Window w = XCreateSimpleWindow(d, DefaultRootWindow(d), 0, 0, 1, 1, 0, 0, 0);
  Atom clip = XInternAtom(d, "CLIPBOARD", False), targets = XInternAtom(d, "TARGETS", False);
  Atom utf8 = XInternAtom(d, "UTF8_STRING", False), html = XInternAtom(d, "text/html", False);
  XSetSelectionOwner(d, clip, w, CurrentTime);
  if (XGetSelectionOwner(d, clip) != w) { fprintf(stderr, "could not own CLIPBOARD\n"); return 1; }
  printf("owned\n");
  for (;;) {
    XEvent e; XNextEvent(d, &e);
    if (e.type == SelectionClear) { printf("lost\n"); return 0; }
    if (e.type != SelectionRequest) continue;
    XSelectionRequestEvent *r = &e.xselectionrequest;
    XSelectionEvent ev = { .type = SelectionNotify, .display = d, .requestor = r->requestor,
                           .selection = r->selection, .target = r->target, .property = r->property, .time = r->time };
    if (r->target == targets) {
      Atom list[] = { targets, utf8, html };
      XChangeProperty(d, r->requestor, r->property, XA_ATOM, 32, PropModeReplace, (unsigned char *)list, 3);
    } else if (r->target == utf8 || r->target == html) {
      const char *s = r->target == utf8 ? argv[1] : argv[2];
      XChangeProperty(d, r->requestor, r->property, r->target, 8, PropModeReplace, (const unsigned char *)s, (int)strlen(s));
    } else ev.property = None;
    XSendEvent(d, r->requestor, False, NoEventMask, (XEvent *)&ev);
    XFlush(d);
  }
}
