// agentdotool — verified input and clipboard for AI agents on Wayland (and X11), in one tool.
// SPDX-License-Identifier: MIT
//
// Why this exists: putting text and clicks into windows used to take ydotool (a uinput
// daemon) plus wl-clipboard plus hyprctl, and the one verb an agent reaches for first —
// `ydotool type` — is the slowest and least reliable of the lot (40 ms per character,
// measured 2026-11-11, against ~10 ms for a paste of any length). This speaks Wayland
// protocols that wlroots-family compositors (Hyprland, Sway, river, …) implement, so there
// is no uinput, no root, no compositor plugin and no version-pinned ABI:
//
//   zwlr_virtual_pointer_v1     motion, buttons, scroll
//   zwp_virtual_keyboard_v1     keys and chords
//   zwlr_data_control_v1        clipboard read and write
//   zxdg_output_v1              logical screen layout, so coordinates mean one thing
//
// A resident daemon holds those objects open. That is what makes a call ~0.5 ms instead of
// the ~5 ms a fresh Wayland connection costs — and the clipboard needs it anyway, because
// whoever offers a selection must stay alive to serve it (the reason wl-copy forks).
// The daemon starts itself on first use; `agentdotool stop` ends it.
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <regex.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "wlr-virtual-pointer-unstable-v1.h"
#include "virtual-keyboard-unstable-v1.h"
#include "wlr-data-control-unstable-v1.h"
#include "xdg-output-unstable-v1.h"
#include "ext-idle-notify-v1.h"
#include "agentdotool.h"

#ifndef AGENTDOTOOL_VERSION
#define AGENTDOTOOL_VERSION "dev"
#endif
#define MAX_OUTPUTS 8
#define MAX_CLIENTS 16
#define MAX_MSG (8 * 1024 * 1024)      // a paste can be a whole file
#define BTN_LEFT 0x110
#define BTN_RIGHT 0x111
#define BTN_MIDDLE 0x112


// ---------- evdev keycodes, by name ----------
static const struct { const char *name; int code; } KEYS[] = {
  {"esc",1},{"escape",1},{"backspace",14},{"tab",15},{"enter",28},{"return",28},{"ctrl",29},
  {"control",29},{"shift",42},{"rshift",54},{"alt",56},{"space",57},{"capslock",58},
  {"f1",59},{"f2",60},{"f3",61},{"f4",62},{"f5",63},{"f6",64},{"f7",65},{"f8",66},{"f9",67},
  {"f10",68},{"f11",87},{"f12",88},{"home",102},{"up",103},{"pgup",104},{"left",105},
  {"right",106},{"end",107},{"down",108},{"pgdn",109},{"insert",110},{"delete",111},
  {"super",125},{"win",125},{"meta",125},{"kpplus",78},{"kpminus",74},
};
static int key_code(const char *n) {
  for (size_t i = 0; i < sizeof KEYS / sizeof *KEYS; i++)
    if (!strcasecmp(n, KEYS[i].name)) return KEYS[i].code;
  if (strlen(n) == 1) {                                  // letters and digits by position
    char c = (char)tolower((unsigned char)n[0]);
    const char *rows[] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
    const int starts[] = {16, 30, 44};
    for (int r = 0; r < 3; r++) { const char *p = strchr(rows[r], c); if (p) return starts[r] + (int)(p - rows[r]); }
    if (c >= '1' && c <= '9') return 2 + (c - '1');
    if (c == '0') return 11;
  }
  return -1;
}
// xkb modifier bits, for the modifiers event the compositor needs alongside the keys
static uint32_t mod_bit(int code) {
  switch (code) { case 42: case 54: return 1u << 0; case 29: return 1u << 2;
                  case 56: return 1u << 3; case 125: return 1u << 6; default: return 0; }
}

struct output { struct wl_output *wl; struct zxdg_output_v1 *xdg; int32_t x, y, w, h;
                struct zwlr_virtual_pointer_v1 *ptr; char name[64]; uint32_t reg_name; };
static struct {
  struct wl_display *dpy; struct wl_seat *seat;
  struct zwlr_virtual_pointer_manager_v1 *ptr_mgr;
  struct zwp_virtual_keyboard_manager_v1 *kbd_mgr;
  struct zwlr_data_control_manager_v1 *dc_mgr;
  struct zxdg_output_manager_v1 *xdg_mgr;
  struct zwp_virtual_keyboard_v1 *kbd;
  struct zwlr_data_control_device_v1 *dc_dev;
  struct zwlr_data_control_source_v1 *dc_src;
  struct zwlr_data_control_offer_v1 *offer;          // most recent selection from others
  struct output outs[MAX_OUTPUTS]; int n_outs;
  struct clipset clip;                                // what we currently offer
  struct ext_idle_notifier_v1 *idle_mgr; struct ext_idle_notification_v1 *idle_note;
  bool human_idle; uint32_t last_resume, last_inject;   // last_inject: activity we caused
  bool running;
} S;

#define IDLE_MS_DEFAULT 2000
static uint32_t idle_threshold(void) {
  const char *e = getenv("AGENTDOTOOL_IDLE_MS");
  return e && atoi(e) > 0 ? (uint32_t)atoi(e) : IDLE_MS_DEFAULT;
}
uint32_t now_ms(void) {
  struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}
void die(const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); fprintf(stderr, "agentdotool: "); vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n"); va_end(ap); exit(1);
}

// ---------- idle ----------
// ext_idle_notifier tells us when the seat has been quiet for the threshold. Our own
// injected events also count as seat activity, so a burst of agentdotool calls would otherwise
// lock itself out: activity within a moment of our own injection is read as ours.
static void idle_idled(void *d, struct ext_idle_notification_v1 *n) { S.human_idle = true; }
static void idle_resumed(void *d, struct ext_idle_notification_v1 *n) {
  S.human_idle = false; S.last_resume = now_ms();
}
static const struct ext_idle_notification_v1_listener idle_listener = { idle_idled, idle_resumed };
static const char *busy_guard(bool force) {
  if (force || !S.idle_note) return NULL;
  if (S.human_idle) return NULL;
  if (S.last_inject && S.last_resume <= S.last_inject + 150) return NULL;  // that was us
  return "the human is using this machine right now — wait, or pass --force (AGENTDOTOOL_FORCE=1)";
}
static void mark_inject(void) { S.last_inject = now_ms(); }

// ---------- registry ----------
static void xdg_logical_pos(void *d, struct zxdg_output_v1 *o, int32_t x, int32_t y) {
  struct output *out = d; out->x = x; out->y = y;
}
static void xdg_logical_size(void *d, struct zxdg_output_v1 *o, int32_t w, int32_t h) {
  struct output *out = d; out->w = w; out->h = h;
}
static void xdg_name(void *d, struct zxdg_output_v1 *o, const char *n) {
  struct output *out = d; snprintf(out->name, sizeof out->name, "%s", n);
}
static void xdg_noop(void *d, struct zxdg_output_v1 *o) {}
static void xdg_noop_s(void *d, struct zxdg_output_v1 *o, const char *s) {}
static const struct zxdg_output_v1_listener xdg_output_listener = {
  .logical_position = xdg_logical_pos, .logical_size = xdg_logical_size,
  .done = xdg_noop, .name = xdg_name, .description = xdg_noop_s,
};
void trace(const char *fmt, ...);
static void output_watch(struct output *o) {
  o->xdg = zxdg_output_manager_v1_get_xdg_output(S.xdg_mgr, o->wl);
  zxdg_output_v1_add_listener(o->xdg, &xdg_output_listener, o);
}
static void reg_global(void *data, struct wl_registry *r, uint32_t id, const char *iface, uint32_t ver) {
  if (!strcmp(iface, wl_seat_interface.name))
    S.seat = wl_registry_bind(r, id, &wl_seat_interface, 1);
  else if (!strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name))
    S.ptr_mgr = wl_registry_bind(r, id, &zwlr_virtual_pointer_manager_v1_interface, ver < 2 ? ver : 2);
  else if (!strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name))
    S.kbd_mgr = wl_registry_bind(r, id, &zwp_virtual_keyboard_manager_v1_interface, 1);
  else if (!strcmp(iface, zwlr_data_control_manager_v1_interface.name))
    S.dc_mgr = wl_registry_bind(r, id, &zwlr_data_control_manager_v1_interface, ver < 2 ? ver : 2);
  else if (!strcmp(iface, ext_idle_notifier_v1_interface.name))
    S.idle_mgr = wl_registry_bind(r, id, &ext_idle_notifier_v1_interface, 1);
  else if (!strcmp(iface, zxdg_output_manager_v1_interface.name))
    S.xdg_mgr = wl_registry_bind(r, id, &zxdg_output_manager_v1_interface, 2);
  else if (!strcmp(iface, wl_output_interface.name) && S.n_outs < MAX_OUTPUTS) {
    struct output *o = &S.outs[S.n_outs++];
    memset(o, 0, sizeof *o);
    o->wl = wl_registry_bind(r, id, &wl_output_interface, 2); o->reg_name = id;
    if (S.xdg_mgr) output_watch(o);                  // a display added while we run (hotplug)
  }
}
// Outputs come and go while the daemon lives: a game-streaming server such as Sunshine
// makes a new headless output for every stream, at the client's resolution. Keeping the
// first layout forever mapped every later click against an output that no longer existed
// (seen: a stale 1200x675+2560+0 while the real one was 1920x1080+0+0, clicks ~120 px off). A removed output is dropped with its
// virtual pointer; an added one gets its xdg_output right away.
static void reg_remove(void *data, struct wl_registry *r, uint32_t id) {
  for (int i = 0; i < S.n_outs; i++) {
    if (S.outs[i].reg_name != id) continue;
    struct output *o = &S.outs[i];
    trace("output %s removed", o->name);
    if (o->ptr) zwlr_virtual_pointer_v1_destroy(o->ptr);
    if (o->xdg) zxdg_output_v1_destroy(o->xdg);
    if (o->wl) wl_output_destroy(o->wl);
    memmove(o, o + 1, (size_t)(S.n_outs - i - 1) * sizeof *o);
    S.n_outs--;
    // the xdg listeners hold a pointer into this array: re-point the ones that moved
    for (int j = i; j < S.n_outs; j++) if (S.outs[j].xdg) zxdg_output_v1_set_user_data(S.outs[j].xdg, &S.outs[j]);
    return;
  }
}
static const struct wl_registry_listener registry_listener = { reg_global, reg_remove };

