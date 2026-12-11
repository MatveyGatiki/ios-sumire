set -eu
mkdir -p display-root/sbin display-root/bin display-root/etc display-root/dev display-root/tmp
install -m 755 launchd display-root/sbin/launchd
install -m 755 cat wc display display-root/bin/
printf 'Hello from Xperia Z5\n' > display-root/etc/motd
printf 'seed\n' > display-root/tmp/precreated
tools=../xorriso-pkgs/unpacked/usr
LD_LIBRARY_PATH="$tools/lib/x86_64-linux-gnu" "$tools/bin/xorriso" -as mkisofs -R -uid 0 -gid 0 -hfsplus -hfsplus-block-size 2048 -V SUMIRE_DISPLAY -o display.iso display-root