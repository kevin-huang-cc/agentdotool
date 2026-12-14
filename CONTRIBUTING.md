# Contributing to agentdotool

Thanks for helping. agentdotool is small on purpose: one C binary, one daemon per display,
no runtime dependencies beyond Wayland, xkbcommon and Xlib. Changes that keep it that way
are the easiest to merge.

## The most useful contributions right now

- **Reports from compositors other than Hyprland** (Sway, river, niri, labwc, Wayfire…):
  which verbs worked, which failed, and the output of `agentdotool outputs` and
  `agentdotool idle`. Use the "Compositor report" issue form.
- Window verbs (`win`, `focus`, `paste --to`) for compositors other than Hyprland,
  starting with Sway's IPC.
- `agentdotool wait …` (see the README roadmap).

## Before you open a pull request

1. Open an issue first for anything bigger than a bug fix, so we can agree on the shape.
2. `make` must build with **no warnings** (gcc and clang).
3. `make check` must pass. It starts its own Xvfb on `:97` (`AGENTDOTOOL_TEST_DPY` to
   change it) and never touches your session.
4. A bug fix comes with a test that fails before it, when the bug can be reproduced on
   Xvfb. `test/probe.c` is a target window that prints everything it receives.
5. Measure, don't guess. If a change is about speed or reliability, put before/after
   numbers in the PR. Every delay in the code has a measurement behind it in a comment,
   and new ones need the same.

## Design rules

- **No `type` verb**, unless a measurement shows a case that pasting can't handle.
- **Never report success that didn't happen.** If agentdotool can't verify something, it
  says `[unverified]` or fails. It never guesses.
- **No uinput, no root, no compositor-specific ABI in the main binary.** Compositor
  plugins live in `plugin/` and stay optional; agentdotool must work (and report lost
  input) without them.
- **No build-time downloads.** Protocol XMLs are vendored in `protocol/`.
- Comments explain *why*, with the evidence: what was measured, traced or seen.

## Testing on a live Wayland session

Injection tests move your pointer and type into your windows. Run them only when you
aren't using the machine. The idle guard will refuse anyway while you are active. A
nested compositor (e.g. `Hyprland` started from inside your session) gets its own
`WAYLAND_DISPLAY`, and agentdotool keys its daemon by display, so it follows.
`AGENTDOTOOL_TRACE=/tmp/trace.log` on the daemon logs every step of a paste, including
which process read the clipboard.

## AI-assisted contributions

Welcome. agentdotool is a tool for agents, and much of it was written with one. The rules:

- **You are responsible for every line you submit.** Read it, build it, run `make check`.
- **Say so in the PR** (the template asks): which tool, and what it did.
- No unreviewed bulk changes, and no drive-by "cleanup" PRs that only reformat code.
- Agents working in this repo should read [AGENTS.md](AGENTS.md) first.

## Commit messages

An imperative summary line under ~72 characters that says what changed and why it
matters ("Re-take the clipboard for a repeat paste the target already read"), then a
body with the evidence if there is any.

By contributing you agree that your contributions are licensed under the MIT license.
