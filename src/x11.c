// agentdotool on an X server — Xvfb in an agent sandbox, a VNC display, any X11 seat.
// SPDX-License-Identifier: MIT
//
// AGENTDOTOOL_X11=:99 selects this backend. The verbs, the wire protocol and the replies are the
// Wayland ones, so a caller says `agentdotool` in both places and stops caring which one it is
// talking to.
//
//   XTEST       keys, buttons and motion. The server treats them as real device input,
//               which XSendEvent does not (clients may ignore send_event events).
//   CLIPBOARD   owned by a hidden window of the daemon, served from memory, INCR for big
//               payloads; the daemon staying alive is what keeps the selection served.
//
// A paste is confirmed here the way it is on Wayland: by WHO read the clipboard. A
// SelectionRequest names the requestor window, and X allocates every client's resource ids
// from one base (id & ~resource_mask), so "the window this paste is aimed at belongs to the
// client that asked" is exact — x11vnc syncing the clipboard to a viewer does not count.
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <regex.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xlibint.h>     // dpy->resource_mask: which bits of an XID are per-client
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#include "agentdotool.h"

static Display *D;
static Window ROOT, OWN;                 // OWN: hidden window that owns our selection
static Atom A_CLIP, A_TARGETS, A_INCR, A_UTF8, A_PROP, A_PID, A_NAME, A_ACTIVE, A_WMCHECK;
static XID client_mask;                  // ~resource_mask: the client part of an XID
static char reply[512];
static bool running;

// ---------- small helpers ----------
static int quiet_errors(Display *d, XErrorEvent *e) { return 0; }   // windows vanish; that is normal
static int io_error(Display *d) { unlink(sock_path()); _exit(1); }  // the X server went away
static void sleep_ms(int ms) { struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000 }; nanosleep(&t, NULL); }
static bool same_client(XID a, XID b) { return a && b && (a & client_mask) == (b & client_mask); }

static long prop_long(Window w, Atom a) {
  Atom t; int f; unsigned long n, after; unsigned char *p = NULL; long v = 0;
  if (XGetWindowProperty(D, w, a, 0, 1, False, AnyPropertyType, &t, &f, &n, &after, &p) == Success && p && n && f == 32)
    v = *(long *)p;
  if (p) XFree(p);
  return v;
}

// ---------- windows ----------
struct xwin { Window id; char cls[64], title[256]; int x, y, w, h, pid; };

static bool describe(Window w, struct xwin *o) {
  XClassHint ch = {0};
  if (!XGetClassHint(D, w, &ch)) return false;      // not a client window
  memset(o, 0, sizeof *o); o->id = w;
  snprintf(o->cls, sizeof o->cls, "%s", ch.res_class ? ch.res_class : "?");
  if (ch.res_name) XFree(ch.res_name);
  if (ch.res_class) XFree(ch.res_class);
  Atom t; int f; unsigned long n, after; unsigned char *p = NULL;
  if (XGetWindowProperty(D, w, A_NAME, 0, 1024, False, A_UTF8, &t, &f, &n, &after, &p) == Success && p && n)
    snprintf(o->title, sizeof o->title, "%s", (char *)p);
  else {
    if (p) { XFree(p); p = NULL; }
    char *name = NULL;
    if (XFetchName(D, w, &name) && name) { snprintf(o->title, sizeof o->title, "%s", name); XFree(name); }
  }
  if (p) XFree(p);
  XWindowAttributes wa; Window child;
  if (XGetWindowAttributes(D, w, &wa)) {
    o->w = wa.width; o->h = wa.height;
    XTranslateCoordinates(D, w, ROOT, 0, 0, &o->x, &o->y, &child);   // root-relative, framed or not
  }
  o->pid = (int)prop_long(w, A_PID);
  return true;
}

// Every viewable client window, bottom of the stack first. A window manager (openbox, in
// the stable-maximise setup) reparents clients into frames, so the walk descends until it
// finds a window with WM_CLASS rather than stopping at the root's children.
static void walk(Window w, struct xwin *out, int *n, int max) {
  Window r, parent, *kids = NULL; unsigned int nk = 0;
  if (!XQueryTree(D, w, &r, &parent, &kids, &nk)) return;
  for (unsigned int i = 0; i < nk && *n < max; i++) {
    XWindowAttributes wa;
    if (!XGetWindowAttributes(D, kids[i], &wa) || wa.map_state != IsViewable || wa.class == InputOnly) continue;
    if (describe(kids[i], &out[*n])) (*n)++;
    else walk(kids[i], out, n, max);
  }
  if (kids) XFree(kids);
}
static int clients(struct xwin *out, int max) { int n = 0; walk(ROOT, out, &n, max); return n; }

// The client window that holds w (w itself, an ancestor, or — for a frame — a descendant).
static bool client_of(Window w, struct xwin *o) {
  for (Window cur = w; cur && cur != ROOT; ) {
    if (describe(cur, o)) return true;
    Window r, parent, *kids = NULL; unsigned int nk = 0;
    if (!XQueryTree(D, cur, &r, &parent, &kids, &nk)) return false;
    for (unsigned int i = 0; i < nk; i++)
      if (describe(kids[i], o)) { XFree(kids); return true; }
    if (kids) XFree(kids);
    cur = parent;
  }
  return false;
}

