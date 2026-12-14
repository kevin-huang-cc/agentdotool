#!/usr/bin/env bash
# Pasting the SAME text twice into a target that caches the clipboard (remote-desktop
# clients with delayed rendering do) must make it read again, so the second paste is
# verified instead of reported "not pasted".
# shellcheck source=test/lib.sh disable=SC2015
. "$(dirname "$0")/lib.sh"
start_probe -c
run() {  # text, expected probe line
  local r; r=$($ADT paste --to "pid:$PROBE_PID" "$1" 2>&1)
  local got; got=$(last)
  if [[ "$r" == pasted* && "$got" == "$2" ]]; then ok "$1 → $got"; else bad "$1 → $r | probe: $got (wanted: $2)"; fi
}
run "same text" "fetched same text"
run "same text" "fetched same text"      # a cached copy would mean agentdotool said pasted for nothing
run "other"     "fetched other"
run "same text" "fetched same text"
$ADT copy "copied first" >/dev/null 2>&1  # copy, then paste: read once, no second take needed
run "copied first" "fetched copied first"
exit "$fail"
