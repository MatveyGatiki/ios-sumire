#!/bin/bash
set -euo pipefail
cd ~/xnu-work
output="$PWD/sumire-ios-op2-system.dmg"
test ! -e "$output"
sudo -v
scratch=$(mktemp -d "$PWD/.sumire-op2-system.XXXXXX")
mkdir "$scratch/mount"
cp -p sumire-ios12-staging.dmg "$scratch/system.dmg"
mp="$scratch/mount"
device=$(hdiutil attach -readwrite -owners on -nobrowse -mountpoint "$mp" "$scratch/system.dmg" | awk 'NR == 1 {print $1}')
trap 'hdiutil detach "$device"' EXIT
sudo /Library/Developer/CommandLineTools/usr/bin/python3 - "$mp" <<'PY'
import pathlib
import plistlib
import runpy
import sqlite3
import sys

root = pathlib.Path(sys.argv[1])
with (root / 'System/Library/CoreServices/SystemVersion.plist').open('rb') as f:
    assert plistlib.load(f)['ProductBuildVersion'] == '16H81'

# Preserve the Xperia mount configuration and existing activation data.
apply = runpy.run_path('ios-base/tools/mkop2root.py')['apply_tweaks']
apply.__globals__['tweak_fstab'] = lambda _: None
apply.__globals__['tweak_activation'] = lambda _: None
apply(str(root))

var = root / 'private/var'
for relative in ('mobile/Library/Preferences', 'root/Library/Preferences'):
    path = var / relative / 'com.apple.migration.plist'
    with path.open('rb') as f:
        assert plistlib.load(f)['LastSystemVersion'] == '16H81'
assert not any((var / 'staged_system_apps').iterdir())
assert (var / 'containers').is_dir()
frontboard = var / 'mobile/Library/FrontBoard/applicationState.db'
assert frontboard.stat().st_uid == 501
with sqlite3.connect(frontboard.as_uri() + '?mode=ro', uri=True) as db:
    assert db.execute('pragma quick_check').fetchone() == ('ok',)
print('Verified migration, containers and FrontBoard')
print('Keybags present:', (var / 'keybags').is_dir())
print('usersession.kb present:', (var / 'keybags/usersession.kb').is_file())
PY
sync
diskutil unmount "$device"
/sbin/fsck_hfs -fn "/dev/r$(basename "$device")"
hdiutil detach "$device"
trap - EXIT
mv -n "$scratch/system.dmg" "$output"
test ! -e "$scratch/system.dmg"
shasum -a 256 "$output"
