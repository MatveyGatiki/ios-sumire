#!/usr/bin/env python3
"""Автономная сборка системного тома с комплектом 16H81, только на macOS-ВМ."""
from pathlib import Path
import hashlib, json, os, plistlib, shutil, stat, struct, subprocess, tempfile, argparse
from contextlib import contextmanager

HERE = Path(__file__).resolve().parent
WORK = HERE.parent
BASE = WORK / 'sumire-bbmetal-v27-quiet.dmg'
ORIGINAL = WORK / '038-87140-050.dmg'
BASE_SHA = 'ef5b506c188524c779d24e527bcc390a5069db7853df12edaf0e5cf9fbd5741d'
ALL_APPS = ('AppleTV Books Bridge Calculator Compass Contacts FaceTime Files FindMyFriends Fitness '
        'Home Maps MobileCal MobileMail MobileNotes MobileStore Music News Podcasts Reminders '
        'Stocks Tips VoiceMemos Weather').split()
APPS = ALL_APPS
MARKER = 'System/Library/CoreServices/SystemVersion.plist'


def require(ok, label):
    if not ok:
        raise ValueError(label)


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for block in iter(lambda: f.read(1024*1024), b''):
            h.update(block)
    return h.hexdigest()


def info(path):
    return plistlib.loads(path.read_bytes())


def run(*args):
    subprocess.run(list(map(str, args)), check=True, stdout=subprocess.DEVNULL)


def offline(p):
    require(p.is_file() and not p.is_symlink() and p.resolve() == p, 'image type')
    require(str(p).encode() not in subprocess.check_output(['hdiutil', 'info']), 'attached')


def check_clone(p):
    offline(p)
    require(p.parent.parent == HERE and p.parent.name.startswith('stock-') and
            p.name == 'applications.dmg' and p.stat().st_nlink == 1 and
            p.stat().st_size == 6*1024**3 and not p.samefile(BASE) and
            not p.samefile(ORIGINAL), 'dedicated clone required')


@contextmanager
def mount(img, writable=False):
    if writable:
        check_clone(img)
    else:
        offline(img)
    # При неудаче отключения временная точка остаётся на месте.
    root = Path(tempfile.mkdtemp(dir=HERE, prefix='mnt.'))
    raw = [] if img == ORIGINAL else ['-imagekey', 'diskimage-class=CRawDiskImage']
    run('hdiutil', 'attach', *raw, '-readwrite' if writable else '-readonly',
        '-owners', 'off' if writable else 'on', '-nobrowse', '-noautoopen', '-mountpoint', root, img)
    try:
        require(root.is_mount() and bool(os.statvfs(root).f_flag & os.ST_RDONLY) != writable,
                'wrong access mode')
        require(info(root/MARKER)['ProductBuildVersion'] == '16H81', 'wrong build')
        yield root
    finally:
        run('hdiutil', 'detach', root)
        root.rmdir()


def inventory(folder, owner=None):
    result, nodes, identifiers = {}, {}, set()
    device = folder.stat().st_dev
    for name in APPS:
        pkg = folder/(name+'.app')
        require(pkg.is_dir() and not pkg.is_symlink(), name)
        manifest = info(pkg/'Info.plist')
        key = manifest['CFBundleIdentifier']
        exe = pkg/manifest['CFBundleExecutable']
        require(key.startswith('com.apple.') and key not in identifiers and
                exe.parent == pkg and exe.is_file() and exe.stat().st_mode & 0o111, 'invalid app')
        identifiers.add(key)
        for path in [pkg, *sorted(pkg.rglob('*'))]:
            st = path.lstat()
            is_dir = stat.S_ISDIR(st.st_mode)
            require(st.st_dev == device and (is_dir or (stat.S_ISREG(st.st_mode) and
                    st.st_nlink == 1)) and st.st_ino not in nodes, 'unexpected entry')
            mode = stat.S_IMODE(st.st_mode)
            require(mode in ((0o755,) if is_dir else (0o644, 0o755)), 'mode')
            if owner is not None:
                require((st.st_uid, st.st_gid) == owner, 'owner')
            key = path.relative_to(folder).as_posix()
            result[key] = [mode, 0 if is_dir else st.st_size, None if is_dir else digest(path)]
            nodes[st.st_ino] = (path.parent.stat().st_ino, path.name, 1 if is_dir else 2,
                               st.st_uid, st.st_gid, st.st_mode)
    if APPS == ALL_APPS:
        require(len(result) == 14893 and sum(v[1] for v in result.values()) == 268514572,
                'unexpected stock set')
    return result, nodes, identifiers