// Which window keys go to. With a window manager, _NET_ACTIVE_WINDOW says. Without one the
// focus is usually PointerRoot — keys follow the pointer — so the answer is the window under it.
static bool focused(struct xwin *o) {
  if (prop_long(ROOT, A_WMCHECK)) {
    Window a = (Window)prop_long(ROOT, A_ACTIVE);
    if (a && client_of(a, o)) return true;
  }
  Window f; int rev;
  XGetInputFocus(D, &f, &rev);
  if (f != None && f != PointerRoot && f != ROOT && client_of(f, o)) return true;
  Window r, child; int rx, ry, wx, wy; unsigned int m;
  if (XQueryPointer(D, ROOT, &r, &child, &rx, &ry, &wx, &wy, &m) && child) return client_of(child, o);
  return false;
}

static bool win_is(const struct xwin *w, const char *sel) {
  if (!strncmp(sel, "0x", 2)) return w->id == (Window)strtoul(sel, NULL, 16);
  if (!strncmp(sel, "pid:", 4)) return w->pid == atoi(sel + 4);
  if (!strncmp(sel, "proc:", 5)) {
    for (int p = atoi(sel + 5), hop = 0; p > 1 && hop < 16; hop++, p = ppid_of(p))
      if (p == w->pid) return true;
    return false;
  }
  regex_t re;
  if (regcomp(&re, sel, REG_EXTENDED | REG_NOSUB | REG_ICASE)) return false;
  char both[400]; snprintf(both, sizeof both, "%s %s", w->cls, w->title);
  bool ok = !regexec(&re, both, 0, NULL, 0);
  regfree(&re);
  return ok;
}
// Same grammar as on Wayland. Largest first, so a class names an app's main window before
// a small dialog that shares its class.
static int win_select(const char *sel, struct xwin *out, int max) {
  struct xwin all[64]; int n = clients(all, 64), found = 0;
  if (sel && strncmp(sel, "0x", 2) && strncmp(sel, "pid:", 4) && strncmp(sel, "proc:", 5)) {
    regex_t re;                                        // a bad regex is an error, not "no match"
    if (regcomp(&re, sel, REG_EXTENDED | REG_NOSUB)) return -1;
    regfree(&re);
  }
  for (int i = 0; i < n && found < max; i++)
    if (!sel || win_is(&all[i], sel)) out[found++] = all[i];
  for (int i = 1; i < found; i++)                      // insertion sort by area, descending
    for (int j = i; j > 0 && out[j].w * out[j].h > out[j - 1].w * out[j - 1].h; j--) {
      struct xwin t = out[j]; out[j] = out[j - 1]; out[j - 1] = t; }
  return found;
}

// ---------- event pump ----------
static void handle_event(XEvent *e);
// Process X events until done() says so or ms pass. Every wait in this file is this one
// loop, so the clipboard keeps being served while we wait on anything else.
static bool pump(int ms, bool (*done)(void)) {
  uint32_t end = now_ms() + (uint32_t)ms;
  for (;;) {
    while (XPending(D)) { XEvent e; XNextEvent(D, &e); handle_event(&e); }
    if (done && done()) return true;
    int left = (int)(end - now_ms());
    if (left <= 0) return done ? done() : true;
    struct pollfd p = { ConnectionNumber(D), POLLIN, 0 };
    poll(&p, 1, left);
  }
}
static void sync_pump(void) { XSync(D, False); pump(0, NULL); }

// ---------- clipboard: owning it ----------
static struct clipset clip;           // what we offer, one entry per target
static Atom clip_atoms[CLIP_MAX];     // clip.mime[i], interned
static bool owner;
static uint32_t clip_set_at;          // when we last took the clipboard
static int serves;                    // SelectionRequests answered with data, ever
static XID paste_client;              // a window of the client a paste is aimed at, else 0
static bool target_served;
// Clients (by resource-id base) that have read the clipboard since we last took it. A
// client that caches what it read (a remote-desktop client with delayed rendering) will
// not ask again until ownership changes, so a repeat paste must re-take it — see paste.
static XID readers[16]; static int n_readers; static bool readers_full;
static bool has_read(XID w) {
  if (!w) return n_readers > 0 || readers_full;
  for (int i = 0; i < n_readers; i++) if (same_client(readers[i], w)) return true;
  return readers_full;                               // lost track: assume it has
}
static void note_reader(XID w) {
  if (has_read(w) && !readers_full) return;
  if (n_readers < (int)(sizeof readers / sizeof *readers)) readers[n_readers++] = w; else readers_full = true;
}

// An INCR transfer in progress: the requestor deletes the property, we write the next chunk.
struct incr { Window w; Atom prop, type; int k; size_t off; bool active; } xfers[8];
static size_t chunk_max(void) {
  long m = XExtendedMaxRequestSize(D); if (!m) m = XMaxRequestSize(D);
  return (size_t)m * 4 - 1024;
}

