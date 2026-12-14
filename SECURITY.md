# Security policy

agentdotool injects input and owns the clipboard on behalf of whoever can reach its
daemon. Please report anything that lets another user, or something that shouldn't have
control, do that.

**Report privately** through GitHub: *Security → Report a vulnerability* on this
repository. Please don't open a public issue. You'll get an answer within a week.

In scope, for example:

- reaching the daemon socket (`$XDG_RUNTIME_DIR/agentdotool-*.sock`, mode 0600) as
  another user;
- making a paste land in a window other than the one `--to`/`--expect` named;
- getting the idle guard to allow injection while a human is active, without `--force`
  or `AGENTDOTOOL_FORCE=1`;
- memory-safety bugs in the wire protocol or clipboard handling.

Out of scope: anything that needs code execution as the same user. That user can already
drive their own desktop.
