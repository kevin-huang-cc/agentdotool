#!/usr/bin/env python3
# A plain GTK text editor window for the demo: a real GtkTextView, so Ctrl+V reads the
# clipboard exactly as any GTK app does. Usage: notes.py TITLE X Y W H
import sys, gi
gi.require_version("Gtk", "3.0")
from gi.repository import Gtk, GLib
title, x, y, w, h = sys.argv[1], *map(int, sys.argv[2:6])
GLib.set_prgname("notes")
win = Gtk.Window(title=title)
win.set_wmclass("notes", "Notes")
win.move(x, y); win.set_default_size(w, h)
css = Gtk.CssProvider(); css.load_from_data(b"textview, textview text { font: 15px 'JetBrainsMono Nerd Font'; background: #fbfaf7; color: #222; } textview { padding: 14px; }")
Gtk.StyleContext.add_provider_for_screen(win.get_screen(), css, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
tv = Gtk.TextView(); tv.set_wrap_mode(Gtk.WrapMode.WORD_CHAR); tv.set_left_margin(14); tv.set_top_margin(12)
sw = Gtk.ScrolledWindow(); sw.add(tv); win.add(sw)
win.connect("destroy", Gtk.main_quit); win.show_all(); Gtk.main()