static Time server_time(void) {
  // A zero-length append is the standard way to get a timestamp: the PropertyNotify carries it.
  XChangeProperty(D, OWN, A_PROP, XA_STRING, 8, PropModeAppend, NULL, 0);
  for (;;) {
    XEvent e; XWindowEvent(D, OWN, PropertyChangeMask, &e);
    if (e.xproperty.atom == A_PROP) return e.xproperty.time;
  }
}

// Take the clipboard with these contents. The set is moved in: *c is left empty.
static void clip_own(struct clipset *c) {
  clipset_free(&clip); clip = *c; c->n = 0;
  for (int i = 0; i < clip.n; i++) clip_atoms[i] = XInternAtom(D, clip.mime[i], False);
  for (size_t i = 0; i < sizeof xfers / sizeof *xfers; i++) xfers[i].active = false;
  n_readers = 0; readers_full = false;
  XSetSelectionOwner(D, A_CLIP, OWN, server_time());
  owner = XGetSelectionOwner(D, A_CLIP) == OWN;   // a round trip: the server has it
  clip_set_at = now_ms();
  XFlush(D);
  trace("x11 set   %d types, %zu bytes, owner=%d", clip.n, clip.n ? clip.len[0] : 0, owner);
}
static void clip_set(const char *data, size_t len, const char *mime) {
  struct clipset c = {0};
  clipset_text(&c, data, len, mime);
  clip_own(&c);
}
static void clip_clear(void) {
  if (owner) XSetSelectionOwner(D, A_CLIP, None, server_time());
  owner = false; clipset_free(&clip);
  XFlush(D);
}

static void answer(XSelectionRequestEvent *r) {
  XSelectionEvent ev = { .type = SelectionNotify, .display = D, .requestor = r->requestor,
                         .selection = r->selection, .target = r->target, .property = None, .time = r->time };
  Atom prop = r->property ? r->property : r->target;     // obsolete clients pass None
  if (owner && r->selection == A_CLIP) {
    if (r->target == A_TARGETS) {
      Atom list[CLIP_MAX + 1]; int n = 0; list[n++] = A_TARGETS;
      for (int i = 0; i < clip.n; i++) list[n++] = clip_atoms[i];
      XChangeProperty(D, r->requestor, prop, XA_ATOM, 32, PropModeReplace, (unsigned char *)list, n);
      ev.property = prop;
    } else {
      int k = -1;
      for (int i = 0; i < clip.n; i++) if (clip_atoms[i] == r->target) k = i;
      bool ok = k >= 0;
      if (ok && clip.len[k] > chunk_max()) {            // too big for one request: INCR
        for (size_t i = 0; i < sizeof xfers / sizeof *xfers; i++) if (!xfers[i].active) {
          xfers[i] = (struct incr){ r->requestor, prop, r->target, k, 0, true };
          XSelectInput(D, r->requestor, PropertyChangeMask | StructureNotifyMask);
          long sz = (long)clip.len[k];
          XChangeProperty(D, r->requestor, prop, A_INCR, 32, PropModeReplace, (unsigned char *)&sz, 1);
          ev.property = prop; break;
        }
      } else if (ok) {
        XChangeProperty(D, r->requestor, prop, r->target, 8, PropModeReplace, (unsigned char *)clip.data[k], (int)clip.len[k]);
        ev.property = prop;
      }
      if (ev.property != None) {
        serves++; note_reader(r->requestor);
        if (paste_client && same_client(r->requestor, paste_client)) target_served = true;
        trace("x11 send  serve#%d to 0x%lx %s", serves, r->requestor,
              paste_client && same_client(r->requestor, paste_client) ? "<- THE TARGET" : "(someone else)");
      }
    }
  }
  XSendEvent(D, r->requestor, False, NoEventMask, (XEvent *)&ev);
  XFlush(D);
}

static void incr_step(XPropertyEvent *p) {
  if (p->state != PropertyDelete) return;
  for (size_t i = 0; i < sizeof xfers / sizeof *xfers; i++) {
    struct incr *x = &xfers[i];
    if (!x->active || x->w != p->window || x->prop != p->atom) continue;
    if (x->k >= clip.n) { x->active = false; continue; }   // the contents changed under it
    size_t total = clip.len[x->k];
    size_t n = total - x->off < chunk_max() ? total - x->off : chunk_max();
    XChangeProperty(D, x->w, x->prop, x->type, 8, PropModeReplace, (unsigned char *)clip.data[x->k] + x->off, (int)n);
    x->off += n;
    if (!n) x->active = false;                          // the zero-length chunk ends it
    XFlush(D);
  }
}

// ---------- clipboard: reading someone else's ----------
static bool got_notify; static Atom notify_prop;
static bool notify_done(void) { return got_notify; }
static bool prop_new; static bool prop_done(void) { return prop_new; }

static void handle_event(XEvent *e) {
  switch (e->type) {
  case SelectionRequest: answer(&e->xselectionrequest); break;
  case SelectionClear:
    if (e->xselectionclear.selection == A_CLIP) { owner = false; trace("x11 lost the clipboard"); }
    break;
  case SelectionNotify:
    if (e->xselection.requestor == OWN) { got_notify = true; notify_prop = e->xselection.property; }
    break;
  case PropertyNotify:
    if (e->xproperty.window == OWN) { if (e->xproperty.atom == A_PROP && e->xproperty.state == PropertyNewValue) prop_new = true; }
    else incr_step(&e->xproperty);
    break;
  }
}