// ---------- trace: what happened, in what order, when AGENTDOTOOL_TRACE names a file ----------
// The paste path crosses three asynchronous parties — us, the compositor and the target
// app — and a payload that goes missing is not something you can reason about from the
// outside. Every step stamps itself here instead.
void trace(const char *fmt, ...) {
  const char *path = getenv("AGENTDOTOOL_TRACE");
  if (!path) return;
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
  FILE *f = fopen(path, "a");
  if (!f) return;
  fprintf(f, "%ld.%03ld ", (long)ts.tv_sec, ts.tv_nsec / 1000000);
  va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
  fputc('\n', f); fclose(f);
}

// ---------- clipboard ----------
static int clip_serves;       // how many times
static int paste_target_pid;  // the process a paste is aimed at, 0 when not pasting
// An X11 client (under Xwayland) never reads the Wayland clipboard itself: Hyprland bridges
// it, and Hyprland also reads every new selection on its own while an X11 window has focus
// and again whenever focus returns to one (traced 2026-11-12, zenity under GDK_BACKEND=x11).
// So no read proves an X11 app pasted, and agentdotool does not pretend one does: for these windows
// the paste is sent as before and reported as unverified.
static bool paste_target_xwl;
static bool target_served;    // ...and whether THAT process has asked for the data

// Who asked? The selection is handed over through a pipe the RECEIVING client created, so
// whoever holds its read end is the reader. "Someone fetched the clipboard" says nothing
// on a desktop with clipboard watchers (a clipboard-history daemon and fcitx5's clipboard
// add-on each read every selection within a millisecond); "the process that owns the target window holds
// the other end of this pipe" is exact, and costs one readdir of /proc/<pid>/fd.
static bool pipe_read_by(int fd, int pid) {
  struct stat want, got;
  if (pid <= 0 || fstat(fd, &want) < 0) return false;
  char dir[64], path[384];
  snprintf(dir, sizeof dir, "/proc/%d/fd", pid);
  DIR *dp = opendir(dir);
  if (!dp) return false;
  bool hit = false;
  for (struct dirent *e; !hit && (e = readdir(dp)); ) {
    if (e->d_name[0] == '.') continue;
    snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
    hit = stat(path, &got) == 0 && got.st_ino == want.st_ino && got.st_dev == want.st_dev;
  }
  closedir(dp);
  return hit;
}
// Trace only: name every process (other than us) holding the other end of this pipe.
static void pipe_reader_name(int fd, char *out, size_t n) {
  out[0] = 0;
  DIR *dp = opendir("/proc");
  if (!dp) return;
  for (struct dirent *e; (e = readdir(dp)); ) {
    if (e->d_name[0] < '1' || e->d_name[0] > '9' || atoi(e->d_name) == getpid()) continue;
    if (!pipe_read_by(fd, atoi(e->d_name))) continue;
    char path[300], name[32] = "";
    snprintf(path, sizeof path, "/proc/%s/comm", e->d_name);
    FILE *f = fopen(path, "r");
    if (f) { if (fgets(name, sizeof name, f)) name[strcspn(name, "\n")] = 0; fclose(f); }
    size_t l = strlen(out);
    snprintf(out + l, n - l, "%s%s(%.12s)", l ? "," : "", name, e->d_name);
  }
  closedir(dp);
  if (!out[0]) snprintf(out, n, "none-found");
}
// ---------- clipboard contents, shared with x11.c ----------
void clipset_free(struct clipset *c) {
  for (int i = 0; i < c->n; i++) { free(c->mime[i]); free(c->data[i]); }
  c->n = 0;
}
bool clipset_add(struct clipset *c, const char *mime, const char *data, size_t len) {
  if (c->n >= CLIP_MAX) return false;
  char *copy = malloc(len + 1);
  if (len) memcpy(copy, data, len);
  copy[len] = 0;                                       // so text can be printed as is
  c->mime[c->n] = strdup(mime); c->data[c->n] = copy; c->len[c->n] = len; c->n++;
  return true;
}
void clipset_text(struct clipset *c, const char *data, size_t len, const char *mime) {
  static const char *text[] = {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT"};
  if (mime) { clipset_add(c, mime, data, len); return; }   // an image, a uri-list, anything
  for (size_t i = 0; i < sizeof text / sizeof *text; i++) clipset_add(c, text[i], data, len);
}
int clipset_find(const struct clipset *c, const char *mime) {
  for (int i = 0; i < c->n; i++) if (!strcmp(c->mime[i], mime)) return i;
  return -1;
}
int clipset_pick(const struct clipset *c, const char *want) {
  if (want) return clipset_find(c, want);
  int i = clipset_find(c, "text/plain;charset=utf-8");
  if (i < 0) i = clipset_find(c, "UTF8_STRING");
  return i >= 0 ? i : c->n ? 0 : -1;
}
bool clip_meta_target(const char *name) {
  static const char *meta[] = {"TARGETS", "MULTIPLE", "TIMESTAMP", "SAVE_TARGETS", "DELETE",
                               "INSERT_SELECTION", "INSERT_PROPERTY", "INCR"};
  for (size_t i = 0; i < sizeof meta / sizeof *meta; i++) if (!strcmp(name, meta[i])) return true;
  return false;
}

static void src_send(void *d, struct zwlr_data_control_source_v1 *src, const char *mime, int32_t fd) {
  clip_serves++;
  bool by_target = paste_target_pid && !paste_target_xwl && pipe_read_by(fd, paste_target_pid);
  if (by_target) target_served = true;
  int k = mime ? clipset_find(&S.clip, mime) : -1;
  if (k < 0) k = 0;                                    // asked for a type we never offered
  size_t len = S.clip.n ? S.clip.len[k] : 0;
  char who[64] = "?";
  if (getenv("AGENTDOTOOL_TRACE")) pipe_reader_name(fd, who, sizeof who);   // debug only: a full /proc scan
  trace("send      mime=%s serve#%d len=%zu %s reader=%s", mime ? mime : "?", clip_serves, len,
        by_target ? "<- THE TARGET" : "(someone else)", who);
  // The receiver may read slowly or vanish: never block the daemon on it.
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(fd, S.clip.data[k] + off, len - off);
    if (n <= 0) { if (errno == EINTR) continue; break; }
    off += (size_t)n;
  }
  close(fd);
}
// The offer the compositor sent back for OUR selection. When our source is cancelled and
// no newer selection has arrived, that offer is stale: Hyprland cancels the source when
// another client CLEARS the clipboard but sends no empty selection event, so the stale
// offer would otherwise keep describing (and "serving", 0 bytes) contents nobody has.
static struct zwlr_data_control_offer_v1 *own_offer;
static bool expect_own_offer;                      // set_selection sent, its offer not yet seen
static void offer_destroy(struct zwlr_data_control_offer_v1 *o);
static void src_cancelled(void *d, struct zwlr_data_control_source_v1 *src) {
  zwlr_data_control_source_v1_destroy(src);
  if (S.dc_src != src) return;
  S.dc_src = NULL;                                   // someone else owns the clipboard now, or nobody
  expect_own_offer = false;
  if (S.offer && S.offer == own_offer) { offer_destroy(S.offer); S.offer = NULL; }
  own_offer = NULL;
}
static const struct zwlr_data_control_source_v1_listener src_listener = { src_send, src_cancelled };

// Every offer carries its own list of types. One shared list would be wrong: the primary
// selection's offers arrive through the same event and would overwrite the clipboard's.
struct offer_info { char *mime[CLIP_MAX]; int n; };
static void offer_mime(void *d, struct zwlr_data_control_offer_v1 *o, const char *mime) {
  struct offer_info *oi = d;
  if (oi->n < CLIP_MAX) oi->mime[oi->n++] = strdup(mime);
}
static const struct zwlr_data_control_offer_v1_listener offer_listener = { offer_mime };
static void offer_destroy(struct zwlr_data_control_offer_v1 *o) {
  struct offer_info *oi = zwlr_data_control_offer_v1_get_user_data(o);
  if (oi) { for (int i = 0; i < oi->n; i++) free(oi->mime[i]); free(oi); }
  zwlr_data_control_offer_v1_destroy(o);
}
static struct offer_info *offer_types(void) {
  return S.offer ? zwlr_data_control_offer_v1_get_user_data(S.offer) : NULL;
}
static void dev_data_offer(void *d, struct zwlr_data_control_device_v1 *dev, struct zwlr_data_control_offer_v1 *o) {
  zwlr_data_control_offer_v1_add_listener(o, &offer_listener, calloc(1, sizeof(struct offer_info)));
}
static void dev_selection(void *d, struct zwlr_data_control_device_v1 *dev, struct zwlr_data_control_offer_v1 *o) {
  if (S.offer) offer_destroy(S.offer);
  if (S.offer == own_offer) own_offer = NULL;
  S.offer = o;
  if (o && expect_own_offer) { own_offer = o; expect_own_offer = false; }
  if (!o && !expect_own_offer && S.dc_src) {         // cleared by someone else: ours is gone too
    zwlr_data_control_source_v1_destroy(S.dc_src); S.dc_src = NULL;
  }
}
static void dev_finished(void *d, struct zwlr_data_control_device_v1 *dev) {}
static void dev_primary(void *d, struct zwlr_data_control_device_v1 *dev, struct zwlr_data_control_offer_v1 *o) {
  if (o) offer_destroy(o);
}
static const struct zwlr_data_control_device_v1_listener dev_listener = {
  dev_data_offer, dev_selection, dev_finished, dev_primary };

