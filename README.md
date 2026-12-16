# agentdotool

[![CI](https://github.com/kevin-huang-cc/agentdotool/actions/workflows/ci.yml/badge.svg)](https://github.com/kevin-huang-cc/agentdotool/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/license-MIT-green.svg)](LICENSE)

**agentdotool is an xdotool/ydotool alternative for AI agents on Linux.** It moves the
mouse, presses keys and pastes text on Wayland (Hyprland, Sway and other wlroots
compositors) and on X11/Xvfb. Every paste is verified: it tells you whether the target app
actually read the text. It needs no root and no uinput, and it won't inject input while a
human is using the machine.

```sh
agentdotool paste --to pid:4242 --enter "git status"   # raise that window, paste, verify, Enter
pasted 10 bytes into foot (ctrl+shift+v)
```

It is one small C binary plus a daemon that starts itself on first use. A call takes about 0.5 ms.

It fixes the problems people hit most with ydotool, wtype and friends:

- **Mouse coordinates are exact.** `move X Y` takes the compositor's logical
  coordinates across all monitors, with scaling handled. No jumping to the top edge,
  no half-resolution moves.
- **Any language, accents, CJK and emoji.** Text goes in as one paste, so the keyboard
  layout doesn't matter and nothing gets typed wrong or dropped (Chromium included).
- **No root, no uinput, no udev rules.** It speaks the Wayland protocols directly.
- **It tells you whether it worked.** `pasted` or `not pasted`, never a silent no-op.

![An agent pane runs agentdotool: it pastes a note into a GTK editor and a message into a Chromium chat (both verified), a paste guarded by --expect is refused because the wrong window has focus, and a paste into a dialog with no text field reports "not pasted" without pressing Enter](docs/demo-tour.gif)

## Why another input tool?

Agents driving a Linux desktop have been stitching together `ydotool` (a uinput daemon that
needs root or udev rules), `wl-clipboard` and compositor CLIs. The verb they reach for
first, `type`, is the worst one available. Measured against a GTK app that timestamps
when the text arrives:

| | 20 chars | 500 | 2000 | 8000 |
|---|---|---|---|---|
| `xdotool type` (default delay) | 243 ms | 6 815 ms | 39 555 ms | — |
| `xdotool type`, every delay zeroed | 4 ms | 69 ms | 518 ms | 6 169 ms |
| `ydotool type` (defaults `-d 20 -H 20`, computed) | ~800 ms | ~20 s | ~80 s | — |
| **`agentdotool paste`** | **11 ms** | **10 ms** | **10 ms** | **10 ms** |

![The same 629 characters: xdotool type takes 7.8 s, agentdotool paste takes 0.010 s and confirms the editor read it](docs/demo-race.gif)

Typing costs time for every character and can drop keys. A paste takes the same time at
any length and is exact. **That's why agentdotool deliberately has no `type` verb.**

Speed isn't the main point, though. When an agent sends Ctrl+V, it doesn't know whether
anything happened. agentdotool answers three questions that other tools leave to guesswork:

1. **Did the text land?** A paste returns `pasted` only after the *target process* has
   read the clipboard. agentdotool checks which process holds the other end of the
   clipboard pipe, so a clipboard manager or input method that reads every selection is
   not mistaken for the target. Otherwise it returns `not pasted`, exits 1 and does
   **not** press Enter, so it never submits an empty line.
2. **Did it hit the right window?** `--to WIN` finds the window, raises it, pastes and
   (with `--restore`) gives focus back, all in one call, so focus can't change between
   the check and the keystroke. `--expect WIN` refuses and changes nothing unless the
   aimed window matches.
3. **Is a human using the machine?** Every injecting verb refuses while the seat is
   active (`ext_idle_notifier_v1`, default threshold 2 s), and the agent's own
   injections don't count as human activity. Override with `--force` when nobody is
   at the seat.

![On a live Hyprland session, agentdotool pastes into a GTK editor and into foot (Ctrl+Shift+V chosen automatically, the command runs), refuses to press a key while a person moves the mouse, and carries on two quiet seconds later](docs/demo-wayland.gif)

## Compared with other tools

| | agentdotool | xdotool | ydotool | wtype | wl-clipboard | wdotool |
|---|---|---|---|---|---|---|
| Wayland | ✅ | ❌ | ✅ (uinput) | ✅ | ✅ | ✅ |
| X11 / Xvfb | ✅ | ✅ | ✅ (uinput) | ❌ | ❌ | uinput backend |
| Needs root or uinput | no | no | yes | no | no | no¹ |
| Keys, mouse, scroll | ✅ | ✅ | ✅ | keys only | ❌ | ✅ |
| Clipboard (any MIME type, binary-safe) | ✅ | ❌ | ❌ | ❌ | ✅ | ❌ |
| Paste verified by the target's read | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| Refuses while a human is active | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| Find windows | pid, parent process, address, regex | `search` (name, pid, …) | ❌ | ❌ | ❌ | `search` |
| Types text key by key | no, on purpose | ✅ | ✅ | ✅ | — | ✅ |

¹ wdotool also has an optional uinput backend. Use xdotool or wdotool if you need
xdotool-compatible arguments or GNOME/KDE support today. Use agentdotool if the thing
driving the desktop is an agent that needs to know its actions worked.

## Related projects

agentdotool is the input-and-clipboard layer: a CLI that any script or agent can call.
If you want a complete computer-use server for an AI model, look at these too:

- [computer-use-linux](https://github.com/agent-sh/computer-use-linux): Rust MCP server
  and CLI with screenshots and accessibility trees, for GNOME, KDE and wlroots desktops.
  It verifies some actions by reading values back through accessibility.
- [hypruse](https://github.com/IlyasKhallouki/hypruse): MCP server for Hyprland that
  runs the agent on its own workspace and checks its clicks through accessibility.

They verify through the accessibility tree, which works where an app exposes it.
agentdotool verifies a paste by watching which process reads the clipboard, which works
in any Wayland app, including terminals and web pages that expose little to
accessibility. The approaches combine: such a server could call agentdotool for its
pastes.

## Install

Dependencies: `wayland`, `libxkbcommon`, `libx11`, `libxtst`. Build dependencies:
`wayland-protocols`, `pkg-config` and a C compiler.

```sh
git clone https://github.com/kevin-huang-cc/agentdotool && cd agentdotool
make && sudo make install            # or: make install PREFIX=~/.local
```

On Arch Linux, `packaging/aur/PKGBUILD` builds `agentdotool-git`.

Debian/Ubuntu build dependencies: `libwayland-dev wayland-protocols libxkbcommon-dev
libx11-dev libxtst-dev`. Fedora: `wayland-devel wayland-protocols-devel libxkbcommon-devel
libX11-devel libXtst-devel`.

## Quick start

```sh
agentdotool win                              # windows: address, WxH+X+Y, pid, class, title
agentdotool paste --to proc:$$ "hello"       # into the terminal this shell runs in
agentdotool click left 640 400               # logical coordinates, timed like a hand
agentdotool key ctrl+l 'down*3' enter
agentdotool copy --type image/png - < shot.png
agentdotool get > out.txt
agentdotool idle                             # is a human at the keyboard?
```

For an X display, such as Xvfb in an agent sandbox or a VNC session, set `AGENTDOTOOL_X11`:

```sh
AGENTDOTOOL_X11=:99 agentdotool paste --to "Firefox" "https://example.com" --enter
```

## Commands

```
agentdotool move X Y [--rel]                 move the pointer (logical coordinates)
agentdotool click [left|right|middle] [X Y] [--hold MS] [--settle MS] [--instant]
agentdotool down|up BUTTON                   for drags (X11: key names too)
agentdotool scroll DX DY
agentdotool key [--gap MS] CHORD...          ctrl+v, enter, alt+f4, down*5
agentdotool copy [--type MIME] TEXT|-        clipboard: text, images, any bytes
agentdotool get [--type MIME]                print the clipboard
agentdotool types                            MIME types on the clipboard
agentdotool paste [--to WIN] [--expect WIN] [--restore] [--enter] [--chord C]
                  [--keep-clipboard] TEXT|-
agentdotool focus [WIN]                      show the focused window, or raise one
agentdotool win [WIN]                        list windows
agentdotool outputs | pos | idle | ping | stop | --version | --help
```

`WIN` names a window:

| form | means |
|---|---|
| `0x…` | the address `agentdotool win` prints, unique for the window's lifetime |
| `pid:N` | the process that owns the window |
| `proc:N` | N **or any ancestor of N**: the window a *program* runs in. A terminal window belongs to the emulator, not to the shell or agent inside it |
| anything else | a case-insensitive regex over `"class title"` |

Prefer an exact form when a paste must not go astray. Apps write their own window titles,
titles aren't unique, and they can change between two calls.

Exit status is 0 on success and 1 on any refusal or failure, and the reason goes to stderr.
Terminals get Ctrl+Shift+V automatically, and everything else gets Ctrl+V.

| variable | effect |
|---|---|
| `AGENTDOTOOL_X11=:N` | drive that X display instead of Wayland (XTEST plus its own CLIPBOARD) |
| `AGENTDOTOOL_IDLE_MS` | idle threshold for the human guard (default 2000) |
| `AGENTDOTOOL_FORCE=1` | skip the guard, for unattended machines |
| `AGENTDOTOOL_X11_SETTLE_MS` | wait before an X11 paste chord, for remote-desktop clients that render the clipboard lazily |
| `AGENTDOTOOL_TRACE=FILE` | log every step of a paste, with who read the clipboard (set it when the daemon starts) |

## Compositor support

| | keys, mouse, clipboard, idle guard | `win`, `focus`, `pos`, `paste --to` |
|---|---|---|
| Hyprland | ✅ tested | ✅ tested |
| Sway, river, niri and other wlroots compositors | should work (same protocols), untested | not yet |
| GNOME, KDE Plasma | ❌ they don't implement the protocols | ❌ |
| X11 / Xvfb (`AGENTDOTOOL_X11`) | ✅ tested in CI | ✅ tested in CI |

On Wayland it uses `zwlr_virtual_pointer_v1`, `zwp_virtual_keyboard_v1`,
`zwlr_data_control_v1`, `zxdg_output_v1` and `ext_idle_notifier_v1`, and Hyprland's IPC
socket for windows. Reports from other compositors are very welcome.

## For AI agents

- **Agents with a shell** (Claude Code, Codex, opencode, Cursor, your own) can call
  `agentdotool` directly. `skills/agentdotool/SKILL.md` is a portable skill that teaches
  the habits that matter: paste, don't type; name windows by pid; trust `not pasted`.
- agentdotool provides the hands, not the eyes. For screenshots, use `grim`
  (Wayland) or `import -window root` (X11), or your agent's own screenshot tool.
  Coordinates are logical, so on a scaled display divide screenshot pixels by the scale.
- [`llms.txt`](llms.txt) is a summary for language models.

## Input methods (fcitx5)

With an input method running, Hyprland sends every virtual keyboard through the IME's
keyboard grab. fcitx5 drops keys that arrive while it moves that grab on a focus change,
so about a third of `paste --to` calls report `not pasted`. They're reported, never silently lost.
[`plugin/`](plugin/) has an optional Hyprland plugin that lets agentdotool's keys
skip the grab. `plugin/plugin.sh load` builds it and loads it live.

## How it works, and what we learned on the way

- **A resident daemon** (one per Wayland display or X display, started on demand) keeps
  the protocol objects open. That makes a call ~0.5 ms instead of ~5 ms for a fresh
  connection, and the clipboard needs a live owner anyway.
- **Set the clipboard before raising the window.** A Wayland client gets the clipboard
  offer when it gains focus. If the clipboard is set after the raise, Ctrl+V can do
  nothing while a following Enter still lands, and the agent sees "success".
- **Use the seat's own keymap.** A virtual keyboard with a different keymap makes the
  compositor re-send keymaps to every client on each switch. Terminals fell 10–25 ms
  behind their own input that way.
- **"Someone read the clipboard" is not "the target did".** Clipboard managers and input
  methods read every selection within a millisecond. agentdotool attributes each read
  to a process via the pipe's other end. On X11 it compares the requestor window's
  client ID instead.
- **Xwayland windows can't be verified.** The compositor reads the Wayland clipboard on
  their behalf, so those pastes report `[unverified]`.
- **Clients that cache the clipboard** (remote-desktop clients with delayed rendering)
  only read it again after ownership changes. So agentdotool takes the clipboard again
  for a repeated paste. `test/x11-repaste.sh` covers this.

## Roadmap

- `agentdotool wait win|focus|clip`: block until a window appears, focus moves or the
  clipboard changes, so agents stop guessing with `sleep`.
- Window verbs over Sway's IPC.

## FAQ

**How do I let an AI agent type text on Wayland?**
Paste it: `agentdotool paste --to WIN "text"`. It's faster than typing at any length,
exact, and reports whether the app received it.

**What is the best xdotool replacement for Wayland?**
For scripts that need xdotool-style arguments, see wdotool. For agents, agentdotool:
it needs no root, it verifies pastes, and it uses the same commands on Wayland and X11.

**Why not ydotool?**
ydotool writes to `/dev/uinput`, so it needs root or udev rules, and it knows nothing
about windows or the clipboard. Its absolute mouse moves go through a virtual device
with no screen geometry, and its `type` sends keycodes, so non-US layouts, accents and
emoji come out wrong. Its default typing speed is 40 ms per character.

**How do I type emoji, Chinese or accented text on Wayland?**
`agentdotool paste "Grüße 你好 🚀"`. A paste doesn't depend on the keyboard layout.

**How is it different from hypruse or computer-use-linux?**
Those are full computer-use MCP servers. agentdotool is a small CLI for input and the
clipboard, with paste verification that works in any Wayland app. See
[Related projects](#related-projects).

**Does it work on GNOME or KDE?**
Not yet. They don't implement the wlroots virtual-input protocols. On those desktops,
`AGENTDOTOOL_X11` still works inside Xvfb.

**Can an agent use it in a headless container?**
Yes. Run Xvfb and set `AGENTDOTOOL_X11=:99`. The CI tests run exactly that way.

**Does pasting overwrite my clipboard?**
By default the pasted text stays on the clipboard. With `--keep-clipboard` agentdotool
saves what was there (every type: text, HTML, images) and puts it back as soon as the
target has read the text, or right away if the paste failed. Use it for dictation or any
tool that pastes on your behalf.

**Why is there no `type` command?**
Typing scales with length and can drop characters. A paste can't. If you find a field
that refuses paste, please open an issue with the details.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). `make check` runs the X11 test suite on a
private Xvfb. AI-assisted contributions are welcome, and the rules are in that file.

## License

[MIT](LICENSE). The vendored protocol XMLs in `protocol/` carry their own MIT notices.