static int convert_format;             // the last convert's property format: 8, 16 or 32
static char *convert(Atom target, size_t *len, Atom *type_out, int timeout_ms) {   // caller frees
  got_notify = false; convert_format = 0;
  XDeleteProperty(D, OWN, A_PROP);
  XConvertSelection(D, A_CLIP, target, A_PROP, OWN, CurrentTime);
  XFlush(D);
  if (!pump(timeout_ms, notify_done) || notify_prop == None) return NULL;
  Atom t; int f; unsigned long n, after; unsigned char *p = NULL;
  if (XGetWindowProperty(D, OWN, A_PROP, 0, 0x7fffffff, True, AnyPropertyType, &t, &f, &n, &after, &p) != Success) return NULL;
  if (type_out) *type_out = t;
  convert_format = f;
  size_t unit = f == 32 ? sizeof(long) : (size_t)f / 8;
  if (t != A_INCR) {
    char *out = malloc(n * unit + 1); if (p) memcpy(out, p, n * unit); out[n * unit] = 0;
    *len = n * unit; if (p) XFree(p); return out;
  }
  if (p) XFree(p);                                       // INCR: deleting the property started it
  size_t cap = 65536, l = 0; char *out = malloc(cap);
  for (;;) {
    prop_new = false;
    if (!pump(timeout_ms, prop_done)) break;
    p = NULL;
    if (XGetWindowProperty(D, OWN, A_PROP, 0, 0x7fffffff, True, AnyPropertyType, &t, &f, &n, &after, &p) != Success) break;
    size_t sz = n * (f == 32 ? sizeof(long) : (size_t)f / 8);
    if (type_out) *type_out = t;
    convert_format = f;
    if (!sz) { if (p) XFree(p); break; }
    while (l + sz + 1 > cap) { cap *= 2; out = realloc(out, cap); }
    memcpy(out + l, p, sz); l += sz; XFree(p);
  }
  out[l] = 0; *len = l; return out;
}

// --keep-clipboard: everything on the clipboard now, every target, so a paste can put it back.
static void clip_save(struct clipset *out) {
  out->n = 0;
  if (owner) {
    for (int i = 0; i < clip.n; i++) clipset_add(out, clip.mime[i], clip.data[i], clip.len[i]);
    return;
  }
  if (XGetSelectionOwner(D, A_CLIP) == None) return;
  uint32_t deadline = now_ms() + 2000;               // one budget for all targets, not 2 s each
  size_t len = 0; Atom t = None;
  char *list = convert(A_TARGETS, &len, &t, 2000);
  for (size_t i = 0; list && t == XA_ATOM && i < len / sizeof(long); i++) {
    int left = (int)(deadline - now_ms());
    if (left <= 0) break;
    char *name = XGetAtomName(D, (Atom)((long *)list)[i]);
    if (!name) continue;
    size_t dl = 0;
    char *d = clip_meta_target(name) ? NULL : convert((Atom)((long *)list)[i], &dl, NULL, left);
    if (d && convert_format == 8) clipset_add(out, name, d, dl);   // text, images, uri-lists: bytes
    free(d); XFree(name);
  }
  free(list);
  trace("x11 saved %d targets", out->n);
}
static bool no_transfers(void) {
  for (size_t i = 0; i < sizeof xfers / sizeof *xfers; i++) if (xfers[i].active) return false;
  return true;
}
static void clip_put_back(struct clipset *saved) {
  if (saved->n) clip_own(saved); else clip_clear();
}