// Take the clipboard with these contents. The set is moved in: *c is left empty.
static void clipboard_own(struct clipset *c) {
  clipset_free(&S.clip); S.clip = *c; c->n = 0;
  if (S.dc_src) zwlr_data_control_source_v1_destroy(S.dc_src);
  S.dc_src = zwlr_data_control_manager_v1_create_data_source(S.dc_mgr);
  zwlr_data_control_source_v1_add_listener(S.dc_src, &src_listener, NULL);
  for (int i = 0; i < S.clip.n; i++) zwlr_data_control_source_v1_offer(S.dc_src, S.clip.mime[i]);
  zwlr_data_control_device_v1_set_selection(S.dc_dev, S.dc_src);
  expect_own_offer = true;
  wl_display_flush(S.dpy);
}
static void clipboard_set(const char *text, size_t len, const char *mime) {
  trace("set       len=%zu", len);
  struct clipset c = {0};
  clipset_text(&c, text, len, mime);
  clipboard_own(&c);
}
static void clipboard_clear(void) {
  if (S.dc_src) zwlr_data_control_source_v1_destroy(S.dc_src);
  S.dc_src = NULL; clipset_free(&S.clip); expect_own_offer = false;
  zwlr_data_control_device_v1_set_selection(S.dc_dev, NULL);
  wl_display_flush(S.dpy);
}
// Read one type of somebody else's selection. An owner that never writes must not hang us.
static char *offer_read(const char *mime, size_t *out_len, int timeout_ms) {   // caller frees
  int fds[2]; if (pipe2(fds, 0) < 0) return NULL;
  zwlr_data_control_offer_v1_receive(S.offer, mime, fds[1]);
  wl_display_flush(S.dpy); close(fds[1]);
  size_t cap = 4096, len = 0; char *buf = malloc(cap);
  for (;;) {
    if (len + 1 >= cap) { cap *= 2; buf = realloc(buf, cap); }
    struct pollfd pf = { fds[0], POLLIN, 0 };
    if (poll(&pf, 1, timeout_ms) <= 0) break;
    ssize_t n = read(fds[0], buf + len, cap - len - 1);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    len += (size_t)n;
  }
  close(fds[0]); buf[len] = 0; *out_len = len; return buf;
}
static char *clipboard_get(size_t *out_len, const char *want) {   // caller frees
  // If we are the owner, answer from memory. Going through the protocol would deadlock:
  // the compositor would ask US to write the data, and that send event cannot be
  // dispatched while this function blocks reading the pipe.
  if (S.dc_src) {
    int k = clipset_pick(&S.clip, want);
    if (k < 0) return NULL;
    char *copy = malloc(S.clip.len[k] + 1);
    memcpy(copy, S.clip.data[k], S.clip.len[k] + 1);
    *out_len = S.clip.len[k]; return copy;
  }
  struct offer_info *oi = offer_types();
  if (!oi) return NULL;
  const char *mime = want ? want : oi->n ? oi->mime[0] : "text/plain;charset=utf-8";
  if (!want) for (int i = 0; i < oi->n; i++)      // prefer utf-8 text when nothing is asked for
    if (!strcmp(oi->mime[i], "text/plain;charset=utf-8")) { mime = oi->mime[i]; break; }
  return offer_read(mime, out_len, 2000);
}
// --keep-clipboard: everything on the clipboard now, every type, so a paste can put it back.
static void clipboard_save(struct clipset *out) {
  out->n = 0;
  wl_display_roundtrip(S.dpy);                       // the selection as it is now, not as last seen
  if (S.dc_src) {
    for (int i = 0; i < S.clip.n; i++) clipset_add(out, S.clip.mime[i], S.clip.data[i], S.clip.len[i]);
    return;
  }
  struct offer_info *oi = offer_types();
  uint32_t deadline = now_ms() + 2000;               // one budget for all types, not 2 s each
  for (int i = 0; oi && i < oi->n; i++) {
    int left = (int)(deadline - now_ms());
    if (left <= 0) break;
    if (clip_meta_target(oi->mime[i])) continue;
    size_t len = 0; char *d = offer_read(oi->mime[i], &len, left);
    if (d) { clipset_add(out, oi->mime[i], d, len); free(d); }
  }
  trace("saved     %d types", out->n);
}
static void clipboard_put_back(struct clipset *saved) {
  if (saved->n) clipboard_own(saved); else clipboard_clear();
  trace("restored  %s", S.clip.n ? "contents" : "an empty clipboard");
}
// Keep answering the compositor (and so serving the clipboard) for a while.
static void serve_events_ms(int ms) {
  for (uint32_t end = now_ms() + (uint32_t)ms; (int)(end - now_ms()) > 0; ) {
    wl_display_flush(S.dpy);
    struct pollfd pf = { wl_display_get_fd(S.dpy), POLLIN, 0 };
    if (poll(&pf, 1, (int)(end - now_ms())) > 0) wl_display_dispatch(S.dpy); else wl_display_dispatch_pending(S.dpy);
  }
}

// ---------- pointer ----------
static struct output *output_at(int x, int y) {
  for (int i = 0; i < S.n_outs; i++) {
    struct output *o = &S.outs[i];
    if (o->w && x >= o->x && x < o->x + o->w && y >= o->y && y < o->y + o->h) return o;
  }
  for (int i = 0; i < S.n_outs; i++) if (S.outs[i].w) return &S.outs[i];   // never one whose size is not known yet
  return NULL;
}
static struct zwlr_virtual_pointer_v1 *pointer_for(struct output *o) {
  if (!o->ptr) o->ptr = zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(
                   S.ptr_mgr, S.seat, o->wl);
  return o->ptr;
}
static const char *pointer_move(int x, int y) {
  mark_inject();
  struct output *o = output_at(x, y);
  if (!o || !o->w) return "no output covers that point";
  struct zwlr_virtual_pointer_v1 *p = pointer_for(o);
  // motion_absolute is normalised to the output the pointer was created for, so the
  // coordinates a caller passes are plain Hyprland logical coordinates, one space only.
  zwlr_virtual_pointer_v1_motion_absolute(p, now_ms(), (uint32_t)(x - o->x), (uint32_t)(y - o->y),
                                          (uint32_t)o->w, (uint32_t)o->h);
  zwlr_virtual_pointer_v1_frame(p);
  wl_display_flush(S.dpy);
  return NULL;
}
static const char *pointer_move_rel(int dx, int dy) {
  mark_inject();
  struct zwlr_virtual_pointer_v1 *p = S.n_outs ? pointer_for(&S.outs[0]) : NULL;
  if (!p) return "no outputs";
  zwlr_virtual_pointer_v1_motion(p, now_ms(), wl_fixed_from_int(dx), wl_fixed_from_int(dy));
  zwlr_virtual_pointer_v1_frame(p);
  wl_display_flush(S.dpy);
  return NULL;
}
static struct zwlr_virtual_pointer_v1 *any_pointer(void) {
  return S.n_outs ? pointer_for(&S.outs[0]) : NULL;
}
static const char *pointer_button(const char *name, bool press) {
  uint32_t b = !strcasecmp(name, "left") ? BTN_LEFT : !strcasecmp(name, "right") ? BTN_RIGHT
             : !strcasecmp(name, "middle") ? BTN_MIDDLE : 0;
  if (!b) return "button must be left, right or middle";
  struct zwlr_virtual_pointer_v1 *p = any_pointer();
  if (!p) return "no outputs";
  zwlr_virtual_pointer_v1_button(p, now_ms(), b, press ? WL_POINTER_BUTTON_STATE_PRESSED
                                                       : WL_POINTER_BUTTON_STATE_RELEASED);
  zwlr_virtual_pointer_v1_frame(p);
  wl_display_flush(S.dpy);
  return NULL;
}
static const char *pointer_scroll(double dx, double dy) {
  struct zwlr_virtual_pointer_v1 *p = any_pointer();
  if (!p) return "no outputs";
  if (dy != 0) zwlr_virtual_pointer_v1_axis(p, now_ms(), WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(dy));
  if (dx != 0) zwlr_virtual_pointer_v1_axis(p, now_ms(), WL_POINTER_AXIS_HORIZONTAL_SCROLL, wl_fixed_from_double(dx));
  zwlr_virtual_pointer_v1_frame(p);
  wl_display_flush(S.dpy);
  return NULL;
}

// ---------- keyboard ----------
// The virtual keyboard carries the SEAT'S OWN keymap, byte for byte, and that is not a
// nicety. Hyprland makes whichever keyboard last produced an event the seat keyboard
// (CInputManager::onKeyboardKey/onKeyboardMod -> CSeatManager::setKeyboard), and on every
// such switch re-sends the keymap to every client unless the string is identical to the
// last one sent (CWLKeyboardResource::sendKeymap: `if (keymap == m_lastKeymap) return;`).
// A keymap of our own — this used to be a bare "us" — therefore cost a keymap event per
// device switch, and with an input method holding the keyboard grab (fcitx5 mirrors the
// grabbed keymap onto its own virtual keyboard) one paste chord became ~10 of them. A
// terminal recompiles xkb on each (~2.5 ms in foot), so the target fell 10-25 ms behind
// its own input queue: it handled ctrl+shift+v long after we sent it, by which time the
// next call had replaced the clipboard, and the Enter queued behind it landed on an empty
// line. Seen in the target's own WAYLAND_DEBUG log, not inferred. With the same keymap
// there is nothing to re-send, so there is nothing to wait out.
static char *seat_keymap; static size_t seat_keymap_len;
static uint32_t num_mask, caps_mask;   // NumLock / CapsLock bits in the uploaded keymap
static void kb_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t size) {
  if (fmt == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && !seat_keymap && size) {
    char *m = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (m != MAP_FAILED) {
      seat_keymap = malloc(size); memcpy(seat_keymap, m, size); seat_keymap_len = size;
      munmap(m, size);
    }
  }
  close(fd);
}
static void kb_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *a) {}
static void kb_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) {}
static void kb_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t st) {}
static void kb_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {}
static void kb_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay) {}
static const struct wl_keyboard_listener kb_listener = { kb_keymap, kb_enter, kb_leave, kb_key, kb_mods, kb_repeat };