def existing_id(pkg):
    # В v27 у одного системного каталога нет манифеста.
    p = pkg/'Info.plist'
    if pkg.name == 'SLGoogleAuth.app' and pkg.is_dir() and not p.exists():
        return None
    return info(p)['CFBundleIdentifier']


def fill(clone):
    with mount(ORIGINAL) as src:
        apps = src/'private/var/staged_system_apps'
        require({p.name for p in apps.iterdir()} == {n+'.app' for n in ALL_APPS}, 'source list')
        require(not subprocess.check_output(['/usr/bin/xattr', '-r', str(apps)]), 'stock xattrs')
        files, _, ids = inventory(apps, (501, 501))
        print('source', len(ids), len(files), flush=True)
        with mount(clone, True) as root:
            dest = root/'Applications'
            require(dest.resolve() == dest and dest.stat().st_ino == 25, 'Applications')
            previous = {p.name: existing_id(p)
                        for p in dest.glob('*.app')}
            require(len(previous) == 73 and ids.isdisjoint(previous.values()), 'existing app')
            require(shutil.disk_usage(dest).free > 350*1024**2, 'capacity')
            for name in APPS:
                package = name+'.app'
                bundle = apps/package
                target = dest/package
                stub = root/'System/Library/AppPlaceholders'/package
                require(info(stub/'Info.plist')['CFBundleIdentifier'] ==
                        info(bundle/'Info.plist')['CFBundleIdentifier'], 'wrong placeholder')
                require(not target.exists() and not target.is_symlink(), 'destination exists')
                shutil.copytree(bundle, target, copy_function=shutil.copy2)
            print('copied', len(APPS), 'packages', flush=True)
    return files, previous


def set_owners(img, wanted):
    """Используем чтение B-дерева из OnePlus 2 для файла копии на ВМ."""
    import importlib.util
    import unicodedata
    lib = WORK/'ios-base/tools/op2hfs.py'
    spec = importlib.util.spec_from_file_location('op2hfs', lib)
    hfs = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(hfs)
    check_clone(img)
    actions = {}
    with img.open('rb') as raw:
        def read(block, count):
            require(block >= 0 and count > 0 and block+count <= 1572864, 'block range')
            raw.seek(block*4096)
            data = raw.read(4096*count)
            require(len(data) == 4096*count, 'short read')
            return data
        hfs.rdd = read
        hfs.wrd = None
        header = read(0, 1)[1024:1536]
        require(header[:4] == b'HX\x00\x05' and hfs.u32(header, 40) == 4096
                and hfs.u32(header, 44) == 1572864, 'volume')
        extents = hfs.parse_extents(header, 288)
        require(sum(n for pos,n in extents) == hfs.u32(header, 284), 'catalog overflow')
        tree = hfs.BTree(extents[0][0])
        require(tree.node_size in (4096, 8192, 16384), 'catalog nodes')
        bound = hfs.fork_len(header, 272)//tree.node_size
        node, seen = tree.first_leaf, set()
        while node:
            require(node < bound and node not in seen, 'node range')
            seen.add(node)
            data = tree.node(node)
            offsets = hfs.rec_offs(data)
            require(data[8:10] == b'\xff\x01' and offsets[0] == 14 and
                    offsets[-1] <= len(data)-2*len(offsets), 'leaf layout')
            for a, b in zip(offsets, offsets[1:]):
                body = a+2+hfs.u16(data, a)
                require(a+8 <= body <= b-2, 'leaf bounds')
                kind = hfs.u16(data, body)
                if kind not in (1, 2):
                    continue
                require(b-body >= 88, 'catalog record')
                number = hfs.u32(data, body+8)
                if number not in wanted:
                    continue
                parent, name, typ, uid, gid, perm = wanted[number]
                normalize = lambda s: unicodedata.normalize('NFD', s)
                require(number not in actions and parent == hfs.u32(data,a+2) and
                        typ == kind and normalize(name) == normalize(
                        data[a+8:body].decode('utf-16-be').replace('/', ':')), 'identity')
                require(struct.unpack_from('>II2xH', data, body+32) == (uid, gid, perm)
                        and uid == os.getuid() and gid in (os.getgid(), 80), 'new entry metadata')
                off = node*tree.node_size+body+32
                block, index = divmod(off, 4096)
                if index > 4088:
                    require(tree.blk(block+1) == tree.blk(block)+1, 'split owner across noncontiguous blocks')
                actions[number] = (4096*tree.blk(block)+index, struct.pack('>II', uid, gid))
            node = hfs.u32(data, 0)
    require(actions.keys() == wanted.keys() and
            len({pos for pos,_ in actions.values()}) == len(wanted), 'incomplete catalog')
    check_clone(img)
    with img.open('r+b') as f:
        for pos, old in sorted(actions.values()):
            f.seek(pos)
            require(f.read(8) == old, 'changed record')
            f.seek(pos)
            require(f.write(struct.pack('>II', 0, 80)) == 8, 'short write')
        f.flush()
        os.fsync(f.fileno())
    print('verified and assigned system ownership', len(actions), flush=True)