// ---------- input ----------
// agentdotool's key names are the Wayland backend's evdev names; X wants
// keysym names. A name X does not know must fail loudly: a dropped key that reports
// success is how every arrow and F-key once vanished in silence.
static const struct { const char *name, *sym; } KEYSYMS[] = {
  {"esc","Escape"},{"escape","Escape"},{"backspace","BackSpace"},{"tab","Tab"},{"enter","Return"},
  {"return","Return"},{"ctrl","Control_L"},{"control","Control_L"},{"shift","Shift_L"},
  {"rshift","Shift_R"},{"alt","Alt_L"},{"space","space"},{"capslock","Caps_Lock"},{"home","Home"},
  {"end","End"},{"up","Up"},{"down","Down"},{"left","Left"},{"right","Right"},{"pgup","Prior"},
  {"pgdn","Next"},{"insert","Insert"},{"delete","Delete"},{"super","Super_L"},{"win","Super_L"},
  {"meta","Super_L"},{"kpplus","KP_Add"},{"kpminus","KP_Subtract"},
};
static KeyCode keycode(const char *name) {
  KeySym s = NoSymbol;
  for (size_t i = 0; i < sizeof KEYSYMS / sizeof *KEYSYMS; i++)
    if (!strcasecmp(name, KEYSYMS[i].name)) s = XStringToKeysym(KEYSYMS[i].sym);
  if (s == NoSymbol && (name[0] == 'f' || name[0] == 'F') && atoi(name + 1) >= 1 && atoi(name + 1) <= 24) {
    char fk[8]; snprintf(fk, sizeof fk, "F%d", atoi(name + 1)); s = XStringToKeysym(fk);
  }
  if (s == NoSymbol && strlen(name) == 1) { char c[2] = { (char)tolower((unsigned char)name[0]), 0 }; s = XStringToKeysym(c); }
  if (s == NoSymbol) s = XStringToKeysym(name);          // a keysym name passes through
  return s == NoSymbol ? 0 : XKeysymToKeycode(D, s);
}
static int gap_ms;
static void settle(void) { if (gap_ms) { XFlush(D); sleep_ms(gap_ms); } }
static const char *chord(const char *c) {
  char buf[256]; snprintf(buf, sizeof buf, "%s", c);
  KeyCode codes[8]; int n = 0;
  for (char *tok = strtok(buf, "+"); tok && n < 8; tok = strtok(NULL, "+"))
    if (!(codes[n++] = keycode(tok))) return "unknown key in chord";
  if (!n) return "empty chord";
  for (int i = 0; i < n; i++) { XTestFakeKeyEvent(D, codes[i], True, CurrentTime); settle(); }
  for (int i = n - 1; i >= 0; i--) XTestFakeKeyEvent(D, codes[i], False, CurrentTime);
  XFlush(D);
  return NULL;
}
static int button(const char *b) {
  return !strcasecmp(b, "left") ? 1 : !strcasecmp(b, "middle") ? 2 : !strcasecmp(b, "right") ? 3 : 0;
}

static bool focus_win(const struct xwin *w) {
  // With a window manager, ask it (as a pager would) so its own idea of the active window
  // follows; then set X focus directly, which is all there is without one.
  if (prop_long(ROOT, A_WMCHECK)) {
    XEvent ev = {0};
    ev.xclient.type = ClientMessage; ev.xclient.window = w->id; ev.xclient.message_type = A_ACTIVE;
    ev.xclient.format = 32; ev.xclient.data.l[0] = 2; ev.xclient.data.l[1] = CurrentTime;
    XSendEvent(D, ROOT, False, SubstructureRedirectMask | SubstructureNotifyMask, &ev);
  }
  XRaiseWindow(D, w->id);
  XSetInputFocus(D, w->id, RevertToPointerRoot, CurrentTime);
  sync_pump();
  for (int i = 0; i < 40; i++) {                         // wait for the server to agree, briefly
    struct xwin f;
    if (focused(&f) && f.id == w->id) return true;
    pump(5, NULL);
  }
  return false;
}

// ---------- the command table ----------
#define FAIL(...) do { snprintf(reply, sizeof reply, "-" __VA_ARGS__); return reply; } while (0)
static bool served_target(void) { return target_served; }
static int serves_mark;
static bool served_any(void) { return serves > serves_mark; }

