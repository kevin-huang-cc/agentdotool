# Demo recordings

`record.sh tour|race` rebuilds `docs/demo-tour.gif` and `docs/demo-race.gif` (and MP4s in
`demo/out/`). Everything runs on a private Xvfb (`:93`, `DEMO_DPY` to change it) with
openbox, real GTK windows (`notes.py`) and Chromium on a local page (`chat.html`), using a
throwaway profile. Nothing touches the desktop you are using.

`console.py` is the "agent" pane: it shows each command from `tour.txt` / `race.txt`, runs
it for real and prints agentdotool's real reply. Needs: Xvfb, xdpyinfo, openbox,
python-gobject (GTK 3), chromium, zenity, xdotool (for the race), ffmpeg.

After recording, copy `out/*.gif` to `docs/demo-*.gif`.

## Wayland

`record-wayland.sh` makes `docs/demo-wayland.gif` on a **live** Hyprland session (there
is no headless Hyprland), so run it only while you are away from the seat. It uses an
empty workspace and a terminal with an empty environment, and captures with `grim`.

In the published clip the "person grabbing the mouse" is simulated: a second virtual
input device moved the pointer (`DEMO_HUMAN`). To agentdotool that is exactly what a
real mouse is, input it did not cause, so the refusal on screen is the real code path.
