#!/bin/bash
# What the Steam library entry starts: the program, with its output kept in last-run.log next to it.
here="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
log="$here/last-run.log"
: > "$log"

# SteamVR hides its dashboard by itself only for apps it starts through its own launcher. An app started by
# Steam as a plain program comes up behind the dashboard's "Resume Game" page. So, once the app's VR session
# is on screen, ask SteamVR to hide the dashboard, which is what it does for its own launches.
vrcmd=/opt/steamvr/bin/linuxarm64/vrcmd
if [ -x "$vrcmd" ]; then
  (
    for _ in $(seq 1 150); do
      grep -q '^session: visible' "$log" 2>/dev/null && break
      sleep 0.1
    done
    cd "$(dirname "$vrcmd")" && LD_LIBRARY_PATH=. ./vrcmd --hidedashboard >/dev/null 2>&1
  ) &
fi

exec "$here/vr-pixel-refresher" "$@" >>"$log" 2>&1
