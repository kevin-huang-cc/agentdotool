---
name: agentdotool
description: Drive a Linux desktop (Wayland/Hyprland or X11/Xvfb) with agentdotool, typing text into windows, clicking, pressing keys and using the clipboard, with verified pastes. Use when you need to put text into a GUI or terminal window, click something on screen, press keyboard shortcuts, read or set the clipboard, or find and focus a window on Linux.
---

# agentdotool

`agentdotool` is the hands for a Linux desktop. Every call returns in about a millisecond
and exits 0 on success, or 1 with the reason on stderr.

## Text: paste it, never type it

```sh
agentdotool paste --to pid:4242 --enter "your text"     # raise, paste, verify, then Enter
printf '%s' "$long_text" | agentdotool paste --to pid:4242 -   # anything, from stdin
```

- `pasted …` means the target process **read** the text. Trust it; there's no need to
  take a screenshot to check.
- `not pasted …` (exit 1) means it never arrived, and Enter was **not** sent. Retry the
  paste; don't press Enter by hand.
- `[unverified]` means an Xwayland window, which can't be checked. Confirm another way
  if it matters.
- Use stdin (`-`) for text that is long, multi-line or starts with `-`.
- Terminals get Ctrl+Shift+V automatically, and other windows get Ctrl+V.

## Naming windows: prefer exact forms

```sh
agentdotool win                     # address  WxH+X+Y  pid  class  title
agentdotool focus                   # what has focus now
```

- `pid:N`: the process that owns the window.
- `proc:N`: the window that process N runs *inside*. Use `proc:$$` for your own
  terminal, or `proc:<pid of a CLI program>` for the terminal it runs in.
- `0x…`: an address from `agentdotool win`, stable for the window's life.
- A regex over "class title" works, but titles aren't unique and change. Use it only to
  look a window up, then switch to its pid or address.
- `--expect WIN` makes a paste refuse, with no side effects, unless it is aimed at WIN.
  Use it when pasting into whatever has focus.
- `--restore` hands focus back after `--to`.
- `--keep-clipboard` puts back whatever the user had on the clipboard once the target has
  read the text. Use it whenever a human shares the machine.

## Keys and mouse

```sh
agentdotool key ctrl+l              # chords: ctrl, shift, alt, super + key
agentdotool key 'down*5' enter      # repeat with *N; several chords in order
agentdotool click left 640 400      # LOGICAL coordinates (see below)
agentdotool scroll 0 3              # positive = down
agentdotool down left; agentdotool move 900 500; agentdotool up left   # drag
```

Coordinates are logical (compositor) pixels. If a screenshot is larger because of
display scaling, divide its pixel positions by the scale. `agentdotool outputs` prints
the logical layout.

## Clipboard

```sh
agentdotool copy "text"                          # or: … | agentdotool copy -
agentdotool copy --type image/png - < file.png   # any MIME type, binary-safe
agentdotool get                                  # print it
agentdotool types                                # what's on it
```

## When it refuses

- `the human is using this machine right now`: someone is typing or moving the mouse.
  Wait and retry; don't pass `--force` unless the user said the machine is unattended.
- `window verbs on Wayland need Hyprland's IPC`: window lookup isn't available on this
  compositor. Use plain `paste` into the focused window with `--expect` instead.

## Seeing

agentdotool doesn't take screenshots. Use your own screenshot tool, `grim` (Wayland) or
`import -window root` (X11). Before looking at all, check whether the app writes its
state somewhere you can read: that's cheaper and more exact than pixels.

## X11 / Xvfb

Prefix any command with `AGENTDOTOOL_X11=:99` (the display) to drive an X server. The
verbs and replies are the same.