def check_result(disk, files, before, source):
    with mount(disk) as root:
        apps = root/'Applications'
        after, _, keys = inventory(apps, (0, 80))
        require(after == files and len(list(apps.glob('*.app'))) == 73+len(APPS), 'app data')
        for name, key in before.items():
            require(existing_id(apps/name) == key, 'original app')
        require(digest(root/'System/Library/Extensions/OP2Metal.bundle/OP2Metal') ==
                '22ce6c054972b3b7554a88dea215297b9f636e9a090be554f82f64e6b683b9c5', 'v27 plugin')
        print('read-only verification', len(keys), len(after), 'free', shutil.disk_usage(apps).free, flush=True)
    check_clone(disk)
    log = {'sha256': digest(disk), 'base': BASE_SHA, 'parent': source.name, 'build': '16H81',
           'packages': sorted(keys), 'entries': len(files), 'bytes': sum(v[1] for v in files.values()),
           'inventory': hashlib.sha256(json.dumps(files,sort_keys=True).encode()).hexdigest()}
    with (disk.parent/'verified.json').open('x') as f:
        json.dump(log, f, indent=2)
    print('verified', log['sha256'], flush=True)


def main():
    global APPS
    parser = argparse.ArgumentParser(description=__doc__)
    media = parser.add_mutually_exclusive_group()
    media.add_argument('--media65', action='store_const', const=65, dest='media')
    media.add_argument('--media', type=int, choices=(65, 67, 68, 69, 70, 71), help='verified temporary audio volume')
    parser.add_argument('--app', action='append', choices=ALL_APPS)
    args = parser.parse_args()
    APPS = sorted(args.app or ALL_APPS)
    require(len(set(APPS)) == len(APPS), 'duplicate application')
    require(HERE.name in ('sumire-lab-v62', 'sumire-lab-v65', 'sumire-lab-v66', 'sumire-lab-v67', 'sumire-lab-v68', 'sumire-lab-v69', 'sumire-lab-v70', 'sumire-lab-v71')
            and WORK.name == 'xnu-work', 'run from isolated lab on VM')
    require(os.getuid() != 0, 'ordinary user only')
    offline(BASE)
    offline(ORIGINAL)
    require(digest(BASE) == BASE_SHA, 'changed v27')
    source = BASE
    if args.media:
        trusted = {
            65: '914f8d9c4a522ba8d534bbd0b2f5f77f8205832a895937b173761f8ca219d21e',
            67: '85e52cd4ee5ee8fb31585746fccc3a559dc371319542fbe155b9f60d8704d36e',
            68: '4243cf8e8d75fb5c1ad69f63c7e1ea3387085ddaf14b2abc446014245a3946ed',
            69: '8a144f0641b543a6448dcaef2f5d58af8495f11273bc404018c22b9040b18da5',
            70: '96230be19e008ec0c822777b2dde62dd369cc9dbd345146edbd51ccdb95e79be',
            71: '51b364761a35204bb50aa1dec450a2014f070f3a069e19631f4c738da75b21ca',
        }
        source = WORK / f'sumire-lab-v{args.media}/audio-v{args.media}.dmg'
        offline(source)
        require(digest(source) == trusted[args.media], 'unverified audio volume')
    batch = Path(tempfile.mkdtemp(dir=HERE, prefix='stock-'))
    img = batch/'applications.dmg'
    print('clone', batch.name, flush=True)
    run('cp', '-cn', source, img)
    check_clone(img)
    files, before = fill(img)
    with mount(img) as root:
        after, nodes, _ = inventory(root/'Applications')
        require(after == files, 'before metadata')
        print('contents verified', len(after), 'owners', sorted({row[3:5] for row in nodes.values()}), flush=True)
    set_owners(img, nodes)
    check_result(img, files, before, source)


if __name__ == '__main__':
    main()
