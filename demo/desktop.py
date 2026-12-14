#!/usr/bin/env python3
# A plain desktop background for the demo recordings (a window the WM keeps at the bottom).
import gi
gi.require_version("Gtk", "3.0")
from gi.repository import Gtk, Gdk
w = Gtk.Window(); w.set_type_hint(Gdk.WindowTypeHint.DESKTOP); w.move(0, 0); w.set_default_size(1280, 720)
css = Gtk.CssProvider(); css.load_from_data(b"window { background: linear-gradient(160deg, #2b3150, #1b1f33); } label { color: #8a93c2; font: 600 15px sans-serif; }")
Gtk.StyleContext.add_provider_for_screen(w.get_screen(), css, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
l = Gtk.Label(label="agentdotool · verified input for AI agents"); l.set_halign(Gtk.Align.END); l.set_valign(Gtk.Align.END)
l.set_margin_end(18); l.set_margin_bottom(12); w.add(l)
w.connect("destroy", Gtk.main_quit); w.show_all(); Gtk.main()