static void keyboard_init(void) {
  // Ask the seat for its keyboard just long enough to be handed the keymap, then let it go:
  // holding it would have every later keymap event delivered here, one fd each.
  struct wl_keyboard *wk = wl_seat_get_keyboard(S.seat);
  if (wk) {
    wl_keyboard_add_listener(wk, &kb_listener, NULL);
    wl_display_roundtrip(S.dpy);
    wl_keyboard_destroy(wk);
  }
  char *str = NULL; size_t size = 0;
  struct xkb_context *ctx = NULL; struct xkb_keymap *km = NULL;
  if (seat_keymap) { str = seat_keymap; size = seat_keymap_len; }
  else {                                            // no keyboard on the seat: build one
    ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_rule_names names = { .rules = NULL, .model = NULL, .layout = "us",
                                    .variant = NULL, .options = NULL };
    km = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!km) die("could not build an xkb keymap");
    str = xkb_keymap_get_as_string(km, XKB_KEYMAP_FORMAT_TEXT_V1);
    size = strlen(str) + 1;
  }
  int fd = memfd_create("agentdotool-keymap", MFD_CLOEXEC);
  if (fd < 0 || write(fd, str, size) != (ssize_t)size) die("keymap fd: %s", strerror(errno));
  S.kbd = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(S.kbd_mgr, S.seat);
  zwp_virtual_keyboard_v1_keymap(S.kbd, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, size);
  close(fd);
  {
    struct xkb_context *c2 = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_keymap *k2 = c2 ? xkb_keymap_new_from_string(c2, str, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
    if (k2) {
      xkb_mod_index_t n = xkb_keymap_mod_get_index(k2, XKB_MOD_NAME_NUM), c = xkb_keymap_mod_get_index(k2, XKB_MOD_NAME_CAPS);
      if (n != XKB_MOD_INVALID) num_mask = 1u << n;
      if (c != XKB_MOD_INVALID) caps_mask = 1u << c;
      xkb_keymap_unref(k2);
    }
    if (c2) xkb_context_unref(c2);
  }
  trace("keymap    %s, %zu bytes", seat_keymap ? "the seat's own" : "built from names (no seat keyboard)", size);
  if (km) { free(str); xkb_keymap_unref(km); xkb_context_unref(ctx); }
}
// One chord: "ctrl+shift+v", "enter", "alt+e". Modifiers are pressed, then the key, then
// everything is released in reverse — and the modifier mask is sent explicitly, because a
// virtual keyboard owns its own modifier state rather than inheriting the seat's.
static void nap_ms(int ms) {
  if (ms <= 0) return;
  wl_display_flush(S.dpy);
  struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000 };
  nanosleep(&t, NULL);
}
static int key_gap_ms;
static void key_settle(void) {
  if (!key_gap_ms) return;
  wl_display_flush(S.dpy);
  struct timespec t = { key_gap_ms / 1000, (long)(key_gap_ms % 1000) * 1000000 };
  nanosleep(&t, NULL);
}
// The lock state the seat is in, from the physical keyboards Hyprland reports. Sending
// locked=0 with every chord meant that for the length of a chord the focused window saw
// NumLock (and CapsLock) switch off and back on — visible in a client's WAYLAND_DEBUG log
// as modifiers(…, 0, …) between two (…, 16, …). Virtual keyboards are skipped: agentdotool's own
// would just echo what agentdotool last sent. Without Hyprland IPC this reports no locks.
static size_t hypr_request(const char *cmd, char *buf, size_t cap);   // below, with the IPC helpers
static uint32_t seat_locked(void) {
  static char buf[65536];
  if (!hypr_request("j/devices", buf, sizeof buf)) return 0;
  const char *kb = strstr(buf, "\"keyboards\":");
  if (!kb) return 0;
  bool num = false, caps = false;
  for (const char *k = strstr(kb, "\"name\": \""); k; ) {
    const char *next = strstr(k + 9, "\"name\": \"");
    char name[128] = "";
    sscanf(k, "\"name\": \"%127[^\"]", name);
    if (!strstr(name, "virtual")) {
      const char *f;
      if ((f = strstr(k, "\"numLock\": true")) && (!next || f < next)) num = true;
      if ((f = strstr(k, "\"capsLock\": true")) && (!next || f < next)) caps = true;
    }
    k = next;
  }
  return (num ? num_mask : 0) | (caps ? caps_mask : 0);
}

static const char *key_chord(const char *chord) {
  char buf[256]; snprintf(buf, sizeof buf, "%s", chord);
  int codes[8]; int n = 0;
  for (char *tok = strtok(buf, "+"); tok && n < 8; tok = strtok(NULL, "+")) {
    int c = key_code(tok);
    if (c < 0) return "unknown key in chord";
    codes[n++] = c;
  }
  if (!n) return "empty chord";
  uint32_t mods = 0, locked = seat_locked();
  for (int i = 0; i < n; i++) {
    uint32_t m = mod_bit(codes[i]);
    if (m) { mods |= m; zwp_virtual_keyboard_v1_modifiers(S.kbd, mods, 0, locked, 0); key_settle(); }
    zwp_virtual_keyboard_v1_key(S.kbd, now_ms(), (uint32_t)codes[i], WL_KEYBOARD_KEY_STATE_PRESSED);
    key_settle();
  }
  for (int i = n - 1; i >= 0; i--) {
    zwp_virtual_keyboard_v1_key(S.kbd, now_ms(), (uint32_t)codes[i], WL_KEYBOARD_KEY_STATE_RELEASED);
    uint32_t m = mod_bit(codes[i]);
    if (m) { mods &= ~m; zwp_virtual_keyboard_v1_modifiers(S.kbd, mods, 0, locked, 0); }
  }
  zwp_virtual_keyboard_v1_modifiers(S.kbd, 0, 0, locked, 0);   // never leave a modifier stuck
  wl_display_flush(S.dpy);
  return NULL;
}


// ---------- who has focus: Hyprland's IPC socket, read directly ----------
// One connect+read (~0.1 ms) instead of spawning hyprctl (~8 ms), which matters because
// every paste checks the target. Uses $HYPRLAND_INSTANCE_SIGNATURE, so it answers for the
// session this daemon was started in.
static size_t hypr_request(const char *cmd, char *buf, size_t cap) {
  const char *rt = getenv("XDG_RUNTIME_DIR"), *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
  if (!rt || !sig) return 0;
  struct sockaddr_un a = { .sun_family = AF_UNIX };
  snprintf(a.sun_path, sizeof a.sun_path, "%s/hypr/%s/.socket.sock", rt, sig);
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return 0;
  if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return 0; }
  if (write_all(fd, cmd, strlen(cmd)) < 0) { close(fd); return 0; }
  size_t len = 0;
  for (;;) {
    ssize_t n = read(fd, buf + len, cap - 1 - len);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    len += (size_t)n;
    if (len >= cap - 1) break;
  }
  close(fd); buf[len] = 0; return len;
}
static int focus_pid;
static bool focus_xwl;
static char focus_addr[32];
static bool hypr_focus(char *cls, size_t cls_n, char *title, size_t title_n) {
  cls[0] = title[0] = focus_addr[0] = 0; focus_pid = 0; focus_xwl = false;
  char buf[8192];
  if (!hypr_request("j/activewindow", buf, sizeof buf)) return false;
  const char *pk = strstr(buf, "\"pid\":");
  if (pk) sscanf(pk, "\"pid\": %d", &focus_pid);
  const char *ak = strstr(buf, "\"address\":");
  if (ak) sscanf(ak, "\"address\": \"%31[^\"]", focus_addr);
  focus_xwl = strstr(buf, "\"xwayland\": true") != NULL;
  const char *k = strstr(buf, "\"class\":");
  if (k) sscanf(k, "\"class\": \"%63[^\"]", cls);
  k = strstr(buf, "\"title\":");
  if (k) sscanf(k, "\"title\": \"%255[^\"]", title);
  (void)cls_n; (void)title_n;
  return cls[0] || title[0];
}
struct win { char addr[32], cls[64], title[256]; int x, y, w, h, pid; bool xwl; };
// Hyprland's j/clients, scanned rather than fully parsed: each object starts at its
// "address" key, and class/title/at/size follow it before the next one does.
static int hypr_clients(struct win *out, int max) {
  static char buf[262144];
  if (!hypr_request("j/clients", buf, sizeof buf)) return 0;
  int n = 0;
  for (const char *k = strstr(buf, "\"address\":"); k && n < max; ) {
    const char *next = strstr(k + 10, "\"address\":");
    struct win *w = &out[n];
    memset(w, 0, sizeof *w);
    sscanf(k, "\"address\": \"%31[^\"]", w->addr);
    const char *f;
    if ((f = strstr(k, "\"at\":")) && (!next || f < next)) sscanf(f, "\"at\": [%d, %d", &w->x, &w->y);
    if ((f = strstr(k, "\"size\":")) && (!next || f < next)) sscanf(f, "\"size\": [%d, %d", &w->w, &w->h);
    if ((f = strstr(k, "\"class\":")) && (!next || f < next)) sscanf(f, "\"class\": \"%63[^\"]", w->cls);
    if ((f = strstr(k, "\"title\":")) && (!next || f < next)) sscanf(f, "\"title\": \"%255[^\"]", w->title);
    if ((f = strstr(k, "\"pid\":")) && (!next || f < next)) sscanf(f, "\"pid\": %d", &w->pid);
    if ((f = strstr(k, "\"xwayland\": true")) && (!next || f < next)) w->xwl = true;
    if (w->addr[0]) n++;
    k = next;
  }
  return n;
}
static int win_find(const char *pattern, struct win *out, int max) {
  struct win all[64];
  int n = hypr_clients(all, 64), found = 0;
  regex_t re;
  if (regcomp(&re, pattern, REG_EXTENDED | REG_NOSUB | REG_ICASE)) return -1;
  for (int i = 0; i < n && found < max; i++) {
    char both[400]; snprintf(both, sizeof both, "%s %s", all[i].cls, all[i].title);
    if (!regexec(&re, both, 0, NULL, 0)) out[found++] = all[i];
  }
  regfree(&re);
  return found;
}
// Field 4 of /proc/<pid>/stat is the parent. comm (field 2) is in parentheses and may
// itself contain spaces and parens, so scan from the LAST ')'.
int ppid_of(int pid) {
  char path[64], buf[512];
  snprintf(path, sizeof path, "/proc/%d/stat", pid);
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return 0;
  ssize_t n = read(fd, buf, sizeof buf - 1);
  close(fd);
  if (n <= 0) return 0;
  buf[n] = 0;
  const char *e = strrchr(buf, ')');
  int ppid = 0;
  return (e && sscanf(e + 2, "%*c %d", &ppid) == 1) ? ppid : 0;
}

