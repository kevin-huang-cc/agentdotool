// What agentdotool.c (the Wayland backend, the client and the wire protocol) shares with x11.c.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

// A verb's reply: "+..." succeeded, "-..." failed, "=" followed by raw bytes in *extra.
typedef const char *(*handler_fn)(int argc, char **argv, size_t *lens, char **extra, size_t *extra_len);

uint32_t now_ms(void);
void die(const char *fmt, ...);
void trace(const char *fmt, ...);
int ppid_of(int pid);
bool is_terminal(const char *window_class, int pid);   // pastes with ctrl+shift+v

// A click timed like a hand (measured on a mouse: a press is held ~60-150 ms).
#define CLICK_SETTLE_MS 40
#define CLICK_HOLD_MS 80
// A clipboard's contents: one entry per MIME type (or X target name), each with its own bytes.
#define CLIP_MAX 16
struct clipset { int n; char *mime[CLIP_MAX]; char *data[CLIP_MAX]; size_t len[CLIP_MAX]; };
void clipset_free(struct clipset *c);
bool clipset_add(struct clipset *c, const char *mime, const char *data, size_t len);   // copies
void clipset_text(struct clipset *c, const char *data, size_t len, const char *mime); // TEXT or one MIME
int clipset_find(const struct clipset *c, const char *mime);   // -1 when absent
int clipset_pick(const struct clipset *c, const char *want);   // want, else UTF-8 text, else the first
bool clip_meta_target(const char *name);   // TARGETS, MULTIPLE, …: not content, never saved

int read_all(int fd, void *buf, size_t n);
int write_all(int fd, const void *buf, size_t n);
const char *sock_path(void);
int listen_sock(void);
void serve(int cfd, handler_fn handle);

// AGENTDOTOOL_X11=:99 points agentdotool at an X server (Xvfb, a VNC server's display, …) instead of Wayland.
static inline const char *x11_display(void) {
  const char *x = getenv("AGENTDOTOOL_X11");
  return x && *x ? x : NULL;
}
int x11_daemon_main(const char *display);
