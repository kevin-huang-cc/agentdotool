# shellcheck shell=bash disable=SC2034
# Shared by the X11 tests: a scratch Xvfb, the probe window on it, and a tiny assert kit.
# Never points at a display you are using: it starts its own (AGENTDOTOOL_TEST_DPY, default :97).
set -u
cd "$(dirname "$0")/.." || exit 2
DPY=${AGENTDOTOOL_TEST_DPY:-:97}
export AGENTDOTOOL_X11=$DPY
ADT=./agentdotool
fail=0
[ -x "$ADT" ] && [ -x build/probe ] || { echo "run: make agentdotool build/probe"; exit 2; }
Xvfb "$DPY" -noreset -nolisten tcp >/dev/null 2>&1 & XPID=$!
OUT=$(mktemp)
PROBE_PID=; INNER_PID=
cleanup() { [ -n "$INNER_PID" ] && kill "$INNER_PID" 2>/dev/null; [ -n "$PROBE_PID" ] && kill "$PROBE_PID" 2>/dev/null; $ADT stop >/dev/null 2>&1; kill "$XPID" 2>/dev/null; rm -f "$OUT"; }
trap cleanup EXIT
for _ in $(seq 50); do DISPLAY=$DPY xdpyinfo >/dev/null 2>&1 && break; sleep 0.1; done
start_probe() {  # [-c]
  # The probe execs over a shell that first started a `sleep`, so that sleep is a child of
  # the probe: a program running "inside" the window, the way an agent runs in a terminal.
  DISPLAY=$DPY sh -c 'sleep 600 & exec build/probe "$@"' probe "$@" >"$OUT" & PROBE_PID=$!
  for _ in $(seq 50); do grep -q ready "$OUT" && break; sleep 0.1; done
  grep -q ready "$OUT" || { echo "probe did not start"; exit 2; }
  INNER_PID=$(ps -o pid= --ppid "$PROBE_PID" | tr -d ' ')
  return
}
ok()   { echo "ok    $1"; }
bad()  { echo "FAIL  $1"; fail=1; }
last() { sleep 0.2; tail -1 "$OUT"; }
# check NAME COMMAND...: passes when the command exits 0
check() { local n=$1; shift; if "$@" >/dev/null 2>&1; then ok "$n"; else bad "$n"; fi; }
