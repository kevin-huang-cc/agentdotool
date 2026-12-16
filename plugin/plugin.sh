#!/usr/bin/env bash
# agentdotool-ime-bypass: a Hyprland plugin so agentdotool's keys skip the input-method grab. See README.md.
#
#   plugin.sh check            is it loaded into the running Hyprland? (exit 0 yes, 1 no)
#   plugin.sh build            compile against the installed headers; prints the .so path
#   plugin.sh load             build if needed, then load into the RUNNING compositor
#   plugin.sh unload           take it out again; agentdotool falls back to reporting lost pastes
#   plugin.sh autoload         what the login service runs: load unless a crash says not to
#   plugin.sh enable-autoload | disable-autoload   the login service, and its safety stop
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
NAME=agentdotool-ime-bypass
STORE=${XDG_DATA_HOME:-$HOME/.local/share}/$NAME
UNIT=$NAME.service
UNIT_FILE=${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user/$UNIT
DISABLED=$STORE/autoload-disabled        # written by the crash guard, or by disable-autoload
# hyprland.pc has no includedir variable: take the header directory from its -I flags.
HEADERS=$(pkg-config --cflags-only-I hyprland 2>/dev/null | tr ' ' '\n' | sed -n 's|^-I\(.*/hyprland\)/*$|\1|p' | head -1)
HEADERS=${HEADERS:-/usr/include/hyprland}

running_commit() { hyprctl version -j | sed -n 's/.*"commit": *"\([0-9a-f]*\)".*/\1/p' | head -1; }
header_commit()  { sed -n 's/^#define GIT_COMMIT_HASH *"\(.*\)"/\1/p' "$HEADERS/src/version.h"; }
is_loaded()      { hyprctl plugin list 2>/dev/null | grep -q "$NAME"; }
notify()         { notify-send -a agentdotool "$NAME" "$1" 2>/dev/null || true; echo "$1"; }

# Keep the newest three copies; never the one that is loaded.
prune() {
  local keep; keep=$(cat "$STORE/loaded" 2>/dev/null || true)
  ls -1t "$STORE"/$NAME-*.so 2>/dev/null | tail -n +4 | while read -r f; do [ "$f" = "$keep" ] || rm -f "$f"; done
}

# Did Hyprland crash since the plugin was last loaded? A crash report or a core dump newer
# than the last load counts — even one that had nothing to do with the plugin: stopping is
# the safe answer to a crash nobody has explained, and `enable-autoload` is one command.
crashed_since_last_load() {
  [ -f "$STORE/last-load" ] || return 1
  local since f; since=$(cat "$STORE/last-load")
  for f in "${XDG_CACHE_HOME:-$HOME/.cache}"/hyprland/hyprlandCrashReport*.txt; do
    [ -f "$f" ] && [ "$(stat -c %Y "$f")" -gt "$since" ] && { echo "crash report $(basename "$f")"; return 0; }
  done
  if command -v coredumpctl >/dev/null && coredumpctl list --no-legend --since "@$since" "$(command -v Hyprland)" 2>/dev/null | grep -q .; then
    echo "a Hyprland core dump"; return 0
  fi
  return 1
}

build() {
  local run hdr; run=$(running_commit); hdr=$(header_commit)
  if [ "$run" != "$hdr" ]; then
    echo "The installed Hyprland headers ($hdr) are not the running Hyprland ($run): it was"
    echo "updated and you have not logged in again since. Log out and in, then: $0 load" >&2
    exit 2
  fi
  make -s -C "$HERE" >/dev/null
  mkdir -p "$STORE"
  # Load a COPY: rewriting a .so that is mapped into the compositor can crash it.
  local out; out="$STORE/$NAME-${run:0:12}-$(date +%s).so"
  cp "$HERE/$NAME.so" "$out"; echo "$out"
}

do_load() {
  local run so; run=$(running_commit)
  # Reuse a copy already built for this exact Hyprland; build only after an update.
  so=$(ls -1t "$STORE"/$NAME-"${run:0:12}"-*.so 2>/dev/null | head -1 || true)
  [ -n "$so" ] || so=$(build)
  hyprctl plugin load "$so" >/dev/null
  sleep 0.5
  if is_loaded; then echo "$so" > "$STORE/loaded"; date +%s > "$STORE/last-load"; prune; echo "loaded: $so"; return 0; fi
  return 1
}

case "${1:-check}" in
  check)
    if is_loaded; then echo "loaded into Hyprland $(running_commit | cut -c1-12)"; exit 0; fi
    echo "NOT loaded — run $0 load"; exit 1 ;;
  build) build ;;
  load)
    if is_loaded; then echo "already loaded"; exit 0; fi
    do_load || { echo "Hyprland did not load it — see the notification on screen"; exit 3; } ;;
  autoload)
    mkdir -p "$STORE"
    if [ -f "$DISABLED" ]; then
      notify "Not loaded at login: $(cat "$DISABLED"). Check, then run: $0 enable-autoload"; exit 0
    fi
    if why=$(crashed_since_last_load); then
      echo "stopped after $why ($(date '+%F %T')), newer than the last plugin load" > "$DISABLED"
      notify "Hyprland crashed since the plugin was last loaded ($why), so it was NOT loaded this login. If the crash was unrelated: $0 enable-autoload"
      exit 0
    fi
    if is_loaded; then echo "already loaded"; exit 0; fi
    do_load || { notify "Could not load the plugin at login — run $0 load to see why"; exit 0; } ;;
  enable-autoload)
    mkdir -p "$STORE" "$(dirname "$UNIT_FILE")"; rm -f "$DISABLED"
    cat > "$UNIT_FILE" <<UNIT
# Written by $HERE/plugin.sh enable-autoload. Loads the agentdotool-ime-bypass Hyprland plugin at
# login; plugin.sh autoload refuses after a Hyprland crash, so it cannot crash-loop.
[Unit]
Description=Load the agentdotool-ime-bypass Hyprland plugin (agentdotool keys skip the input-method grab)
After=graphical-session.target
PartOf=graphical-session.target
ConditionEnvironment=HYPRLAND_INSTANCE_SIGNATURE

[Service]
Type=oneshot
ExecStart=$HERE/plugin.sh autoload
TimeoutStartSec=180

[Install]
WantedBy=graphical-session.target
UNIT
    systemctl --user daemon-reload && systemctl --user enable "$UNIT" >/dev/null 2>&1
    echo "will load at every login ($(systemctl --user is-enabled "$UNIT"))" ;;
  disable-autoload)
    systemctl --user disable "$UNIT" >/dev/null 2>&1 || true
    echo "not loaded at login any more (still loaded now: $(is_loaded && echo yes || echo no))" ;;
  unload)
    so=$(cat "$STORE/loaded" 2>/dev/null || true)
    [ -n "$so" ] || { echo "no record of a loaded copy; hyprctl plugin list shows what is loaded"; exit 1; }
    hyprctl plugin unload "$so"; rm -f "$STORE/loaded"; echo "unloaded" ;;
  *) sed -n '2,9p' "$0"; exit 1 ;;
esac