// One way to name a window, for every verb that takes one:
//   0x…      the address `agentdotool win` prints — unique and stable for the window's life
//   pid:N    the client that owns the surface
//   proc:N   N or any ancestor of it, which is how you name the window a PROGRAM is in:
//            a terminal's surface belongs to the emulator, not to the shell or the agent
//            running inside it, so `proc:$(pgrep -x myagent)` resolves to its terminal window
//   else     the regex over "class title" this always took
// The first three cannot be spoofed; a title can. The target writes its own title, titles
// are not unique (two terminals can both be titled "user@host:~"), and a title can
// change between the call that found it and the call that uses it — which is how a paste
// meant for one terminal reached another. ~25 µs for a four-level proc: walk; the regex
// path is unchanged, and an address or pid is cheaper than it (no regcomp).
static int win_select(const char *sel, struct win *out, int max) {
  struct win all[64];
  if (!strncmp(sel, "0x", 2)) {
    int n = hypr_clients(all, 64), found = 0;
    for (int i = 0; i < n && found < max; i++)
      if (!strcasecmp(all[i].addr, sel)) out[found++] = all[i];
    return found;
  }
  if (!strncmp(sel, "pid:", 4) || !strncmp(sel, "proc:", 5)) {
    bool walk = sel[1] == 'r';
    int want = atoi(strchr(sel, ':') + 1);
    if (want <= 0) return 0;
    int n = hypr_clients(all, 64);
    for (int hop = 0; want > 1 && hop < 16; hop++) {
      int found = 0;
      for (int i = 0; i < n && found < max; i++)
        if (all[i].pid == want) out[found++] = all[i];
      if (found || !walk) return found;
      want = ppid_of(want);
    }
    return 0;
  }
  return win_find(sel, out, max);
}

// Does this window answer to that selector? The same grammar as win_select, asked of one
// window instead of the list — which is what --expect needs.
static bool win_is(const struct win *w, const char *sel) {
  if (!strncmp(sel, "0x", 2)) return !strcasecmp(w->addr, sel);
  if (!strncmp(sel, "pid:", 4)) return w->pid == atoi(sel + 4);
  if (!strncmp(sel, "proc:", 5)) {
    for (int p = atoi(sel + 5), hop = 0; p > 1 && hop < 16; hop++, p = ppid_of(p))
      if (p == w->pid) return true;
    return false;
  }
  regex_t re;
  if (regcomp(&re, sel, REG_EXTENDED | REG_NOSUB | REG_ICASE)) return false;
  char both[400]; snprintf(both, sizeof both, "%s %s", w->cls, w->title);
  bool ok = regexec(&re, both, 0, NULL, 0) == 0;
  regfree(&re);
  return ok;
}

static bool win_focus(const struct win *w) {
  char cmd[128], buf[4096];
  // A Lua config accepts `hl.dsp.focus{...}` and answers "Invalid dispatcher" to the
  // classic form; a classic config does the reverse. Try one, fall back to the other.
  snprintf(cmd, sizeof cmd, "dispatch hl.dsp.focus{window=\"address:%s\"}", w->addr);
  hypr_request(cmd, buf, sizeof buf);
  if (strstr(buf, "Invalid dispatcher") || strstr(buf, "error")) {
    snprintf(cmd, sizeof cmd, "dispatch focuswindow address:%s", w->addr);
    hypr_request(cmd, buf, sizeof buf);
  }
  // focus is asynchronous: wait for the compositor to agree, but never for long
  for (int i = 0; i < 40; i++) {
    char c[64], t[256];
    if (hypr_focus(c, sizeof c, t, sizeof t) && !strcmp(c, w->cls) && !strncmp(t, w->title, 64)) return true;
    struct timespec ts = { 0, 5 * 1000 * 1000 }; nanosleep(&ts, NULL);
  }
  return false;
}
static bool terminal_name(const char *name) {
  // Exact names only: a substring match made "steam" and "systemd" terminals (via "st").
  static const char *terms[] = {"foot", "footclient", "alacritty", "kitty", "ghostty", "wezterm",
                                "wezterm-gui", "xterm", "uxterm", "konsole", "st", "st-256color",
                                "urxvt", "rxvt", "gnome-terminal", "gnome-terminal-server",
                                "xfce4-terminal", "tilix", "terminator", "kgx", "ptyxis", "rio",
                                "org.wezfurlong.wezterm", "com.mitchellh.ghostty", "org.gnome.Console",
                                "org.gnome.Ptyxis"};
  for (size_t i = 0; i < sizeof terms / sizeof *terms; i++)
    if (!strcasecmp(name, terms[i])) return true;
  return false;
}
// A terminal pastes with Ctrl+Shift+V. Its window class is set by whoever launched it
// (`foot --app-id demo-shell` is still foot), so the owning process's name decides too.
bool is_terminal(const char *cls, int pid) {
  if (terminal_name(cls)) return true;
  char path[64], comm[32] = "";
  snprintf(path, sizeof path, "/proc/%d/comm", pid);
  FILE *f = pid > 0 ? fopen(path, "r") : NULL;
  if (!f) return false;
  if (fgets(comm, sizeof comm, f)) comm[strcspn(comm, "\n")] = 0;
  fclose(f);
  return comm[0] && terminal_name(comm);
}

// ---------- wire protocol: u32 length, then NUL-separated argv ----------
int read_all(int fd, void *buf, size_t n) {
  size_t off = 0;
  while (off < n) {
    ssize_t r = read(fd, (char *)buf + off, n - off);
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) return -1;
    off += (size_t)r;
  }
  return 0;
}
int write_all(int fd, const void *buf, size_t n) {
  size_t off = 0;
  while (off < n) {
    ssize_t w = write(fd, (const char *)buf + off, n - off);
    if (w < 0 && errno == EINTR) continue;
    if (w <= 0) return -1;
    off += (size_t)w;
  }
  return 0;
}
// Arguments carry their own length, so a clipboard payload may be anything at all —
// NUL bytes, a PNG, a whole file — not just a C string.
struct arg { const char *p; size_t n; };
static int send_msg(int fd, struct arg *args, int argc) {
  uint32_t n = htonl((uint32_t)argc);
  if (write_all(fd, &n, 4) < 0) return -1;
  for (int i = 0; i < argc; i++) {
    uint32_t l = htonl((uint32_t)args[i].n);
    if (write_all(fd, &l, 4) < 0 || write_all(fd, args[i].p, args[i].n) < 0) return -1;
  }
  return 0;
}
static char *recv_msg(int fd, size_t *out_len) {
  uint32_t n;
  if (read_all(fd, &n, 4) < 0) return NULL;
  size_t len = ntohl(n);
  if (len > MAX_MSG) return NULL;
  char *buf = malloc(len + 1);
  if (read_all(fd, buf, len) < 0) { free(buf); return NULL; }
  buf[len] = 0; *out_len = len; return buf;
}
const char *sock_path(void) {
  static char p[108];   // must fit sockaddr_un.sun_path
  const char *x = x11_display();
  if (x) {              // an X server of its own (AGENTDOTOOL_X11): one daemon per X display
    const char *rt = getenv("XDG_RUNTIME_DIR");
    snprintf(p, sizeof p, "%s/agentdotool-x11-%s-v1.sock", rt ? rt : "/tmp", x);
    return p;
  }
  // Keyed by display AND compositor instance: a daemon caches its environment at start,
  // so a stale one from a previous (or nested) session must never answer for this one.
  // -vN additionally stops an upgraded client talking to a daemon of the old protocol.
  const char *rt = getenv("XDG_RUNTIME_DIR"); const char *wd = getenv("WAYLAND_DISPLAY");
  const char *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
  char tag[24] = "nohypr";
  if (sig) { const char *u = strrchr(sig, '_'); snprintf(tag, sizeof tag, "%s", u ? u + 1 : sig); }
  snprintf(p, sizeof p, "%s/agentdotool-%s-%s-v1.sock", rt ? rt : "/tmp", wd ? wd : "wayland-0", tag);
  return p;
}

