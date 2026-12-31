"""Build a separate disposable raw HFS image with the Sumire Wallpaper module.
Works only with an offline v49 clone and a new destination on the macOS VM.
Keep the entire original bundle as a resource on the clone.
"""
import fcntl, hashlib, json, os, plistlib, shutil, stat, struct, subprocess, sys, tempfile
from pathlib import Path
from contextlib import contextmanager

def need(value,why):
    if not value:
        raise ValueError(why)

def run(*args):
    subprocess.run(list(map(str,args)),check=True,stdout=subprocess.DEVNULL)

def sha(data):
    return hashlib.sha256(data).hexdigest()

@contextmanager
def attach(disk,readonly):
    parent=disk.parent
    with tempfile.TemporaryDirectory(dir=str(parent),prefix="wall.") as tmp:
        where=Path(tmp).resolve()
        run("hdiutil","attach","-imagekey","diskimage-class=CRawDiskImage",
            "-readonly" if readonly else "-readwrite","-owners","on" if readonly else "off",
            "-nobrowse","-noautoopen","-mountpoint",where,disk)
        try:
            need(os.path.ismount(where) and bool(os.statvfs(where).f_flag&os.ST_RDONLY)==readonly,"mount state")
            yield where
        finally:
            run("hdiutil","detach",where)

def files(base):
    return {str(p.relative_to(base)):(stat.S_IMODE(p.stat().st_mode),sha(p.read_bytes()))
            for p in sorted(base.rglob('*')) if p.is_file()}

def check_bundle(bundle):
    need(bundle.name=='Wallpaper.bundle' and bundle.is_dir() and not bundle.is_symlink(),'bundle')
    info=plistlib.loads((bundle/'Info.plist').read_bytes())
    need(info['CFBundleIdentifier']=='org.oneios.sumire.wallpaper' and
         info['NSPrincipalClass']=='SumireWallpaperSettings' and info['CFBundleVersion']=='54' and
         info['CFBundleExecutable']=='SumireWallpaper','module identity')
    need(all(not p.is_symlink() and (p.is_file() or p.is_dir()) for p in bundle.rglob('*')),'bundle entries')
    need(set(files(bundle))=={'Info.plist','SumireWallpaper','_CodeSignature/CodeResources'},'unexpected resources')
    run('codesign','--verify','--strict',bundle)
    return files(bundle)

def main():
    base=Path('../sumire-lab-v49/audio-v49.dmg').resolve()
    module=Path(sys.argv[1]).resolve()
    dest=Path(sys.argv[2]).absolute()
    need(dest.parent.resolve()==Path.cwd() and dest.suffix=='.dmg' and not dest.exists()
         and not dest.is_symlink() and not base.is_symlink() and base.stat().st_size==6442450944,'new clone')
    need(str(base).encode() not in subprocess.check_output(['hdiutil','info']),'base mounted')
    need(sha((base.parent/'audio.bin').read_bytes())=='38c3fdf2c00c6a517b0d83ab87caddd016d50bb89810805690561ec7d2dea67f','v49 fixture')
    src=check_bundle(module)
    run("cp","-cn",base,dest)
    need(not dest.samefile(base) and dest.stat().st_nlink==1 and dest.stat().st_size==base.stat().st_size,'clone')
    root=Path('System/Library')
    settings=root/'PrivateFrameworks/PreferencesUI.framework/Settings.plist'
    bundles=root/'PreferenceBundles'
    resources=root/'SumireResources'/'Wallpaper.bundle'
    # The normal 16H81 Settings list is compiled into PreferencesUI.
    # Keep the original bundle intact and make its assets available separately.
    with attach(dest,False) as d:
        folder=d/bundles
        original=folder/'Wallpaper.bundle'
        backup=d/resources
        need(folder.resolve()==folder and original.resolve()==original and original.is_dir()
             and backup.parent.resolve()==backup.parent and not backup.parent.exists()
             and not backup.parent.is_symlink() and not backup.is_symlink(),'unexpected resource path')
        old=files(original)
        need(len(old)==82 and not (original/'Wallpaper').exists() and
             plistlib.loads((original/'Info.plist').read_bytes())['NSPrincipalClass']=='WallpaperController',
             'original bundle')
        need(not any(p.is_symlink() for p in original.rglob('*')),'unexpected link')
        need(sha((d/settings).read_bytes())=='5394f2cf6c42bceaab6970914c2c32d35e5b88b3ce5657c083649e9bdc80ed7d',
             '16H81 Settings')
        backup.parent.mkdir(mode=0o755)
        original.rename(backup)
        shutil.copytree(module,original,copy_function=shutil.copy)
    with attach(dest,True) as d:
        built=d/bundles/module.name
        need(check_bundle(built)==src and files(d/resources)==old,'resource mismatch')
        need(sha((d/settings).read_bytes())=='5394f2cf6c42bceaab6970914c2c32d35e5b88b3ce5657c083649e9bdc80ed7d',
             'Settings changed')
        rows=plistlib.loads((d/settings).read_bytes())['items']
        need([r['bundle'] for r in rows if r.get('id')=='Wallpaper']==['Wallpaper'],'Settings route')
        need((d/resources/'Wallpaper.plist').is_file() and (d/resources/'ru.lproj/Wallpaper.strings').is_file(),
             'original strings')
        extents={}
        for file in (built/'Info.plist',built/'SumireWallpaper',d/resources/'Wallpaper.plist'):
            need(file.resolve()==file and stat.S_IMODE(file.stat().st_mode)&4,'unreadable resource')
            length=min(4096,file.stat().st_size)
            with file.open('rb') as f,dest.open('rb') as raw:
                buf=fcntl.fcntl(f.fileno(),65,struct.pack('<Iqq',0,length,0))
                _,available,offset=struct.unpack('<Iqq',buf)
                need(available>=length and offset>=0 and offset%4096==0,'invalid extent')
                raw.seek(offset)
                need(raw.read(length)==f.read(length),'wrong extent')
                extents[file.name]=offset
        need(len(set(extents.values()))==3,'extent collision')
        print('Settings unchanged, stock bundle matches',len(old),'files, new module',src['SumireWallpaper'][1])
        print('read probes',extents)
    with Path('extents.json').open('x') as out:
        json.dump(extents,out,indent=2)

if __name__=='__main__':
    main()
