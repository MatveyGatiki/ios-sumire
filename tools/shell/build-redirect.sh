set -eu
mkdir -p root/sbin root/bin root/etc root/dev root/tmp
install -m 755 launchd root/sbin/launchd
install -m 755 cat wc root/bin/
printf 'Hello from Xperia Z5\n' > root/etc/motd
tools=../xorriso-pkgs/unpacked/usr
LD_LIBRARY_PATH="$tools/lib/x86_64-linux-gnu" "$tools/bin/xorriso" -as mkisofs -R -uid 0 -gid 0 -hfsplus -hfsplus-block-size 2048 -V SUMIRE_REDIRECT -o redirect.iso root