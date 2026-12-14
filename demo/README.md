# Demo recordings

`record.sh tour|race` rebuilds `docs/demo-tour.gif` and `docs/demo-race.gif` (and MP4s in
`demo/out/`). Everything runs on a private Xvfb (`:93`, `DEMO_DPY` to change it) with
openbox, real GTK windows (`notes.py`) and Chromium on a local page (`chat.html`), using a
throwaway profile. Nothing touches the desktop you are using.

`console.py` is the "agent" pane: it shows each command from `tour.txt` / `race.txt`, runs
it for real and prints agentdotool's real reply. Needs: Xvfb, xdpyinfo, openbox,
python-gobject (GTK 3), chromium, zenity, xdotool (for the race), ffmpeg.

After recording, copy `out/*.gif` to `docs/demo-*.gif`.