// ---------- the daemon's command table ----------
// Returns a reply; "+..." succeeded, "-..." failed. Text arguments arrive as their own
// NUL-separated field, so a pasted string may contain anything at all, newlines included.
static char reply[512];
static const char *handle(int argc, char **argv, size_t *lens, char **extra, size_t *extra_len) {
  *extra = NULL; *extra_len = 0;
  if (!argc) return "-empty";
  bool force = false;
  if (argc > 1 && !strcmp(argv[argc - 1], "!force")) { force = true; argc--; }
  const char *v = argv[0], *err;
  // Injecting while the human is typing is how text lands in the wrong window; the daemon
  // enforces it rather than every agent remembering.
  if (!strcmp(v, "move") || !strcmp(v, "click") || !strcmp(v, "down") || !strcmp(v, "up") ||
      !strcmp(v, "scroll") || !strcmp(v, "key") || !strcmp(v, "paste")) {
    const char *busy = busy_guard(force);
    if (busy) { snprintf(reply, sizeof reply, "-%s", busy); return reply; }
  }
  if (!strcmp(v, "ping")) return "+pong";
  if (!strcmp(v, "idle")) {
    if (!S.idle_note) return "-compositor has no ext_idle_notifier_v1";
    snprintf(reply, sizeof reply, "+%s (threshold %u ms, last activity %u ms ago%s)",
             S.human_idle ? "idle" : "active", idle_threshold(),
             S.last_resume ? now_ms() - S.last_resume : 0,
             (!S.human_idle && S.last_inject && S.last_resume <= S.last_inject + 150) ? ", ours" : "");
    return reply;
  }
  if (!strcmp(v, "stop")) { S.running = false; return "+stopping"; }
  if (!strcmp(v, "outputs")) {
    size_t off = 0; static char buf[1024]; off += (size_t)snprintf(buf, sizeof buf, "+");
    for (int i = 0; i < S.n_outs; i++)
      off += (size_t)snprintf(buf + off, sizeof buf - off, "%s%s %dx%d+%d+%d", i ? "\n" : "",
                              S.outs[i].name, S.outs[i].w, S.outs[i].h, S.outs[i].x, S.outs[i].y);
    return buf;
  }
  if (!strcmp(v, "pos")) {
    char buf[256]; int x, y;
    const char *xk;
    if (!hypr_request("j/cursorpos", buf, sizeof buf) || !(xk = strstr(buf, "\"x\"")) || sscanf(xk, "\"x\": %d, \"y\": %d", &x, &y) != 2)
      return "-window verbs on Wayland need Hyprland's IPC (HYPRLAND_INSTANCE_SIGNATURE is unset)";
    snprintf(reply, sizeof reply, "+%d %d", x, y); return reply;
  }
  if (!strcmp(v, "size")) return "-size is for an X display (AGENTDOTOOL_X11)";
  if (!strcmp(v, "move")) {
    if (argc < 3) return "-usage: move X Y [rel]";
    bool rel = argc > 3 && !strcmp(argv[3], "rel");
    err = rel ? pointer_move_rel(atoi(argv[1]), atoi(argv[2])) : pointer_move(atoi(argv[1]), atoi(argv[2]));
    if (err) { snprintf(reply, sizeof reply, "-%s", err); return reply; }
    return "+ok";
  }
  if (!strcmp(v, "click")) {
    // Timed like a hand by default: arrive, wait CLICK_SETTLE_MS, press, hold CLICK_HOLD_MS,
    // release. The instant form (both 0) sent motion, press and release in one millisecond,
    // and a game under Proton showed the press on its Back button but never went back:
    // a UI that arms a button on one frame and fires on a later release drops a release
    // that arrives in the same frame. settle=/hold= override (0 = the old instant click).
    int settle = CLICK_SETTLE_MS, hold = CLICK_HOLD_MS;
    while (argc > 1 && (!strncmp(argv[argc - 1], "hold=", 5) || !strncmp(argv[argc - 1], "settle=", 7))) {
      if (argv[argc - 1][0] == 'h') hold = atoi(argv[argc - 1] + 5); else settle = atoi(argv[argc - 1] + 7);
      argc--;
    }
    const char *btn = argc > 1 ? argv[1] : "left";
    if (argc >= 4) {
      if ((err = pointer_move(atoi(argv[2]), atoi(argv[3])))) { snprintf(reply, sizeof reply, "-%s", err); return reply; }
      nap_ms(settle);
    }
    mark_inject();
    if ((err = pointer_button(btn, true))) { snprintf(reply, sizeof reply, "-%s", err); return reply; }
    nap_ms(hold);
    if ((err = pointer_button(btn, false))) { snprintf(reply, sizeof reply, "-%s", err); return reply; }
    return "+ok";
  }
  if (!strcmp(v, "down") || !strcmp(v, "up")) {
    if (argc < 2) return "-usage: down|up BUTTON";
    if ((err = pointer_button(argv[1], v[0] == 'd'))) { snprintf(reply, sizeof reply, "-%s", err); return reply; }
    return "+ok";
  }
  if (!strcmp(v, "scroll")) {
    if (argc < 3) return "-usage: scroll DX DY";
    if ((err = pointer_scroll(atof(argv[1]), atof(argv[2])))) { snprintf(reply, sizeof reply, "-%s", err); return reply; }
    return "+ok";
  }
  if (!strcmp(v, "key")) {
    if (argc < 2) return "-usage: key CHORD [CHORD...] [gap=MS]";
    mark_inject();
    key_gap_ms = 0;
    int last = argc;
    if (argc > 2 && !strncmp(argv[argc - 1], "gap=", 4)) { key_gap_ms = atoi(argv[argc - 1] + 4); last = argc - 1; }
    for (int i = 1; i < last; i++) {
      char name[256]; snprintf(name, sizeof name, "%s", argv[i]);
      char *star = strchr(name, '*'); int rep = 1;
      if (star) { *star = 0; rep = atoi(star + 1) > 0 ? atoi(star + 1) : 1; }   // "down*5"
      for (int r = 0; r < rep; r++)
        if ((err = key_chord(name))) { key_gap_ms = 0; snprintf(reply, sizeof reply, "-%s: %s", err, argv[i]); return reply; }
    }
    key_gap_ms = 0;
    return "+ok";
  }
  if (!strcmp(v, "copy")) {
    if (argc < 2) return "-usage: copy TEXT [MIME]";
    const char *mime = argc > 2 && *argv[2] ? argv[2] : NULL;
    clipboard_set(argv[1], lens[1], mime);
    snprintf(reply, sizeof reply, "+%zu bytes on the clipboard%s%s", lens[1],
             mime ? " as " : "", mime ? mime : ""); return reply;
  }
  if (!strcmp(v, "get")) {
    size_t len = 0; char *t = clipboard_get(&len, argc > 1 && *argv[1] ? argv[1] : NULL);
    if (!t) return "-the clipboard is empty or owned by nobody";
    // "=" means the payload is raw bytes: the client must not add a trailing newline,
    // or a PNG comes back one byte longer than it went in.
    *extra = t; *extra_len = len; return "=";
  }
  if (!strcmp(v, "types")) {
    static char buf[1024]; size_t off = 1; buf[0] = '+';
    struct offer_info *oi = S.dc_src ? NULL : offer_types();
    int n = S.dc_src ? S.clip.n : oi ? oi->n : 0;
    for (int i = 0; i < n; i++)
      off += (size_t)snprintf(buf + off, sizeof buf - off, "%s%s", i ? "\n" : "", S.dc_src ? S.clip.mime[i] : oi->mime[i]);
    if (off == 1) return "-nothing on the clipboard";
    buf[off] = 0; return buf;
  }
  if (!strcmp(v, "win")) {
    if (!getenv("HYPRLAND_INSTANCE_SIGNATURE")) return "-window verbs on Wayland need Hyprland's IPC (HYPRLAND_INSTANCE_SIGNATURE is unset)";
    struct win ws[64];
    int n = argc > 1 && *argv[1] ? win_select(argv[1], ws, 64) : hypr_clients(ws, 64);
    if (n < 0) return "-bad regex";
    if (!n) return "-no window matches";
    static char buf[8192]; size_t off = 1; buf[0] = '+';
    for (int i = 0; i < n && off < sizeof buf - 300; i++)
      off += (size_t)snprintf(buf + off, sizeof buf - off, "%s%s\t%dx%d+%d+%d\t%d\t%s\t%s",
                              i ? "\n" : "", ws[i].addr, ws[i].w, ws[i].h, ws[i].x, ws[i].y,
                              ws[i].pid, ws[i].cls, ws[i].title);
    buf[off] = 0; return buf;
  }
  if (!strcmp(v, "focus")) {
    char cls[64], title[256];
    if (argc > 1 && *argv[1]) {                       // raise the window that matches
      struct win w;
      int n = win_select(argv[1], &w, 1);
      if (n < 0) return "-bad regex";
      if (!n) { snprintf(reply, sizeof reply, "-no window matches %s", argv[1]); return reply; }
      if (!win_focus(&w)) { snprintf(reply, sizeof reply, "-could not focus %s %s", w.cls, w.title); return reply; }
      hypr_focus(cls, sizeof cls, title, sizeof title);
      snprintf(reply, sizeof reply, "+%s\t%s\t%d\t%s", w.cls, w.title, focus_pid, focus_addr); return reply;
    }
    if (!hypr_focus(cls, sizeof cls, title, sizeof title))
      return getenv("HYPRLAND_INSTANCE_SIGNATURE") ? "-nothing has focus" : "-window verbs on Wayland need Hyprland's IPC (HYPRLAND_INSTANCE_SIGNATURE is unset)";
    snprintf(reply, sizeof reply, "+%s\t%s\t%d\t%s", cls, title, focus_pid, focus_addr); return reply;
  }
  // paste TEXT CHORD ENTER EXPECT — the hot path: the guard, the clipboard write and the
  // chord in ONE round trip, so nothing can change between checking and pasting.
  if (!strcmp(v, "paste")) {
    if (argc < 2) return "-usage: paste TEXT [CHORD] [enter|no] [EXPECT] [TO] [restore|no] [keep|no]";
    const char *chord = argc > 2 && *argv[2] ? argv[2] : "auto";
    bool press_enter = argc > 3 && !strcmp(argv[3], "enter");
    const char *expect = argc > 4 && *argv[4] ? argv[4] : NULL;
    const char *to = argc > 5 && *argv[5] ? argv[5] : NULL;
    bool restore = argc > 6 && !strcmp(argv[6], "restore");
    bool keep = argc > 7 && !strcmp(argv[7], "keep");
    // Order matters more than anything else in this verb, and it is: resolve the target,
    // run the guard, put the data on the clipboard, raise the window, press the keys.
    //
    // The clipboard must go up BEFORE the raise. A client reads the selection through
    // wl_data_device, which hands it an offer when it takes keyboard focus; set the
    // selection after raising and the target can hold focus with no offer behind it, so
    // ctrl+v does nothing while the Enter that follows still lands — a submitted blank
    // line, reported as success. Traced: every lost payload was served exactly twice
    // (a clipboard-history daemon and fcitx5's clipboard add-on) and every delivered one
    // three times (them plus the target). The target was not reading late, it was never asking.
    // Setting the selection first means the offer is already current when focus enters,
    // so there is nothing to wait for and no delay to tune.
    //
    // The guard runs before any of it, and asks of the window this paste is actually
    // aimed at — with --to the one about to be raised, without it the one that has focus.
    // A refusal therefore leaves the clipboard, the focus and the screen as they were.
    struct win prev = {0}, target = {0}, focused = {0};
    bool have_target = false;
    if (to) {
      if (!getenv("HYPRLAND_INSTANCE_SIGNATURE")) return "-window verbs on Wayland need Hyprland's IPC (HYPRLAND_INSTANCE_SIGNATURE is unset)";
      int n = win_select(to, &target, 1);
      if (n < 0) return "-bad --to regex";
      if (!n) { snprintf(reply, sizeof reply, "-no window matches %s", to); return reply; }
      have_target = true;
    }
    char cls[64] = "", title[256] = "";
    bool have_focus = hypr_focus(cls, sizeof cls, title, sizeof title);
    if (have_focus) {
      snprintf(focused.cls, sizeof focused.cls, "%s", cls);
      snprintf(focused.title, sizeof focused.title, "%s", title);
      snprintf(focused.addr, sizeof focused.addr, "%s", focus_addr);
      focused.pid = focus_pid;
      focused.xwl = focus_xwl;
    }
    const struct win *aimed = have_target ? &target : &focused;
    if (expect) {
      if (!win_is(aimed, expect)) {
        snprintf(reply, sizeof reply, "-refusing: %s '%s' '%.40s' (pid %d, %s), not %s",
                 have_target ? "--to resolves to" : "focus is", aimed->cls, aimed->title,
                 aimed->pid, aimed->addr[0] ? aimed->addr : "?", expect);
        return reply;
      }
      if (!have_target && !have_focus) return "-refusing: nothing has focus";
    }
    // --keep-clipboard: save what is there now, and put it back once the target has read
    // the text (or the paste failed). Every path from here on ends at `out`.
    struct clipset saved = {0};
    if (keep) clipboard_save(&saved);
    mark_inject();
    clipboard_set(argv[1], lens[1], NULL);
    wl_display_roundtrip(S.dpy);
    int serves_before = clip_serves;
    bool known = false, delivered = false;
    if (have_target) {
      if (have_focus) prev = focused;              // by address: two windows can share a title
      if (!win_focus(&target)) { snprintf(reply, sizeof reply, "-could not focus %s", target.cls); goto out; }
      // Let focus land before the keys: a chord sent mid-switch can reach the window
      // that is losing focus. This waits on the compositor's own answer, not on a clock.
      for (int i = 0; i < 40; i++) {
        char fc[64], ft[256];
        if (hypr_focus(fc, sizeof fc, ft, sizeof ft) && !strcmp(focus_addr, target.addr)) break;
        usleep(5000);
      }
      snprintf(cls, sizeof cls, "%s", target.cls);
      snprintf(title, sizeof title, "%s", target.title);
      have_focus = true;
    }
    trace("aimed     serves=%d at %s '%s'", serves_before, aimed->addr, aimed->title);
    // Terminals paste with Ctrl+Shift+V, everything else with Ctrl+V.
    if (!strcmp(chord, "auto")) chord = (have_focus && is_terminal(cls, aimed->pid)) ? "ctrl+shift+v" : "ctrl+v";
    // From here the paste is aimed at one process, and it is finished when THAT process
    // has read the data — not when anyone has. The chord goes out, and we then serve the
    // selection until the pipe whose reader is the target has been filled. Only after that
    // is Enter sent, and only after that does this call return, so neither our own Enter
    // nor the next call's clipboard can get ahead of the text. Nothing here is a delay to
    // tune: the wait ends on an event, and the one number is how long to keep trying
    // before saying, truthfully, that it did not happen.
    paste_target_pid = aimed->pid; paste_target_xwl = aimed->xwl; target_served = false;
    trace("chord     %s -> pid %d '%s'", chord, aimed->pid, aimed->title);
    if ((err = key_chord(chord))) { paste_target_pid = 0; snprintf(reply, sizeof reply, "-%s: %s", err, chord); goto out; }
    known = aimed->pid > 0 && !aimed->xwl;         // a reader we can name: a native Wayland client
    for (int i = 0; i < 400 && !(known ? target_served : clip_serves > serves_before); i++) {
      wl_display_flush(S.dpy);
      struct pollfd pf = { wl_display_get_fd(S.dpy), POLLIN, 0 };
      if (poll(&pf, 1, 5) > 0) wl_display_dispatch(S.dpy); else wl_display_dispatch_pending(S.dpy);
    }
    delivered = known ? target_served : clip_serves > serves_before;
    paste_target_pid = 0;
    trace("waited    delivered=%d serves=%d (was %d)", delivered, clip_serves, serves_before);
    if (!delivered) {
      // The keys were sent and the window did not paste. Say so, and do NOT press Enter:
      // submitting the line now would submit it empty, which is the failure this replaces.
      if (restore && prev.addr[0]) win_focus(&prev);
      snprintf(reply, sizeof reply, "-not pasted: %s '%.40s' (pid %d) never asked for the clipboard after %s%s",
               aimed->cls, aimed->title, aimed->pid, chord, press_enter ? "; Enter was not sent" : "");
      goto out;
    }
    if (press_enter) trace("enter");
    if (press_enter && (err = key_chord("enter"))) { snprintf(reply, sizeof reply, "-%s", err); goto out; }
    if (restore && prev.addr[0]) win_focus(&prev);      // --restore: hand focus back
    snprintf(reply, sizeof reply, "+pasted %zu bytes into %s (%s)%s%s", lens[1],
             cls[0] ? cls : "the focused window", chord,
             known ? "" : aimed->xwl ? " [unverified: an X11 window, whose clipboard Hyprland reads on its behalf]"
                                     : " [unverified: no window identity to check the reader against]",
             (restore && prev.addr[0]) ? ", focus restored" : "");
  out:
    if (keep) {
      // A verified read has already been written out in full (src_send writes the whole
      // payload before it returns), so the old contents can go straight back. An unverified
      // one may be read late (Hyprland reads for an X11 window on its own schedule), so it
      // gets a short grace period first, during which the clipboard is still served.
      if (delivered && !known) serve_events_ms(300);
      clipboard_put_back(&saved);
      clipset_free(&saved);
      if (reply[0] == '+') strncat(reply, ", clipboard restored", sizeof reply - strlen(reply) - 1);
    }
    return reply;
  }
  snprintf(reply, sizeof reply, "-unknown verb '%s'", v); return reply;
}

