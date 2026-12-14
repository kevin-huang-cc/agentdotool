#!/usr/bin/env bash
# Records demo-wayland on a LIVE Hyprland session: it switches to an empty workspace,
# opens the agent pane, a GTK editor and a foot terminal (empty environment, temporary
# HOME, so no prompt, history or hostname of yours shows), captures with grim, and
# switches back. Run it only when you are away from the seat: it moves focus and the
# pointer. The idle-guard scene needs input that agentdotool did not cause: set
# DEMO_HUMAN to a command that moves the pointer through another input device, or move
# the mouse yourself when the caption says so.
#   DEMO_WS=7 DEMO_REGION="34,6 1880x1068" DEMO_HUMAN='…' demo/record-wayland.sh
set -u
cd "$(dirname "$0")" || exit 1
WS=${DEMO_WS:-7}; REGION=${DEMO_REGION:-"34,6 1880x1068"}
S=$(mktemp -d); mkdir -p "$S/frames" "$S/home" out
export PATH="$PWD/..:$PATH" DEMO_DONE=$S/done DEMO_ENV=$S/env DEMO_HUMAN=${DEMO_HUMAN:-} GDK_BACKEND=wayland
unset AGENTDOTOOL_X11 GDK_SCALE
ws() { hyprctl activeworkspace -j | python3 -c 'import json,sys;print(json.load(sys.stdin)["id"])'; }
goto() { hyprctl dispatch "hl.dsp.focus({ workspace = \"$1\" })" >/dev/null; sleep 0.4
         [ "$(ws)" = "$1" ] || { hyprctl dispatch workspace "$1" >/dev/null; sleep 0.4; }; }
ORIG=$(ws); goto "$WS"; [ "$(ws)" = "$WS" ] || { echo "could not switch to workspace $WS"; exit 1; }
PIDS=()
./console.py wayland.txt 0 0 900 1000 >/dev/null 2>&1 & PIDS+=($!); sleep 0.8
./notes.py "plan.md — Notes" 0 0 600 400 >/dev/null 2>&1 & NOTES=$!; PIDS+=("$NOTES"); sleep 0.8
env -i HOME="$S/home" XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" WAYLAND_DISPLAY="$WAYLAND_DISPLAY" PATH=/usr/bin:/bin \
  TERM=xterm-256color LANG=C.UTF-8 PS1='demo$ ' foot --title shell bash --noprofile --norc -i >/dev/null 2>&1 & SHELLPID=$!; PIDS+=("$SHELLPID")
printf 'NOTES=%s\nSHELLPID=%s\n' "$NOTES" "$SHELLPID" > "$S/env"
CAPS=()
for w in 0 1 2; do   # three workers: one grim call takes ~200 ms on a 4K output
  ( sleep "0.0$((w*7))"; while [ ! -e "$S/done" ]; do t=$(date +%s.%N); grim -g "$REGION" -s 1 -t ppm "$S/frames/${t}_$w.ppm" 2>/dev/null; done ) & CAPS+=($!)
done
for _ in $(seq 900); do [ -e "$S/done" ] && break; sleep 0.1; done
sleep 0.6; wait "${CAPS[@]}" 2>/dev/null
for p in "${PIDS[@]}"; do kill "$p" 2>/dev/null; done
agentdotool stop >/dev/null 2>&1; goto "$ORIG"
# frames carry their capture time, so the video plays at real speed
ls "$S/frames" | sort -n | python3 -c '
import sys
fs=[l.strip() for l in sys.stdin]; ts=[float(f.split("_")[0]) for f in fs]
kept=[(f,t) for f,t in zip(fs,ts) if t>=ts[0]+1.6]
for (f,t),(_,n) in zip(kept, kept[1:]+[(None,kept[-1][1]+1.5)]): print(f"file \x27{f}\x27\nduration {n-t:.4f}")
print(f"file \x27{kept[-1][0]}\x27")' > "$S/frames/concat.txt"
ffmpeg -loglevel error -y -f concat -safe 0 -i "$S/frames/concat.txt" -vf "fps=30,scale=1280:-2:flags=lanczos" -c:v libx264 -preset slow -crf 20 -pix_fmt yuv420p out/wayland.mp4
ffmpeg -loglevel error -y -i out/wayland.mp4 -vf "fps=15,scale=960:-1:flags=lanczos,split[a][b];[a]palettegen=stats_mode=diff[p];[b][p]paletteuse=dither=bayer:bayer_scale=4" out/wayland.gif
rm -rf "$S"; ls -la out/wayland.*
echo "Look at every frame before publishing: notifications can appear in the capture region."
