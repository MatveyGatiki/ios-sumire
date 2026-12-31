#!/bin/bash
# Офлайн-проверка пакета для staged_system_apps. Только чтение исходного DMG.
# Архив остаётся на сборочной машине вне репозитория. Установки на телефон нет.
set -euo pipefail
umask 077
cd "$HOME/xnu-work"
py=/Library/Developer/CommandLineTools/usr/bin/python3
stock="$PWD/038-87140-050.dmg"
test -f "$stock" && test ! -L "$stock"
dir=$(mktemp -d "$PWD/sumire-app-check.XXXXXX")
src="$dir/stock"
mkdir "$src"
hdiutil attach -nobrowse -readonly -owners on -mountpoint "$src" "$stock" >/dev/null
trap 'hdiutil detach "$src" >/dev/null && rmdir "$src"' EXIT
app="$src/private/var/staged_system_apps/Calculator.app"
# USTAR не хранит расширенные атрибуты, при их обнаружении нужен другой формат.
attrs=$(/usr/bin/xattr -r "$app")
test -z "$attrs"
"$py" -I - "$src" "$dir" <<'PY'
import hashlib, os, plistlib, stat, sys, tarfile
from pathlib import Path

def require(value, message):
    if not value:
        raise ValueError(message)

root, out = map(Path, sys.argv[1:])
require(os.path.ismount(root) and os.statvfs(root).f_flag & os.ST_RDONLY, 'readonly stock')
require(out.resolve() == out and out == root.parent, 'private staging directory')
version = root / 'System/Library/CoreServices/SystemVersion.plist'
require(plistlib.loads(version.read_bytes())['ProductBuildVersion'] == '16H81', 'build')
base = root / 'private/var'
app = base / 'staged_system_apps/Calculator.app'
require(app.resolve() == app and app.is_dir(), 'source app')
expected = {}
paths = [app, *sorted(app.rglob('*'))]
for path in paths:
    name = path.relative_to(base).as_posix()
    st = path.lstat()
    directory = stat.S_ISDIR(st.st_mode)
    require(st.st_dev == root.stat().st_dev and (directory or
            stat.S_ISREG(st.st_mode) and st.st_nlink == 1), 'unexpected entry')
    mode = 0o755 if directory or path == app / 'Calculator' else 0o644
    require((st.st_uid, st.st_gid, stat.S_IMODE(st.st_mode)) == (501, 501, mode), 'metadata')
    digest = None if directory else hashlib.sha256(path.read_bytes()).hexdigest()
    expected[name] = (directory, 501, 501, mode, int(st.st_mtime),
                      0 if directory else st.st_size, digest)
info = plistlib.loads((app / 'Info.plist').read_bytes())
require((info['CFBundleIdentifier'], info['CFBundleExecutable']) ==
        ('com.apple.calculator', 'Calculator'), 'wrong app')
require(expected['staged_system_apps/Calculator.app/Calculator'][-1] ==
        '881e340e519215cade7dc5dd2b8afa469bfc204c98d5f7c18c9b563ca9b79892', 'executable')
require(len(expected) == 134 and sum(row[0] for row in expected.values()) == 41
        and sum(row[5] for row in expected.values()) == 1138390, 'layout')
tmp = out / 'Calculator.tar.partial'
dest = out / 'Calculator.tar'
with tarfile.open(tmp, 'x:', format=tarfile.USTAR_FORMAT) as archive:
    for path in paths:
        name = path.relative_to(base).as_posix()
        member = archive.gettarinfo(str(path), arcname=name)
        member.uname = member.gname = ''
        member.mtime = expected[name][4]
        if member.isdir():
            archive.addfile(member)
        else:
            with path.open('rb') as f:
                archive.addfile(member, f)
seen = set()
with tarfile.open(tmp, 'r:') as archive:
    for item in archive:
        require(item.name in expected and item.name not in seen, 'unknown or duplicate path')
        require(item.type in (tarfile.REGTYPE, tarfile.DIRTYPE) and
                not item.linkname and not item.uname and not item.gname, 'member type')
        digest = None
        if item.isfile():
            with archive.extractfile(item) as f:
                digest = hashlib.sha256(f.read()).hexdigest()
        require(expected[item.name] == (item.isdir(), item.uid, item.gid, item.mode,
                item.mtime, item.size, digest), 'archive mismatch')
        seen.add(item.name)
require(seen == set(expected), 'missing entry')
tmp.rename(dest)
print('Verified 93 files, 41 directories, 1138390 content bytes, uid/gid 501:501')
print(dest, dest.stat().st_size, hashlib.sha256(dest.read_bytes()).hexdigest())
PY
