#!/bin/bash
set -euo pipefail
cd /Users/matthew/xnu-work
output="$PWD/sumire-var-op2-ui.dmg"
test ! -e "$output"
scratch=$(mktemp -d "$PWD/.sumire-ui.XXXXXX")
mkdir "$scratch/system" "$scratch/var" "$scratch/seed"
system_device=
var_device=
cleanup() {
    if [[ -n "$var_device" ]]; then hdiutil detach "$var_device"; fi
    if [[ -n "$system_device" ]]; then hdiutil detach "$system_device"; fi
}
trap cleanup EXIT
unzip -q sumire-op2-wallpaper-seed.zip -d "$scratch/seed"
cp -p sumire-var-op2-paired.dmg "$scratch/var.dmg"
system_device=$(hdiutil attach -readonly -owners on -nobrowse -mountpoint "$scratch/system" sumire-ios-op2-system.dmg | awk 'NR == 1 {print $1}')
var_device=$(hdiutil attach -readwrite -owners on -nobrowse -mountpoint "$scratch/var" "$scratch/var.dmg" | awk 'NR == 1 {print $1}')
/Library/Developer/CommandLineTools/usr/bin/python3 - "$scratch/system/private/var" "$scratch/var" "$scratch/seed" <<'PY'
import pathlib
import plistlib
import shutil
import os
import sys

source, target, seed = map(pathlib.Path, sys.argv[1:])
assets = target / "mobile/Library/SpringBoard"
assert assets.is_dir()
assert len(list(seed.iterdir())) == 12
for origin in sorted(seed.iterdir()):
    dest = assets / origin.name
    shutil.copyfile(origin, dest)
    os.chown(dest, 501, 501)
    os.chmod(dest, 0o644)
    assert dest.read_bytes() == origin.read_bytes()

for relative in (
    "mobile/Library/Preferences/com.apple.backboardd.plist",
    "mobile/Library/Preferences/com.apple.springboard.plist",
    "mobile/Library/Preferences/com.apple.purplebuddy.plist",
    "root/Library/Preferences/com.apple.backboardd.plist",
    "preferences/com.apple.backboardd.plist",
):
    origin = source / relative
    dest = target / relative
    current = plistlib.loads(dest.read_bytes()) if dest.exists() else {}
    baseline = plistlib.loads(origin.read_bytes())
    current.update(baseline)
    dest.write_bytes(plistlib.dumps(current, fmt=plistlib.FMT_BINARY))
    info = origin.stat()
    os.chown(dest, info.st_uid, info.st_gid)
    os.chmod(dest, info.st_mode & 0o777)
    assert plistlib.loads(dest.read_bytes()) == current
    print(relative, f"{info.st_uid}:{info.st_gid}")
print("Verified 12 wallpaper files")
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
