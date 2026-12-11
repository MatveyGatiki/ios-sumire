#!/bin/bash
set -euo pipefail
cd /Users/matthew/xnu-work
output="$PWD/sumire-var-op2-wallpaper-only.dmg"
test ! -e "$output"
scratch=$(mktemp -d "$PWD/.sumire-ui.XXXXXX")
mkdir "$scratch/system" "$scratch/var" "$scratch/seed"
var_device=
cleanup() {
    if [[ -n "$var_device" ]]; then hdiutil detach "$var_device"; fi
}
trap cleanup EXIT
unzip -q sumire-op2-wallpaper-seed.zip -d "$scratch/seed"
gzip -dc sumire-var-before-op2-ui.bin.gz > "$scratch/var.dmg"
echo "32d4904c3d5853effac9ea78e5fe7e7138dc7ae393da2aa300722d1b3501e578  $scratch/var.dmg" | shasum -a 256 -c
var_device=$(hdiutil attach -readwrite -owners on -nobrowse -mountpoint "$scratch/var" "$scratch/var.dmg" | awk 'NR == 1 {print $1}')
/Library/Developer/CommandLineTools/usr/bin/python3 - "$scratch/var" "$scratch/seed" <<'PY'
import pathlib
import plistlib
import shutil
import os
import sys

target, seed = map(pathlib.Path, sys.argv[1:])
assets = target / "mobile/Library/SpringBoard"
assert assets.is_dir()
assert len(list(seed.iterdir())) == 12
for origin in sorted(seed.iterdir()):
    dest = assets / origin.name
    shutil.copyfile(origin, dest)
    os.chown(dest, 501, 501)
    os.chmod(dest, 0o644)
    assert dest.read_bytes() == origin.read_bytes()

store = target / "containers/Data/System/EC292F09-491C-471D-9B05-F9A921E9598E/Library/Caches/com.apple.LaunchServices-231-v2.csstore"
assert store.stat().st_size == 1500352
print("Verified existing LaunchServices store")
print("Verified 12 wallpaper files")
PY
sync
diskutil unmount "$var_device"
/sbin/fsck_hfs -fn "/dev/r$(basename "$var_device")"
hdiutil detach "$var_device"
var_device=
mv -n "$scratch/var.dmg" "$output"
test ! -e "$scratch/var.dmg"
shasum -a 256 "$output"
