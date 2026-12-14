#!/usr/bin/env bash
# Records the README demos on a private Xvfb: real GTK and Chromium windows, driven by
# agentdotool, captured with ffmpeg. Never touches the desktop you are using.
#   demo/record.sh tour|race      → demo/out/<name>.mp4 and .gif
set -euo pipefail
cd "$(dirname "$0")"
NAME=${1:?tour or race}
DPY=${DEMO_DPY:-:93}; W=1280; H=720
OUT=out; mkdir -p "$OUT"; TMP=$(mktemp -d)
# Everything below talks to $DPY only: no Wayland, no input method from the host.
unset WAYLAND_DISPLAY HYPRLAND_INSTANCE_SIGNATURE GTK_IM_MODULE QT_IM_MODULE XMODIFIERS GDK_DPI_SCALE QT_SCALE_FACTOR
export GDK_SCALE=1   # the host's HiDPI scale would double every window on the 1280x720 Xvfb
export TIMEFORMAT="took %3Rs" DISPLAY=$DPY GDK_BACKEND=x11 AGENTDOTOOL_X11=$DPY DEMO_DONE=$TMP/done PATH="$PWD/..:$PATH"
PIDS=()
cleanup() { agentdotool stop >/dev/null 2>&1 || true; for p in "${PIDS[@]}"; do kill "$p" 2>/dev/null || true; done; sleep 0.5; rm -rf "$TMP"; }
trap cleanup EXIT
bg() { "$@" >/dev/null 2>&1 & PIDS+=($!); }

bg Xvfb "$DPY" -screen 0 ${W}x${H}x24 -nolisten tcp -noreset
for _ in $(seq 50); do xdpyinfo >/dev/null 2>&1 && break; sleep 0.1; done
bg openbox
sleep 0.5
bg ./desktop.py
sleep 0.5
case $NAME in
  tour)
    bg ./notes.py "plan.md — Notes" 652 34 616 300;  NOTES=${PIDS[-1]}
    bg chromium --user-data-dir="$TMP/chromium" --no-first-run --no-default-browser-check \
       --password-store=basic --disable-gpu --ozone-platform=x11 --force-device-scale-factor=1 --disable-extensions --disable-component-extensions-with-background-pages --disable-features=Translate \
       --window-position=652,372 --window-size=616,340 --app="file://$PWD/chat.html"
    export NOTES ;;
  race)
    bg ./notes.py "typed — xdotool" 12 34 616 380;    LEFT=${PIDS[-1]}
    bg ./notes.py "pasted — agentdotool" 652 34 616 380; RIGHT=${PIDS[-1]}
    export LEFT RIGHT ;;
esac
sleep 4   # let every window map (Chromium is the slow one)
agentdotool move 1279 719 >/dev/null   # park the pointer out of the way

ffmpeg -loglevel error -y -f x11grab -video_size ${W}x${H} -framerate 30 -i "$DPY" \
  -c:v libx264 -preset slow -crf 20 -pix_fmt yuv420p "$TMP/raw.mp4" & FF=$!
case $NAME in
  tour) bg ./console.py tour.txt 12 34 624 674 ;;
  race) bg ./console.py race.txt 12 448 1256 260 ;;
esac
for _ in $(seq 900); do [ -e "$DEMO_DONE" ] && break; sleep 0.1; done
sleep 1; kill -INT "$FF"; wait "$FF" || true
cp "$TMP/raw.mp4" "$OUT/$NAME.mp4"
ffmpeg -loglevel error -y -i "$OUT/$NAME.mp4" -vf "fps=15,scale=960:-1:flags=lanczos,split[a][b];[a]palettegen=stats_mode=diff[p];[b][p]paletteuse=dither=bayer:bayer_scale=4" "$OUT/$NAME.gif"
ls -la "$OUT/$NAME".*