static const char *handle_x(int argc, char **argv, size_t *lens, char **extra, size_t *extra_len) {
  *extra = NULL; *extra_len = 0;
  if (!argc) return "-empty";
  if (argc > 1 && !strcmp(argv[argc - 1], "!force")) argc--;   // no human at this seat: nothing to override
  const char *v = argv[0], *err;
  if (!strcmp(v, "ping")) return "+pong";
  if (!strcmp(v, "stop")) { running = false; return "+stopping"; }
  if (!strcmp(v, "idle")) { snprintf(reply, sizeof reply, "+idle (X display %s: no human seat, the guard does not apply)", DisplayString(D)); return reply; }
  if (!strcmp(v, "outputs")) {
    snprintf(reply, sizeof reply, "+X%s %dx%d+0+0", DisplayString(D),
             DisplayWidth(D, DefaultScreen(D)), DisplayHeight(D, DefaultScreen(D)));
    return reply;
  }
  if (!strcmp(v, "pos")) {
    Window r, c; int x, y, wx, wy; unsigned int m;
    XQueryPointer(D, ROOT, &r, &c, &x, &y, &wx, &wy, &m);
    snprintf(reply, sizeof reply, "+%d %d", x, y); return reply;
  }
  if (!strcmp(v, "move")) {
    if (argc < 3) return "-usage: move X Y [rel]";
    if (argc > 3 && !strcmp(argv[3], "rel")) XTestFakeRelativeMotionEvent(D, atoi(argv[1]), atoi(argv[2]), CurrentTime);
    else XTestFakeMotionEvent(D, -1, atoi(argv[1]), atoi(argv[2]), CurrentTime);
    XFlush(D); return "+ok";
  }
  if (!strcmp(v, "click")) {
    // Timed like a hand, the same as on Wayland (agentdotool.h); settle=0 hold=0 is instant.
    int settle = CLICK_SETTLE_MS, hold = CLICK_HOLD_MS;
    while (argc > 1 && (!strncmp(argv[argc - 1], "hold=", 5) || !strncmp(argv[argc - 1], "settle=", 7))) {
      if (argv[argc - 1][0] == 'h') hold = atoi(argv[argc - 1] + 5); else settle = atoi(argv[argc - 1] + 7);
      argc--;
    }
    const char *b = argc > 1 ? argv[1] : "left";
    int btn = button(b);
    if (!btn) return "-button must be left, right or middle";
    if (argc >= 4) { XTestFakeMotionEvent(D, -1, atoi(argv[2]), atoi(argv[3]), CurrentTime); if (settle > 0) { XFlush(D); sleep_ms(settle); } }
    XTestFakeButtonEvent(D, (unsigned)btn, True, CurrentTime);
    if (hold > 0) { XFlush(D); sleep_ms(hold); }
    XTestFakeButtonEvent(D, (unsigned)btn, False, CurrentTime);
    XFlush(D); return "+ok";
  }
  if (!strcmp(v, "down") || !strcmp(v, "up")) {
    // A button, or (X only) keys — `agentdotool up ctrl alt shift super` releases modifiers a
    // viewer left held, and `agentdotool down ctrl` holds one across clicks.
    if (argc < 2) return "-usage: down|up BUTTON|KEY...";
    for (int i = 1; i < argc; i++) {
      int btn = button(argv[i]);
      if (btn) { XTestFakeButtonEvent(D, (unsigned)btn, v[0] == 'd', CurrentTime); continue; }
      KeyCode k = keycode(argv[i]);
      if (!k) FAIL("unknown button or key: %s", argv[i]);
      XTestFakeKeyEvent(D, k, v[0] == 'd', CurrentTime);
    }
    XFlush(D); return "+ok";
  }
  if (!strcmp(v, "scroll")) {
    if (argc < 3) return "-usage: scroll DX DY";
    double dx = atof(argv[1]), dy = atof(argv[2]);
    // X scrolls in notches (buttons 4-7); a fraction still means at least one.
    int ny = dy ? (int)(dy < 0 ? -dy + 0.5 : dy + 0.5) : 0, nx = dx ? (int)(dx < 0 ? -dx + 0.5 : dx + 0.5) : 0;
    if (dy && !ny) ny = 1;
    if (dx && !nx) nx = 1;
    for (int i = 0; i < ny; i++) { XTestFakeButtonEvent(D, dy > 0 ? 5 : 4, True, CurrentTime); XTestFakeButtonEvent(D, dy > 0 ? 5 : 4, False, CurrentTime); }
    for (int i = 0; i < nx; i++) { XTestFakeButtonEvent(D, dx > 0 ? 7 : 6, True, CurrentTime); XTestFakeButtonEvent(D, dx > 0 ? 7 : 6, False, CurrentTime); }
    XFlush(D); return "+ok";
  }
  if (!strcmp(v, "key")) {
    if (argc < 2) return "-usage: key CHORD [CHORD...] [gap=MS]";
    int last = argc; gap_ms = 0;
    if (argc > 2 && !strncmp(argv[argc - 1], "gap=", 4)) { gap_ms = atoi(argv[argc - 1] + 4); last--; }
    for (int i = 1; i < last; i++) {
      char name[256]; snprintf(name, sizeof name, "%s", argv[i]);
      char *star = strchr(name, '*'); int rep = 1;
      if (star) { *star = 0; rep = atoi(star + 1) > 0 ? atoi(star + 1) : 1; }   // "down*5"
      for (int r = 0; r < rep; r++)
        if ((err = chord(name))) { gap_ms = 0; FAIL("%s: %s", err, argv[i]); }
    }
    gap_ms = 0; return "+ok";
  }
  if (!strcmp(v, "copy")) {
    if (argc < 2) return "-usage: copy TEXT [MIME]";
    clip_set(argv[1], lens[1], argc > 2 && *argv[2] ? argv[2] : NULL);
    if (!owner) return "-could not take the clipboard";
    snprintf(reply, sizeof reply, "+%zu bytes on the clipboard", lens[1]); return reply;
  }
  if (!strcmp(v, "get")) {
    const char *want = argc > 1 && *argv[1] ? argv[1] : NULL;
    if (owner) {                                          // answering from memory avoids asking ourselves
      int k = clipset_pick(&clip, want);
      if (k < 0) return "-the clipboard is empty or owned by nobody";
      *extra = malloc(clip.len[k] + 1); memcpy(*extra, clip.data[k], clip.len[k] + 1); *extra_len = clip.len[k]; return "=";
    }
    size_t len = 0;
    char *t = convert(XInternAtom(D, want ? want : "UTF8_STRING", False), &len, NULL, 2000);
    if (!t && !want) t = convert(XA_STRING, &len, NULL, 2000);
    if (!t) return "-the clipboard is empty or owned by nobody";
    *extra = t; *extra_len = len; return "=";
  }
  if (!strcmp(v, "types")) {
    static char buf[2048]; size_t off = 1; buf[0] = '+';
    if (owner) for (int i = 0; i < clip.n; i++)
      off += (size_t)snprintf(buf + off, sizeof buf - off, "%s%s", i ? "\n" : "", clip.mime[i]);
    else {
      size_t len = 0; Atom t = None; char *d = convert(A_TARGETS, &len, &t, 2000);
      for (size_t i = 0; d && t == XA_ATOM && i < len / sizeof(long) && off < sizeof buf - 128; i++) {
        char *nm = XGetAtomName(D, (Atom)((long *)d)[i]);
        if (nm) { off += (size_t)snprintf(buf + off, sizeof buf - off, "%s%s", off > 1 ? "\n" : "", nm); XFree(nm); }
      }
      free(d);
    }
    if (off == 1) return "-nothing on the clipboard";
    buf[off] = 0; return buf;
  }
  if (!strcmp(v, "win")) {
    struct xwin ws[64];
    int n = win_select(argc > 1 && *argv[1] ? argv[1] : NULL, ws, 64);
    if (n < 0) return "-bad regex";
    if (!n) return "-no window matches";
    static char buf[16384]; size_t off = 1; buf[0] = '+';
    for (int i = 0; i < n && off < sizeof buf - 400; i++)
      off += (size_t)snprintf(buf + off, sizeof buf - off, "%s0x%lx\t%dx%d+%d+%d\t%d\t%s\t%s", i ? "\n" : "",
                              ws[i].id, ws[i].w, ws[i].h, ws[i].x, ws[i].y, ws[i].pid, ws[i].cls, ws[i].title);
    buf[off] = 0; return buf;
  }
  if (!strcmp(v, "focus")) {
    struct xwin w;
    if (argc > 1 && *argv[1]) {
      int n = win_select(argv[1], &w, 1);
      if (n < 0) return "-bad regex";
      if (!n) FAIL("no window matches %s", argv[1]);
      if (!focus_win(&w)) FAIL("could not focus %s %s", w.cls, w.title);
    } else if (!focused(&w)) return "-nothing has focus";
    snprintf(reply, sizeof reply, "+%s\t%s\t%d\t0x%lx", w.cls, w.title, w.pid, w.id); return reply;
  }
  if (!strcmp(v, "size")) {                              // X only: a WM-less display has nobody else to ask
    if (argc < 4) return "-usage: size WIN W H";
    struct xwin w;
    int n = win_select(argv[1], &w, 1);
    if (n <= 0) FAIL("no window matches %s", argv[1]);
    XResizeWindow(D, w.id, (unsigned)atoi(argv[2]), (unsigned)atoi(argv[3]));
    sync_pump();
    snprintf(reply, sizeof reply, "+0x%lx resize to %sx%s requested", w.id, argv[2], argv[3]); return reply;
  }
  if (!strcmp(v, "paste")) {
    if (argc < 2) return "-usage: paste TEXT [CHORD] [enter|no] [EXPECT] [TO] [restore|no]";
    const char *ch = argc > 2 && *argv[2] ? argv[2] : "auto";
    bool press_enter = argc > 3 && !strcmp(argv[3], "enter");
    const char *expect = argc > 4 && *argv[4] ? argv[4] : NULL;
    const char *to = argc > 5 && *argv[5] ? argv[5] : NULL;
    bool restore = argc > 6 && !strcmp(argv[6], "restore");
    bool keep = argc > 7 && !strcmp(argv[7], "keep");
    // Same order as on Wayland: resolve, guard, clipboard, raise, keys. A refusal changes nothing.
    struct xwin target = {0}, cur = {0};
    bool have_target = false, have_focus = focused(&cur);
    if (to) {
      int n = win_select(to, &target, 1);
      if (n < 0) return "-bad --to regex";
      if (!n) FAIL("no window matches %s", to);
      have_target = true;
    }
    const struct xwin *aimed = have_target ? &target : have_focus ? &cur : NULL;
    if (expect) {
      if (!aimed) return "-refusing: nothing has focus";
      if (!win_is(aimed, expect))
        FAIL("refusing: %s '%s' '%.40s' (0x%lx), not %s", have_target ? "--to resolves to" : "focus is",
             aimed->cls, aimed->title, aimed->id, expect);
    }
    serves_mark = serves; target_served = false;
    paste_client = aimed ? aimed->id : 0;
    // Already offering exactly this text that the target has NOT read yet (a `agentdotool copy`
    // earlier in the flow)? Keep it, and the time it has been up counts toward the settle
    // below. Once the target has read it, keeping it is wrong: a client that caches the
    // clipboard (remote-desktop clients with delayed rendering, e.g. Citrix Workspace)
    // pastes its cached copy and never asks again until ownership changes, so the text
    // lands while agentdotool sees no read and says "not pasted". Re-taking the clipboard makes the
    // client notice a change and fetch on the paste, which is the read we verify.
    // test/x11-repaste.sh reproduces it with test/cacher.c.
    // --keep-clipboard saves what is there now and puts it back once the target has read
    // the text (or the paste failed). Every path from here on ends at `out`.
    struct clipset saved = {0};
    if (keep) clip_save(&saved);
    bool same = owner && clip.n > 1 && clip.len[0] == lens[1] && !memcmp(clip.data[0], argv[1], lens[1]);
    if (!same || has_read(paste_client)) clip_set(argv[1], lens[1], NULL);
    bool delivered = false;
    if (!owner) { paste_client = 0; snprintf(reply, sizeof reply, "-could not take the clipboard"); goto out; }
    if (have_target && !focus_win(&target)) { paste_client = 0; snprintf(reply, sizeof reply, "-could not focus %s", target.cls); goto out; }
    // Remote-desktop clients with delayed rendering (Citrix Workspace is one) forward
    // "the clipboard changed" and the keystroke on separate channels, so a chord sent too
    // soon reaches the remote app first and it pastes its CACHED previous value. Nothing
    // local says when the remote side has caught up, so AGENTDOTOOL_X11_SETTLE_MS adds a wait,
    // counted from when the clipboard was taken (a copy-then-paste flow pays nothing).
    // Measured against such a client: 0 ms 16/20, 100 ms 37/40, 200 ms 39/40, 300 ms 40/40.
    // Default 0: an ordinary X client reads the selection when it sees the chord. The read
    // is still checked either way: one that never comes is `not pasted`, not success.
    if (!strcmp(ch, "auto")) ch = aimed && is_terminal(aimed->cls, aimed->pid) ? "ctrl+shift+v" : "ctrl+v";
    int settle = getenv("AGENTDOTOOL_X11_SETTLE_MS") ? atoi(getenv("AGENTDOTOOL_X11_SETTLE_MS")) : 0;
    int waited = (int)(now_ms() - clip_set_at);
    if (settle > waited) pump(settle - waited, NULL);
    trace("x11 chord %s after %d ms settle", ch, settle > waited ? settle : waited);
    if ((err = chord(ch))) { paste_client = 0; snprintf(reply, sizeof reply, "-%s: %s", err, ch); goto out; }
    delivered = pump(2000, paste_client ? served_target : served_any);
    paste_client = 0;
    if (!delivered) {
      if (restore && have_target && have_focus) focus_win(&cur);
      snprintf(reply, sizeof reply, "-not pasted: %s '%.40s' never read the clipboard after %s%s", aimed ? aimed->cls : "the focused window",
               aimed ? aimed->title : "", ch, press_enter ? "; Enter was not sent" : "");
      goto out;
    }
    if (press_enter && (err = chord("enter"))) { snprintf(reply, sizeof reply, "-%s", err); goto out; }
    if (restore && have_target && have_focus) focus_win(&cur);
    snprintf(reply, sizeof reply, "+pasted %zu bytes into %s (%s)%s%s", lens[1], aimed ? aimed->cls : "the focused window",
             ch, aimed ? "" : " [unverified: no window to check the reader against]",
             restore && have_target && have_focus ? ", focus restored" : "");
  out:
    if (keep) {
      // The target's read is complete once answered (or its INCR transfer is under way:
      // that one is served from the entry it started on). Without a known target the read
      // was anybody's, so the text stays up a little longer.
      if (delivered && !aimed) pump(300, NULL);
      pump(2000, no_transfers);                         // a big payload still going out in INCR chunks
      clip_put_back(&saved);
      clipset_free(&saved);
      if (reply[0] == '+') strncat(reply, ", clipboard restored", sizeof reply - strlen(reply) - 1);
    }
    return reply;
  }
  FAIL("unknown verb '%s'", v);
}