// ---------- daemon ----------
void serve(int cfd, handler_fn handler) {
  uint32_t n32;
  if (read_all(cfd, &n32, 4) < 0) return;
  int argc = (int)ntohl(n32);
  if (argc < 1 || argc > 16) return;
  char *argv[16]; size_t lens[16];
  for (int i = 0; i < argc; i++) {
    uint32_t l;
    if (read_all(cfd, &l, 4) < 0) { for (int j = 0; j < i; j++) free(argv[j]); return; }
    lens[i] = ntohl(l);
    if (lens[i] > MAX_MSG) { for (int j = 0; j < i; j++) free(argv[j]); return; }
    argv[i] = malloc(lens[i] + 1);
    if (read_all(cfd, argv[i], lens[i]) < 0) { for (int j = 0; j <= i; j++) free(argv[j]); return; }
    argv[i][lens[i]] = 0;                       // usable as a string too
  }
  char *extra = NULL; size_t extra_len = 0;
  const char *r = handler(argc, argv, lens, &extra, &extra_len);
  size_t rl = strlen(r);
  char *out = malloc(rl + extra_len); memcpy(out, r, rl);
  if (extra_len) memcpy(out + rl, extra, extra_len);
  uint32_t n = htonl((uint32_t)(rl + extra_len));
  write_all(cfd, &n, 4); write_all(cfd, out, rl + extra_len);
  free(out); free(extra);
  for (int i = 0; i < argc; i++) free(argv[i]);
}
static int daemon_main(void) {
  S.dpy = wl_display_connect(NULL);
  if (!S.dpy) die("no Wayland display (WAYLAND_DISPLAY=%s)", getenv("WAYLAND_DISPLAY") ? getenv("WAYLAND_DISPLAY") : "unset");
  struct wl_registry *reg = wl_display_get_registry(S.dpy);
  wl_registry_add_listener(reg, &registry_listener, NULL);
  wl_display_roundtrip(S.dpy);
  if (!S.seat) die("compositor exposes no wl_seat");
  if (!S.ptr_mgr) die("compositor does not implement zwlr_virtual_pointer_manager_v1");
  if (!S.kbd_mgr) die("compositor does not implement zwp_virtual_keyboard_manager_v1");
  if (!S.dc_mgr) die("compositor does not implement zwlr_data_control_manager_v1");
  for (int i = 0; i < S.n_outs; i++) if (!S.outs[i].xdg) output_watch(&S.outs[i]);
  wl_display_roundtrip(S.dpy);                       // learn the logical layout
  keyboard_init();
  if (S.idle_mgr) {
    S.idle_note = ext_idle_notifier_v1_get_idle_notification(S.idle_mgr, idle_threshold(), S.seat);
    ext_idle_notification_v1_add_listener(S.idle_note, &idle_listener, NULL);
  }
  S.dc_dev = zwlr_data_control_manager_v1_get_data_device(S.dc_mgr, S.seat);
  zwlr_data_control_device_v1_add_listener(S.dc_dev, &dev_listener, NULL);
  wl_display_roundtrip(S.dpy);

  int lfd = listen_sock();

  S.running = true;
  while (S.running) {
    while (wl_display_prepare_read(S.dpy) != 0) wl_display_dispatch_pending(S.dpy);
    wl_display_flush(S.dpy);
    struct pollfd p[2] = { { wl_display_get_fd(S.dpy), POLLIN, 0 }, { lfd, POLLIN, 0 } };
    int n = poll(p, 2, -1);
    if (n < 0 && errno == EINTR) { wl_display_cancel_read(S.dpy); continue; }
    if (p[0].revents & POLLIN) wl_display_read_events(S.dpy); else wl_display_cancel_read(S.dpy);
    wl_display_dispatch_pending(S.dpy);
    if (p[1].revents & POLLIN) {
      int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
      if (cfd >= 0) { serve(cfd, handle); close(cfd); }
    }
    if (wl_display_get_error(S.dpy)) break;          // compositor went away
  }
  unlink(sock_path());
  return 0;
}
int listen_sock(void) {
  signal(SIGPIPE, SIG_IGN);                          // a client that leaves mid-reply is normal
  int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  struct sockaddr_un a = { .sun_family = AF_UNIX };
  snprintf(a.sun_path, sizeof a.sun_path, "%s", sock_path());
  unlink(a.sun_path);
  if (bind(lfd, (struct sockaddr *)&a, sizeof a) < 0) die("bind %s: %s", a.sun_path, strerror(errno));
  if (listen(lfd, 16) < 0) die("listen: %s", strerror(errno));
  chmod(a.sun_path, 0600);
  return lfd;
}

