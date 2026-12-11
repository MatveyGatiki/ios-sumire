#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
workspace="$PWD"
source_dir="$workspace/sumire-ios-source/private/var"
output="$workspace/sumire-ios-var.dmg"
test -d "$source_dir/staged_system_apps"
test ! -e "$output"
sudo -v

scratch="$(mktemp -d "$workspace/.sumire-var.XXXXXX")"
image="$scratch/var.dmg"
mountpoint="$scratch/mount"
device=
cleanup() {
    if [[ -n "$device" ]]; then
        hdiutil detach "$device" || return
    fi
    rmdir "$mountpoint"
}
trap cleanup EXIT
mkdir "$mountpoint"
hdiutil create -size 512m -layout NONE -fs HFSX -volname SumireVar "$image"
device="$(hdiutil attach -owners on -nobrowse -mountpoint "$mountpoint" "$image" | awk 'NR == 1 {print $1}')"
[[ "$device" =~ ^/dev/disk[0-9]+$ ]]
rsync_options=(-aHE --numeric-ids)
sudo rsync "${rsync_options[@]}" "$source_dir/" "$mountpoint/"
sudo rsync "${rsync_options[@]}" -ni "$source_dir/" "$mountpoint/" > "$scratch/rsync-check"
# Apple's rsync also itemizes unchanged entries with a blank change field.
awk 'substr($0, 1, 10) !~ /^\.[fdL]        $/ { print; bad=1 } END { exit bad }' "$scratch/rsync-check"
test -d "$mountpoint/staged_system_apps" -a -d "$mountpoint/mobile"
for relative_path in mobile mobile/Library mobile/Library/Caches; do
    directory="$mountpoint/$relative_path"
    if [[ ! -d "$directory" || "$(sudo /usr/bin/stat -f '%u:%g' "$directory")" != 501:501 ]]; then
        printf 'Invalid owner or missing directory in /var image: %s (expected 501:501)\n' "$relative_path" >&2
        exit 1
    fi
done
if [[ "$(sudo /usr/bin/stat -f '%Lp' "$mountpoint/mobile/Library/Caches")" != 700 ]]; then
    printf 'Invalid mode in /var image: mobile/Library/Caches (expected 0700)\n' >&2
    exit 1
fi
diskutil enableJournal "$mountpoint"
sync
diskutil unmount "$mountpoint"
sudo /sbin/fsck_hfs -fn "/dev/r${device#/dev/}"
hdiutil detach "$device"
device=
/usr/bin/ruby -e '
  File.open(ARGV.fetch(0), "rb") do |f|
    abort "Image is truncated" unless f.size >= 512 * 1024 * 1024
    f.seek(1024)
    header = f.read(512)
    abort "Wrong HFS signature" unless %w[H+ HX].include?(header[0, 2])
    abort "Wrong HFS geometry" unless header[40, 8].unpack("N2").inject(:*) == 512 * 1024 * 1024
  end
' "$image"
/usr/bin/ruby -e 'File.truncate(ARGV.fetch(0), 512 * 1024 * 1024)' "$image"
mv -n "$image" "$output"
test ! -e "$image"
shasum -a 256 "$output"
