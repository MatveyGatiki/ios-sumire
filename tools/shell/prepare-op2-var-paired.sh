#!/bin/bash
set -euo pipefail
cd ~/xnu-work
output="$PWD/sumire-var-op2-paired.dmg"
test ! -e "$output"
sudo -v
scratch=$(mktemp -d "$PWD/.sumire-paired.XXXXXX")
mkdir "$scratch/system" "$scratch/var"
cp -p sumire-var-op2-profile.dmg "$scratch/var.dmg"
system_device=
var_device=
cleanup() {
    if [[ -n "$var_device" ]]; then hdiutil detach "$var_device"; fi
    if [[ -n "$system_device" ]]; then hdiutil detach "$system_device"; fi
}
trap cleanup EXIT
system_device=$(hdiutil attach -readonly -owners on -nobrowse -mountpoint "$scratch/system" sumire-ios-op2-system.dmg | awk 'NR == 1 {print $1}')
var_device=$(hdiutil attach -readwrite -owners on -nobrowse -mountpoint "$scratch/var" "$scratch/var.dmg" | awk 'NR == 1 {print $1}')
sudo /Library/Developer/CommandLineTools/usr/bin/python3 - "$scratch/system/private/var" "$scratch/var" <<'PY'
import os
import pathlib
import plistlib
import sqlite3
import stat
import subprocess
import sys

source, dest = map(pathlib.Path, sys.argv[1:])
for user in ('mobile', 'root'):
    source_prefs = source / user / 'Library/Preferences'
    dest_prefs = dest / user / 'Library/Preferences'
    assert dest_prefs.is_dir()
    for name in ('migration', 'DataMigration', 'datamigrator'):
        filename = f'com.apple.{name}.plist'
        original, target = source_prefs / filename, dest_prefs / filename
        data = original.read_bytes()
        assert plistlib.loads(data)['LastSystemVersion'] == '16H81'
        subprocess.run(['/usr/bin/rsync', '-aE', '--numeric-ids', original, target], check=True)
        assert target.read_bytes() == data
        expected, actual = original.stat(), target.stat()
        assert (actual.st_uid, actual.st_gid, stat.S_IMODE(actual.st_mode)) == (
            expected.st_uid, expected.st_gid, stat.S_IMODE(expected.st_mode))

for relative in ('containers', 'mobile/Containers'):
    original = source / relative
    assert original.is_dir()
    target = dest / relative
    subprocess.run(['/usr/bin/rsync', '-aHE', '--numeric-ids', '--ignore-existing',
                    str(original) + '/', str(target) + '/'], check=True)
    for path in original.rglob('*'):
        if path.is_dir() and not path.is_symlink():
            assert (target / path.relative_to(original)).is_dir()

assert not any((dest / 'staged_system_apps').iterdir())
jobs = dest / 'db/com.apple.xpc.launchd/disabled.plist'
assert plistlib.loads(jobs.read_bytes())['com.apple.fairplayd.H2'] is True
db = dest / 'mobile/Library/FrontBoard/applicationState.db'
assert db.stat().st_uid == 501
with sqlite3.connect(db.as_uri() + '?mode=ro', uri=True) as connection:
    assert connection.execute('pragma quick_check').fetchone() == ('ok',)
print('Migration, containers, launchd and FrontBoard verified')
print('usersession.kb present:', (dest / 'keybags/usersession.kb').is_file())
PY
sync
diskutil unmount "$var_device"
/sbin/fsck_hfs -fn "/dev/r$(basename "$var_device")"
hdiutil detach "$var_device"
var_device=
hdiutil detach "$system_device"
system_device=
mv -n "$scratch/var.dmg" "$output"
test ! -e "$scratch/var.dmg"
shasum -a 256 "$output"
