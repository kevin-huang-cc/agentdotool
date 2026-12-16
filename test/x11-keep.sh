#!/usr/bin/env bash
# paste --keep-clipboard: what was on the clipboard before the paste (every type of it,
# whoever owned it, or nothing at all) is there again afterwards, also when the paste fails.
# shellcheck source=test/lib.sh disable=SC2015
. "$(dirname "$0")/lib.sh"
[ -x build/owner ] || { echo "run: make build/owner"; exit 2; }
start_probe
OWNER_OUT=$(mktemp); OWNER_PID=
trap 'cleanup; [ -n "$OWNER_PID" ] && kill "$OWNER_PID" 2>/dev/null; rm -f "$OWNER_OUT"' EXIT

r=$($ADT paste --keep-clipboard --to "pid:$PROBE_PID" "into empty" 2>&1)
[[ $r == *", clipboard restored" && $(last) == "fetched into empty" ]] && ! $ADT get >/dev/null 2>&1 \
  && ok "an empty clipboard stays empty" || bad "empty: $r | get=$($ADT get 2>&1)"

DISPLAY=$DPY build/owner "old text" "<b>old</b>" >"$OWNER_OUT" & OWNER_PID=$!
for _ in $(seq 50); do grep -q owned "$OWNER_OUT" && break; sleep 0.1; done
r=$($ADT paste --keep-clipboard --to "pid:$PROBE_PID" "new text" 2>&1)
[[ $r == pasted* && $(last) == "fetched new text" ]] && ok "the target gets the new text" || bad "paste: $r | $(tail -1 "$OUT")"
[[ $($ADT get) == "old text" && $($ADT get --type text/html) == "<b>old</b>" ]] \
  && ok "another app's clipboard comes back, every type" || bad "restore: $($ADT get 2>&1) / $($ADT get --type text/html 2>&1)"

$ADT copy "mine" >/dev/null
$ADT paste --keep-clipboard --to "pid:$PROBE_PID" "other" >/dev/null 2>&1
[[ $(last) == "fetched other" && $($ADT get) == "mine" ]] && ok "our own copy comes back" || bad "own copy: $($ADT get 2>&1)"

r=$($ADT paste --keep-clipboard --chord ctrl+b --to "pid:$PROBE_PID" "never read" 2>&1)
[[ $r == "not pasted"* && $($ADT get) == "mine" ]] && ok "restored after a failed paste too" || bad "failed paste: $r | $($ADT get 2>&1)"

$ADT paste --to "pid:$PROBE_PID" "plain" >/dev/null 2>&1
[[ $($ADT get) == "plain" ]] && ok "without the flag the text stays" || bad "no flag: $($ADT get 2>&1)"
exit "$fail"
