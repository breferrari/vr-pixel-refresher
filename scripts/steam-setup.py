#!/usr/bin/env python3
"""Add VR Pixel Refresher to the Steam library (or remove it), without restarting Steam.

  steam-setup.py add <install folder>
  steam-setup.py remove

Uses Steam's local interface (see steamcef.py). Steam has to be running, which it always is on a Steam Frame.
Running "add" again updates the existing entry instead of adding a second one.
"""
import json, os, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import steamcef

NAME = "VR Pixel Refresher"
SHORTCUT_TYPE = 1073741824   # app_type of non-Steam shortcuts in Steam's app list


def find():
    """App ids of the library entries with our name."""
    js = ("(appStore.allApps || []).filter(a => a.app_type === %d && a.display_name === %s).map(a => a.appid)"
          % (SHORTCUT_TYPE, json.dumps(NAME)))
    return steamcef.steam_eval(js) or []


def add(folder):
    folder = os.path.abspath(folder)
    exe = os.path.join(folder, "launch.sh")
    if not os.path.exists(exe):
        sys.exit(f"{exe} is missing")
    existing = find()
    if existing:
        appid = existing[0]
        steamcef._call("SetShortcutExe", appid, exe)
        steamcef._call("SetShortcutStartDir", appid, folder)
        print(f"updated the Steam library entry ({appid})")
    else:
        appid = steamcef.add_shortcut(NAME, exe)
        print(f"added to the Steam library ({appid})")
    # Without this Steam treats the entry as a flat gamepad app: it opens its own pause menu over the app at start.
    steamcef._call("SetShortcutIsVR", appid, True)
    art = os.path.join(folder, "art")
    steamcef.set_icon(appid, os.path.join(art, "icon.png"))
    for kind in ("cover", "wide", "hero", "logo"):
        steamcef.set_artwork(appid, os.path.join(art, kind + ".png"), kind)


def remove():
    ids = find()
    for appid in ids:
        steamcef.remove_shortcut(appid)
    print(f"removed {len(ids)} Steam library entr{'y' if len(ids) == 1 else 'ies'}")


if __name__ == "__main__":
    try:
        if len(sys.argv) == 3 and sys.argv[1] == "add":
            add(sys.argv[2])
        elif len(sys.argv) == 2 and sys.argv[1] == "remove":
            remove()
        else:
            sys.exit(__doc__)
    except steamcef.SteamUnavailable as e:
        sys.exit(f"Could not reach Steam: {e}")
