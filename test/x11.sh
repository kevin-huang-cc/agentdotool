#!/usr/bin/env bash
# Every verb against a scratch Xvfb and the probe window: the reply agentdotool gives, and what the
# probe actually received.
# shellcheck source=test/lib.sh disable=SC2015
. "$(dirname "$0")/lib.sh"
start_probe

check "ping"                         $ADT ping
r=$($ADT copy "hello, world"); [[ $r == "12 bytes on the clipboard" ]] && ok "copy" || bad "copy: $r"
[[ $($ADT get) == "hello, world" ]] && ok "get" || bad "get"
$ADT types | grep -qx UTF8_STRING && ok "types" || bad "types"
# arbitrary bytes, NULs included, survive a round trip unchanged (no trailing newline added)
printf 'a\0b\n\xff' | $ADT copy --type application/octet-stream - >/dev/null
[[ $($ADT get --type application/octet-stream | od -An -tx1 | tr -d ' \n') == "6100620aff" ]] && ok "binary round trip" || bad "binary round trip"

$ADT win "pid:$PROBE_PID" | grep -q "Probe" && ok "win pid:" || bad "win pid:"
# proc: walks UP from a process to the window it runs in: INNER_PID is a child of the
# probe, so proc: must find the probe's window from it, and pid: must not
$ADT win "proc:$INNER_PID" | grep -q "Probe" && ok "win proc: walks to the parent's window" || bad "win proc:"
$ADT win "pid:$INNER_PID" >/dev/null 2>&1 && bad "pid: does not walk" || ok "pid: does not walk"
$ADT win "probe" | grep -q "agentdotool probe" && ok "win regex" || bad "win regex"
$ADT win "no-such-window" >/dev/null 2>&1 && bad "win no match fails" || ok "win no match fails"
$ADT focus "pid:$PROBE_PID" | grep -q "^Probe" && ok "focus" || bad "focus"

$ADT key a >/dev/null; [[ $(last) == "key a" ]] && ok "key" || bad "key: $(tail -1 "$OUT")"
n=$(wc -l <"$OUT"); $ADT key 'down*3' >/dev/null; sleep 0.2
[[ $(( $(wc -l <"$OUT") - n )) == 3 && $(tail -1 "$OUT") == "key Down" ]] && ok "key repeat" || bad "key repeat"
$ADT key nosuchkey >/dev/null 2>&1 && bad "unknown key fails" || ok "unknown key fails"

$ADT click left 50 40 >/dev/null; [[ $(last) == "button 1 50 40" ]] && ok "click" || bad "click: $(tail -1 "$OUT")"
$ADT click right 10 10 --instant >/dev/null; [[ $(last) == "button 3 10 10" ]] && ok "click --instant" || bad "click --instant"
$ADT move 120 60 >/dev/null; [[ $($ADT pos) == "120 60" ]] && ok "move/pos" || bad "move/pos: $($ADT pos)"
$ADT move 5 -10 --rel >/dev/null; [[ $($ADT pos) == "125 50" ]] && ok "move --rel" || bad "move --rel: $($ADT pos)"

r=$($ADT paste --to "pid:$PROBE_PID" "pasted text" 2>&1)
[[ $r == pasted* && $(last) == "fetched pasted text" ]] && ok "paste --to (verified)" || bad "paste --to: $r | $(tail -1 "$OUT")"
r=$($ADT paste --to "pid:$PROBE_PID" "Grüße 你好 🚀" 2>&1)
[[ $r == pasted* && $(last) == "fetched Grüße 你好 🚀" ]] && ok "paste Unicode (accents, CJK, emoji)" || bad "paste Unicode: $r | $(tail -1 "$OUT")"
n=$(wc -l <"$OUT")
r=$($ADT paste --expect 'no-such-window' "must not land" 2>&1); rc=$?
sleep 0.2
[[ $rc != 0 && $r == refusing* && $(wc -l <"$OUT") == "$n" ]] && ok "paste --expect refuses, changes nothing" || bad "paste --expect: $r"
r=$($ADT paste --to "pid:$PROBE_PID" --enter "line" 2>&1); sleep 0.2
[[ $r == pasted* && $(tail -2 "$OUT" | head -1) == "fetched line" && $(tail -1 "$OUT") == "key Return" ]] && ok "paste --enter" || bad "paste --enter: $r"

exit "$fail"