int x11_daemon_main(const char *display) {
  XSetErrorHandler(quiet_errors);
  XSetIOErrorHandler(io_error);
  D = XOpenDisplay(display);
  if (!D) die("cannot open X display %s", display);
  int ev, er, maj, min;
  if (!XTestQueryExtension(D, &ev, &er, &maj, &min)) die("X display %s has no XTEST", display);
  XTestGrabControl(D, True);                             // keep working while another client grabs the server
  ROOT = DefaultRootWindow(D);
  client_mask = ~D->resource_mask;
  OWN = XCreateSimpleWindow(D, ROOT, -10, -10, 1, 1, 0, 0, 0);
  XSelectInput(D, OWN, PropertyChangeMask);
  A_CLIP = XInternAtom(D, "CLIPBOARD", False);    A_TARGETS = XInternAtom(D, "TARGETS", False);
  A_INCR = XInternAtom(D, "INCR", False);         A_UTF8 = XInternAtom(D, "UTF8_STRING", False);
  A_PROP = XInternAtom(D, "AGENTDOTOOL_SELECTION", False); A_PID = XInternAtom(D, "_NET_WM_PID", False);
  A_NAME = XInternAtom(D, "_NET_WM_NAME", False);  A_ACTIVE = XInternAtom(D, "_NET_ACTIVE_WINDOW", False);
  A_WMCHECK = XInternAtom(D, "_NET_SUPPORTING_WM_CHECK", False);
  XFlush(D);

  int lfd = listen_sock();
  running = true;
  while (running) {
    pump(0, NULL);
    struct pollfd p[2] = { { ConnectionNumber(D), POLLIN, 0 }, { lfd, POLLIN, 0 } };
    if (poll(p, 2, -1) < 0 && errno != EINTR) break;
    if (p[1].revents & POLLIN) {
      int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
      if (cfd >= 0) { serve(cfd, handle_x); close(cfd); }
    }
  }
  unlink(sock_path());
  return 0;
}