// ---------- client ----------
static int connect_sock(void) {
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  struct sockaddr_un a = { .sun_family = AF_UNIX };
  snprintf(a.sun_path, sizeof a.sun_path, "%s", sock_path());
  if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0) return fd;
  close(fd); return -1;
}
static int start_daemon(const char *self) {
  pid_t pid = fork();
  if (pid < 0) return -1;
  if (pid == 0) {
    setsid();
    int null = open("/dev/null", O_RDWR);
    dup2(null, 0); dup2(null, 1); dup2(null, 2);
    execlp(self, self, "--daemon", (char *)NULL);
    _exit(127);
  }
  for (int i = 0; i < 300; i++) {                    // up to ~3 s for the first start
      int fd = connect_sock(); if (fd >= 0) return fd;
    struct timespec t = { 0, 10 * 1000 * 1000 }; nanosleep(&t, NULL);
  }
  return -1;
}
static void usage(FILE *to) {
  fputs(
  "agentdotool — verified input and clipboard for AI agents, over Wayland protocols (no uinput,\n"
  "no root) or, with AGENTDOTOOL_X11 set, an X display\n\n"
  "  agentdotool move X Y [--rel]          move the pointer (logical coordinates, or relative)\n"
  "  agentdotool click [left|right|middle] [X Y] [--hold MS] [--settle MS] [--instant]\n"
  "                               timed like a hand: move, wait 40 ms, press, hold 80 ms,\n"
  "                               release; --instant sets both to 0\n"
  "  agentdotool down|up BUTTON            press or release, for drags\n"
  "  agentdotool scroll DX DY\n"
  "  agentdotool key [--gap MS] CHORD...   e.g. ctrl+v, enter, alt+e, down*5; --gap spaces the events\n"
  "  agentdotool copy [--type MIME] TEXT|- put TEXT (or stdin) on the clipboard, any bytes\n"
  "  agentdotool get [--type MIME]         print the clipboard\n"
  "  agentdotool types                     mime types on the clipboard\n"
  "  agentdotool paste [--chord C] [--enter] [--expect WIN] [--to WIN] [--restore]\n"
  "                    [--keep-clipboard] TEXT|-\n"
  "                               clipboard + chord in one round trip; --chord auto (the\n"
  "                               default) picks Ctrl+Shift+V for terminals, Ctrl+V elsewhere.\n"
  "                               --to raises WIN first and --restore puts focus back after.\n"
  "                               --expect refuses, changing nothing, unless the window the\n"
  "                               paste is aimed at matches WIN. `pasted` means the target\n"
  "                               process read the text; `not pasted` means it never asked,\n"
  "                               and Enter is withheld. X11 windows under Xwayland cannot\n"
  "                               be checked and say [unverified]. --keep-clipboard puts\n"
  "                               back what was on the clipboard (every type) once the\n"
  "                               target has read the text\n"
  "  agentdotool focus [WIN]               focused window as class TAB title TAB pid TAB address,\n"
  "                               or raise a match\n"
  "  agentdotool win [WIN]                 list windows: address, geometry, pid, class, title\n"
  "  agentdotool idle                      is the human using the machine right now?\n"
  "  agentdotool outputs                   logical screen layout\n"
  "  agentdotool pos                       where the pointer is, as X Y\n"
  "  agentdotool ping | agentdotool stop            check or stop the daemon (it starts itself)\n\n"
  "WIN names a window, for win, focus, --to and --expect:\n"
  "  0x…        the address `agentdotool win` prints — unique for the window's life\n"
  "  pid:N      the client that owns the surface\n"
  "  proc:N     N or any ancestor of it — how you name the window a PROGRAM runs in, since\n"
  "             a terminal's surface belongs to the emulator, not to what runs inside it\n"
  "  else       a case-insensitive regex over \"class title\"\n"
  "A title is written by the window itself and is not unique, so prefer an exact form when\n"
  "a paste must not land in the wrong window. On Wayland, win/focus/pos and --to need\n"
  "Hyprland's IPC; the other verbs work on any compositor with the protocols agentdotool uses.\n\n"
  "Text goes in by PASTING, never by typing: a paste costs the same at any length and\n"
  "cannot drop characters. There is deliberately no `type` verb.\n\n"
  "Injecting verbs refuse while the human is active (ext_idle_notifier, threshold\n"
  "$AGENTDOTOOL_IDLE_MS, default 2000 ms). Override with --force or AGENTDOTOOL_FORCE=1.\n\n"
  "AGENTDOTOOL_X11=:N drives that X display instead, through XTEST and its own CLIPBOARD, with the\n"
  "same verbs. X only: `agentdotool size WIN W H`, and down/up also take key names\n"
  "(`agentdotool up ctrl alt shift super`). No idle guard there. AGENTDOTOOL_X11_SETTLE_MS waits before a\n"
  "paste chord, for remote-desktop clients that render the clipboard lazily.\n"
  "AGENTDOTOOL_TRACE=FILE (set when the daemon starts) logs every step of a paste.\n", to);
}
int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "--daemon")) return x11_display() ? x11_daemon_main(x11_display()) : daemon_main();
  if (argc > 1 && (!strcmp(argv[1], "-V") || !strcmp(argv[1], "--version"))) { puts("agentdotool " AGENTDOTOOL_VERSION); return 0; }
  if (argc > 1 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) { usage(stdout); return 0; }
  if (argc < 2) { usage(stderr); return 1; }

  // `-` as a payload means stdin: binary-safe, and quoting can never mangle it
  char *stdin_buf = NULL; size_t stdin_len = 0;
  for (int i = 2; i < argc; i++) {
    if (strcmp(argv[i], "-")) continue;
    size_t cap = 65536; stdin_buf = malloc(cap);
    for (;;) {
      if (stdin_len == cap) { cap *= 2; stdin_buf = realloc(stdin_buf, cap); }
      ssize_t n = read(0, stdin_buf + stdin_len, cap - stdin_len);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) break;
      stdin_len += (size_t)n;
    }
    stdin_buf[stdin_len] = 0; argv[i] = stdin_buf; break;
  }
  bool force = getenv("AGENTDOTOOL_FORCE") && *getenv("AGENTDOTOOL_FORCE") == '1';
  struct arg wire[9]; int wn = 0;
  const char *verb = argv[1];
  #define PAYLOAD(x) ((struct arg){ (x), ((x) == stdin_buf) ? stdin_len : strlen(x) })
  #define STR(x) ((struct arg){ (x), strlen(x) })

  if (!strcmp(verb, "paste")) {
    const char *chord = "auto", *expect = "", *ent = "no", *to = "", *restore = "no", *keep = "no", *text = NULL;
    for (int i = 2; i < argc; i++) {
      if (!strcmp(argv[i], "--chord") && i + 1 < argc) chord = argv[++i];
      else if (!strcmp(argv[i], "--expect") && i + 1 < argc) expect = argv[++i];
      else if (!strcmp(argv[i], "--to") && i + 1 < argc) to = argv[++i];
      else if (!strcmp(argv[i], "--enter")) ent = "enter";
      else if (!strcmp(argv[i], "--restore")) restore = "restore";
      else if (!strcmp(argv[i], "--keep-clipboard")) keep = "keep";
      else if (!strcmp(argv[i], "--force")) force = true;
      else if (!text) text = argv[i];
    }
    if (!text) { fprintf(stderr, "agentdotool: paste needs text (or - for stdin)\n"); return 1; }
    wire[wn++] = STR("paste"); wire[wn++] = PAYLOAD(text); wire[wn++] = STR(chord);
    wire[wn++] = STR(ent); wire[wn++] = STR(expect); wire[wn++] = STR(to); wire[wn++] = STR(restore);
    wire[wn++] = STR(keep);
  } else if (!strcmp(verb, "copy")) {
    const char *mime = "", *text = NULL;
    for (int i = 2; i < argc; i++) {
      if (!strcmp(argv[i], "--type") && i + 1 < argc) mime = argv[++i];
      else if (!strcmp(argv[i], "--force")) force = true;
      else if (!text) text = argv[i];
    }
    if (!text) { fprintf(stderr, "agentdotool: copy needs text (or - for stdin)\n"); return 1; }
    wire[wn++] = STR("copy"); wire[wn++] = PAYLOAD(text); wire[wn++] = STR(mime);
  } else if (!strcmp(verb, "get")) {
    const char *mime = "";
    for (int i = 2; i < argc; i++) if (!strcmp(argv[i], "--type") && i + 1 < argc) mime = argv[++i];
    wire[wn++] = STR("get"); wire[wn++] = STR(mime);
  } else if (!strcmp(verb, "move")) {
    const char *xs = NULL, *ys = NULL; bool rel = false;
    for (int i = 2; i < argc; i++) {
      if (!strcmp(argv[i], "--rel")) rel = true;
      else if (!strcmp(argv[i], "--force")) force = true;
      else if (!xs) xs = argv[i]; else if (!ys) ys = argv[i];
    }
    if (!xs || !ys) { fprintf(stderr, "agentdotool: move needs X Y (--rel for relative)\n"); return 1; }
    wire[wn++] = STR("move"); wire[wn++] = STR(xs); wire[wn++] = STR(ys);
    if (rel) wire[wn++] = STR("rel");
  } else if (!strcmp(verb, "click")) {
    static char holdbuf[24], settlebuf[24]; const char *hold = NULL, *settle = NULL;
    wire[wn++] = STR("click");
    for (int i = 2; i < argc && wn < 6; i++) {
      if (!strcmp(argv[i], "--hold") && i + 1 < argc) { hold = argv[++i]; continue; }
      if (!strcmp(argv[i], "--settle") && i + 1 < argc) { settle = argv[++i]; continue; }
      if (!strcmp(argv[i], "--instant")) { hold = settle = "0"; continue; }
      if (!strcmp(argv[i], "--force")) { force = true; continue; }
      wire[wn++] = PAYLOAD(argv[i]);
    }
    if (hold) { snprintf(holdbuf, sizeof holdbuf, "hold=%s", hold); wire[wn++] = STR(holdbuf); }
    if (settle) { snprintf(settlebuf, sizeof settlebuf, "settle=%s", settle); wire[wn++] = STR(settlebuf); }
  } else if (!strcmp(verb, "key")) {
    const char *gap = NULL;
    for (int i = 1; i < argc && wn < 7; i++) {
      if (!strcmp(argv[i], "--gap") && i + 1 < argc) { gap = argv[++i]; continue; }
      if (!strcmp(argv[i], "--force")) { force = true; continue; }
      wire[wn++] = STR(argv[i]);
    }
    static char gapbuf[16];
    if (gap) { snprintf(gapbuf, sizeof gapbuf, "gap=%s", gap); wire[wn++] = STR(gapbuf); }
  } else {
    for (int i = 1; i < argc && wn < 8; i++) {
      if (!strcmp(argv[i], "--force")) { force = true; continue; }
      wire[wn++] = PAYLOAD(argv[i]);
    }
  }
  if (force) wire[wn++] = STR("!force");

  int fd = connect_sock();
  if (fd < 0) fd = start_daemon(argv[0]);
  if (fd < 0) { fprintf(stderr, "agentdotool: could not start the daemon (try: agentdotool --daemon)\n"); return 1; }
  if (send_msg(fd, wire, wn) < 0) { fprintf(stderr, "agentdotool: send failed\n"); return 1; }
  size_t len = 0; char *r = recv_msg(fd, &len);
  if (!r) { fprintf(stderr, "agentdotool: no reply\n"); return 1; }
  int rc = r[0] == '-';
  bool raw = r[0] == '=';
  if (len > 1) { if (write_all(rc ? 2 : 1, r + 1, len - 1) < 0) {} }
  if (!raw && (rc || (len > 1 && r[len - 1] != '\n'))) fputc('\n', rc ? stderr : stdout);
  free(r); free(stdin_buf); close(fd);
  return rc;
}
