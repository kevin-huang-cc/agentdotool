#!/usr/bin/env python3
# The demo's "agent" pane. It shows each command (typed out for the viewer, then RUN for
# real with subprocess) and agentdotool's real reply. Usage: console.py SCRIPT X Y W H
# SCRIPT lines: "$ command" shows and runs it; "# text" is a dim caption; "run CMD" runs
# CMD unseen (scene setup); "sleep N" pauses. Variables come from the environment.
import os, sys, time, threading, subprocess, gi
gi.require_version("Gtk", "3.0")
from gi.repository import Gtk, GLib, Pango
script, x, y, w, h = sys.argv[1], *map(int, sys.argv[2:6])
GLib.set_prgname("agent")
win = Gtk.Window(title="agent — bash"); win.set_wmclass("agent", "Agent")
win.move(x, y); win.set_default_size(w, h)
css = Gtk.CssProvider(); css.load_from_data(b"textview, textview text { font: 14px 'JetBrainsMono Nerd Font'; background: #16161e; color: #c0caf5; } textview { padding: 14px; }")
Gtk.StyleContext.add_provider_for_screen(win.get_screen(), css, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
tv = Gtk.TextView(editable=False, cursor_visible=False); tv.set_wrap_mode(Gtk.WrapMode.WORD_CHAR)
tv.set_left_margin(16); tv.set_top_margin(14); tv.set_right_margin(12)
buf = tv.get_buffer()
tags = {n: buf.create_tag(n, foreground=c) for n, c in
        [("prompt", "#7aa2f7"), ("ok", "#9ece6a"), ("bad", "#f7768e"), ("dim", "#565f89"), ("cmd", "#c0caf5")]}
buf.create_tag("b", weight=Pango.Weight.BOLD)
sw = Gtk.ScrolledWindow(); sw.add(tv); win.add(sw)

def put(text, *t):
    def f():
        buf.insert_with_tags_by_name(buf.get_end_iter(), text, *t) if t else buf.insert(buf.get_end_iter(), text)
        tv.scroll_to_iter(buf.get_end_iter(), 0, False, 0, 0)
    done = threading.Event()
    GLib.idle_add(lambda: (f(), done.set()) and False); done.wait()

def run():
    time.sleep(1.2)
    env = os.environ.get("DEMO_ENV")              # KEY=VALUE lines, e.g. pids of windows
    if env:                                       # that start after this pane does
        for _ in range(100):
            if os.path.exists(env): break
            time.sleep(0.1)
        for kv in open(env).read().split():
            k, _, v = kv.partition("="); os.environ[k] = v
    for raw in open(script):
        line = raw.rstrip("\n")
        if not line: continue
        if line.startswith("sleep "): time.sleep(float(line[6:])); continue
        if line.startswith("run "): subprocess.run(["bash", "-c", line[4:]], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL); continue
        if line.startswith("# "): put(line + "\n", "dim"); time.sleep(0.9); continue
        if line.startswith("$ "):
            cmd = line[2:]
            shown = os.path.expandvars(cmd)                     # what an agent would really run
            put("$ ", "prompt", "b")
            for ch in shown: put(ch, "cmd"); time.sleep(0.028)   # for the viewer only
            put("\n"); time.sleep(0.35)
            p = subprocess.run(["bash", "-c", cmd], capture_output=True, text=True)
            out = (p.stdout + p.stderr).rstrip()
            if out:
                tag = "bad" if p.returncode else ("ok" if out.startswith(("pasted", "+")) else "cmd")
                if "took " in out and "pasted" not in out: tag = "bad"     # the slow side of a race
                put(out + "\n", tag)
            put("\n"); time.sleep(1.0)
    open(os.environ["DEMO_DONE"], "w").close()
win.connect("destroy", Gtk.main_quit); win.show_all()
threading.Thread(target=run, daemon=True).start(); Gtk.main()
