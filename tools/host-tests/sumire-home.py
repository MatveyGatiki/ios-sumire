#!/usr/bin/env python3
"""Проверка SumireHome на macOS. Входные пакеты только читаются.
Запуск в отдельном каталоге сборки с Home.inc и sumire-home-test.m.
"""
import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import plistlib
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent


def check(condition, reason):
    if not condition:
        raise ValueError(reason)


@contextmanager
def read_volume(path, folder):
    path = Path(os.path.abspath(path))
    check(path.resolve() == path and path.name == 'applications.dmg' and path.is_file()
          and path.stat().st_size == 6 * 1024**3, 'expected offline stock system image')
    check(str(path).encode() not in subprocess.check_output(['hdiutil', 'info']), 'attached')
    meta = json.loads(path.with_name('verified.json').read_bytes())
    check(meta['build'] == '16H81' and 'com.apple.calculator' in meta['packages'], 'wrong set')
    point = Path(tempfile.mkdtemp(dir=folder, prefix='system.'))
    subprocess.run(['hdiutil', 'attach', '-imagekey', 'diskimage-class=CRawDiskImage',
                    '-readonly', '-owners', 'on', '-nobrowse', '-noautoopen',
                    '-mountpoint', str(point), str(path)], check=True, stdout=subprocess.DEVNULL)
    try:
        check(point.is_mount() and os.statvfs(point).f_flag & os.ST_RDONLY, 'not mounted read only')
        yield point, meta
    finally:
        subprocess.run(['hdiutil', 'detach', str(point)], check=True, stdout=subprocess.DEVNULL)
        point.rmdir()


def host_copy(source):
    for key in ('/System/Library/AppPlaceholders/', '/Applications/'):
        old = '"' + key + '%@.app",name'
        check(source.count(old) == 1, 'unexpected stock path')
        source = source.replace(old, '"%@' + key + '%@.app",testVolume,name')
    for name in ('Proxy', 'Workspace'):
        source = source.replace('"LSApplication' + name + '"', '"SumireTest' + name + '"')
    for token in ('LSApplicationWorkspace', 'LSApplicationProxy', '"/Applications/', '"/System/'):
        check(token not in source, 'unexpected host access')
    return source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('images', type=Path, nargs='+')
    parser.add_argument('--home', type=Path, default=HERE/'Home.inc')
    args = parser.parse_args()
    check(__debug__ and os.getuid() != 0, 'ordinary user, checks enabled')
    source = args.home.read_text()
    names = re.search(r'names=\[@"(Music .*? Fitness)" componentsSeparated', source)[1]
    check(len(set(names.split())) == 24, 'stock set')
    with tempfile.TemporaryDirectory(dir=HERE, prefix='home-test.') as work:
        folder = Path(work)
        for file, body in [('home-host.inc', host_copy(source)),
                           ('test.m', (HERE/'sumire-home-test.m').read_text())]:
            check("RebuildApplicationDatabases" not in body and "registerApplication:" not in body,
                  "inventory must be read only")
            body = body.replace('openApplicationWithBundleID', 'testOpen')
            (folder/file).write_text(body)
        test = str(folder/'test')
        subprocess.run(['clang', '-fobjc-arc', '-Wall', '-Werror', '-Wno-unused-function',
                        '-framework', 'Foundation', '-framework', 'CoreGraphics',
                        str(folder/'test.m'), '-o', test], check=True)
        for image in args.images:
            with read_volume(image, folder) as (root, meta):
                apps = root/'Applications'
                stubs = root/'System/Library/AppPlaceholders'
                check({p.stem for p in stubs.glob('*.app')} == set(names.split()), 'bad placeholders')
                def identifier(p):
                    return plistlib.loads((p/'Info.plist').read_bytes())['CFBundleIdentifier']
                check(identifier(apps/'Camera.app') == 'com.apple.camera', 'camera')
                installed = set()
                for name in names.split():
                    p = apps/(name+'.app')
                    if p.is_dir():
                        key = identifier(p)
                        check(key == identifier(stubs/p.name), 'bundle ID mismatch')
                        installed.add(key)
                check(sorted(installed) == meta['packages'], 'unexpected package set')
                for late in ('0', '1'):
                    subprocess.run([test, str(root), names, str(len(installed)), late],
                                   cwd=folder, check=True)


if __name__ == '__main__':
    main()
