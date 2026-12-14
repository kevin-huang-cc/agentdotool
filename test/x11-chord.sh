#!/usr/bin/env bash
# --chord auto: Ctrl+Shift+V for a terminal (by exact WM_CLASS or process name), Ctrl+V
# for anything else, including classes that merely contain a terminal's name.
# shellcheck source=test/lib.sh disable=SC2015
. "$(dirname "$0")/lib.sh"
start_probe -class xterm
r=$($ADT paste --to "pid:$PROBE_PID" "t" 2>&1)
[[ $r == *"(ctrl+shift+v)" && $(last) == "fetched t" ]] && ok "terminal class gets ctrl+shift+v" || bad "terminal class: $r"
kill "$PROBE_PID" "$INNER_PID" 2>/dev/null; sleep 0.2
start_probe -class steam
r=$($ADT paste --to "pid:$PROBE_PID" "s" 2>&1)
[[ $r == *"(ctrl+v)" && $(last) == "fetched s" ]] && ok "a class containing 'st' is not a terminal" || bad "steam: $r"
exit "$fail"
