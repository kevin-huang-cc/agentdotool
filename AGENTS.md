# AGENTS.md: working on agentdotool

Instructions for AI coding agents (and humans) changing this repository. Read
`README.md` first: it describes what the tool promises.

## Layout

- `src/agentdotool.c`: the CLI client, the wire protocol, and the Wayland daemon.
- `src/x11.c`: the X11 daemon (`AGENTDOTOOL_X11`), with the same verbs and replies.
- `src/agentdotool.h`: what the two share.
- `protocol/`: vendored Wayland protocol XMLs. Don't add build-time downloads.
- `plugin/`: optional Hyprland plugin (input-method bypass). Never a dependency.
- `test/`: `probe.c` is a target window that prints what it receives; `x11.sh` and
  `x11-repaste.sh` drive it on a private Xvfb (`x11-keep.sh` also uses `test/owner.c`,
  a stand-in app that owns the clipboard).
- `skills/agentdotool/SKILL.md`: how agents should *use* the tool. Keep it in step
  with the CLI.

## Commands

```sh
make                    # must be warning-free with gcc and clang
make check              # X11 tests on a private Xvfb (:97); safe to run anytime
shellcheck -x -S warning test/*.sh plugin/plugin.sh
```

## Rules

- **Never inject into the user's live session** to test a change. Use `make check`
  (Xvfb). Wayland injection tests need an idle seat or a nested compositor, and a human
  should run them.
- **Don't add a `type` verb.** Text goes in by pasting. That's the point of the tool.
- **Never report success that wasn't observed.** New verbs follow the paste model:
  wait on an event, not a timer; say `[unverified]` or fail when you can't tell.
- Every delay, retry count or threshold gets a comment with the measurement that
  justifies it.
- One binary, one daemon per display. The daemon socket is keyed by display (and
  compositor instance) and versioned (`-v1`). Bump the version when the wire protocol
  changes.
- When you add or change a verb, update `usage()`, the README command list, the skill,
  and a test in `test/x11.sh` (both backends answer the same verbs).

## `pkill -f` kills your own shell

An agent's shell command is often `bash -c '<the whole command>'`, so `pkill -f pattern`
matches the shell running it. Kill test processes by PID (the tests keep them in
variables), not by pattern.
