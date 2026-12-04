#!/bin/bash
# What the Steam library entry starts: the program, with its output kept in last-run.log next to it.
here="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
exec "$here/vr-pixel-refresher" "$@" >"$here/last-run.log" 2>&1
