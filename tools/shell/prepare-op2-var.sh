#!/bin/bash
# Run in the macOS VM with the OP2 source and Sumire var image in ~/xnu-work.
set -euo pipefail
cd ~/xnu-work
output="$PWD/sumire-var-op2-profile.dmg"
test ! -e "$output"
sudo -v
scratch=$(mktemp -d "$PWD/.sumire-op2-var.XXXXXX")
mkdir "$scratch/mount" "$scratch/root" "$scratch/root/private"
cp -p sumire-var-migrate-ready.dmg "$scratch/var.dmg"
mountpoint="$scratch/mount"
device=$(hdiutil attach -readwrite -owners on -nobrowse -mountpoint "$mountpoint" "$scratch/var.dmg" | awk 'NR == 1 {print $1}')
trap 'hdiutil detach "$device"' EXIT
ln -s "$mountpoint" "$scratch/root/private/var"

sudo /Library/Developer/CommandLineTools/usr/bin/python3 - "$scratch/root" "$mountpoint" <<'PY'
import pathlib
import plistlib
import runpy
import sqlite3
import sys

root, mountpoint = sys.argv[1:]
var = pathlib.Path(mountpoint)
state = var / 'mobile/Library/FrontBoard/applicationState.db'
assert (var / 'staged_system_apps').is_dir()
assert not state.exists()
op2 = runpy.run_path('ios-base/tools/mkop2root.py')
for step in ('tweak_directories', 'tweak_launchd', 'tweak_staged_apps', 'tweak_frontboard'):
    op2[step](root)

assert not list((var / 'staged_system_apps').iterdir())
disabled = var / 'db/com.apple.xpc.launchd/disabled.plist'
assert plistlib.loads(disabled.read_bytes())['com.apple.fairplayd.H2'] is True
assert disabled.stat().st_uid == 0
assert state.stat().st_uid == 501
with sqlite3.connect(f'{state.as_uri()}?mode=ro', uri=True) as db:
    assert db.execute('pragma quick_check').fetchone() == ('ok',)
    assert db.execute('select version from schema').fetchone() == (1,)
PY

sync
hdiutil detach "$device"
trap - EXIT
mv -n "$scratch/var.dmg" "$output"
test ! -e "$scratch/var.dmg"
shasum -a 256 "$output"
