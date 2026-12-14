# Hyprland plugin: `agentdotool-ime-bypass` (optional)

Sends agentdotool's virtual-keyboard events straight to the focused window instead of
through the input method's keyboard grab. You only need it if you run an input method
(fcitx5, IBus over the Wayland input-method protocol) **and** use `paste --to` or other
calls that raise a window and then press keys.

## The problem it fixes

Hyprland routes every keyboard that isn't the input method's own through the IME's
keyboard grab. fcitx5 releases and re-takes that grab on every focus change, and keys that
arrive during the handover are delivered to the grab being released and discarded.
agentdotool sends its paste chord within a millisecond of raising a window, so about one
paste in three was lost. agentdotool reports those as `not pasted` and withholds Enter,
so nothing is corrupted, but the paste has to be retried.

Measured on Hyprland 0.56.2 with fcitx5 5.1.23, using `AGENTDOTOOL_TRACE`, fcitx5's
`--verbose=waylandim=5,key_trace=5` and the target's `WAYLAND_DEBUG=1` together. In a
lost paste the window had focus and the clipboard offer, fcitx5 logged its handover, and
neither received a key. Pastes into the window that already has focus aren't affected.

## What it does

It hooks `CInputManager::onKeyboardKey` and `CInputManager::onKeyboardMod`. For events
from the keyboard named `hl-virtual-keyboard-agentdotool`, it empties the input-method
relay for the length of that one call, so Hyprland delivers to the seat. Hyprland
keybinds still apply, and every other keyboard (yours included) still goes through the
input method. Unloading removes the hooks.

## Use

```sh
plugin/plugin.sh load              # build against the installed headers, load live
plugin/plugin.sh check             # exit 0 = loaded
plugin/plugin.sh unload
plugin/plugin.sh enable-autoload   # load at every login (a systemd user unit)
```

Needs the Hyprland headers (`pkg-config hyprland`), `pixman` and `libdrm` development
files, and a C++26 compiler. A plugin only loads into the exact Hyprland build it was
compiled for. `autoload` rebuilds after an update, at the first login that runs the new
Hyprland.

**Crash guard:** `autoload` won't load the plugin if Hyprland has crashed since the
plugin was last loaded (a newer crash report or core dump). It stays off until you run
`plugin/plugin.sh enable-autoload`, so a bad build can't crash-loop your logins.

## If a Hyprland update breaks the build

The only dependencies are the two hooked functions and `g_pInputManager->m_relay.m_inputMethod`.
If they're renamed, find where a key event chooses between "send to the input method's
grab" and "send to the seat" (in 0.56.2: `const bool USEIME = HASIME && !DISALLOWACTION;`)
and steer agentdotool's keyboard to the seat branch.

## Risk

A plugin runs inside the compositor, so a crash in it ends your session. The hook is small
and has run daily since 2026-11, but it is optional for exactly this reason.
