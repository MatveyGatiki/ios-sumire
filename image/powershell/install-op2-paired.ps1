$ErrorActionPreference = 'Stop'
$serial = 'BH900B4D55'
$outputs = (Resolve-Path (Join-Path $PSScriptRoot '../../../outputs')).Path
$volumes = @(
    @{ Name = 'system'; File = 'sumire-ios-op2-system.dmg'; Start = 0; Size = 6144; Hash = '64f9fb1beea7e5e06659cf4ef246727a8a5e2cd40ebe2eb1ea4137be6881708e' }
    @{ Name = 'var'; File = 'sumire-var-op2-paired.dmg'; Start = 8192; Size = 2048; Hash = '43f280416139526f276c6e196602d1b0c5a520ebe0ec795e1c4ad6d1ff8059a3' }
)
$backupHashes = @{}
foreach ($volume in $volumes) {
    $image = Join-Path $outputs $volume.File
    $backup = Join-Path $outputs "sumire-$($volume.Name)-before-op2-paired.bin"
    if ((Get-Item $image).Length -ne ($volume.Size * 1MB) -or
        (Get-FileHash $image).Hash -ne $volume.Hash -or
        (Get-Item $backup).Length -ne ($volume.Size * 1MB)) {
        throw "Image or backup check failed for $($volume.Name)"
    }
    $backupHashes[$volume.Name] = (Get-FileHash $backup).Hash
}
adb -s $serial shell 'set -e; test -n "$(getprop ro.twrp.version)"; test "$(readlink -f /dev/block/bootdevice/by-name/userdata)" = /dev/block/mmcblk0p42; test "$(blockdev --getsize64 /dev/block/mmcblk0p42)" = 24763170816; if grep -qE "mmcblk0p42| /data " /proc/mounts; then exit 1; fi; test ! -e /tmp/sumire-paired-chunk.bin'
if ($LASTEXITCODE) { throw 'TWRP target check failed' }

foreach ($volume in $volumes) {
    $result = adb -s $serial shell "dd if=/dev/block/mmcblk0p42 bs=1048576 skip=$($volume.Start) count=$($volume.Size) 2>/dev/null | sha256sum"
    if ($LASTEXITCODE -or ($result -split ' ')[0] -ne $backupHashes[$volume.Name]) {
        throw "Current $($volume.Name) does not match its backup"
    }
}

$chunk = Join-Path $outputs 'sumire-paired-chunk.partial'
if (Test-Path -LiteralPath $chunk) { throw 'Local chunk already exists' }
$buffer = [byte[]]::new(128MB)
foreach ($volume in $volumes) {
    $fd = [IO.File]::OpenRead((Join-Path $outputs $volume.File))
    try {
        for ($offset = 0; $offset -lt $volume.Size; $offset += 128) {
            $fd.ReadExactly($buffer)
            [IO.File]::WriteAllBytes($chunk, $buffer)
            $hash = (Get-FileHash $chunk).Hash.ToLowerInvariant()
            adb -s $serial push $chunk /tmp/sumire-paired-chunk.bin
            if ($LASTEXITCODE) { throw "Upload failed at $($volume.Name) + $offset MiB" }
            $seek = $volume.Start + $offset
            $command = 'set -e; p=/tmp/sumire-paired-chunk.bin; test "$(sha256sum "$p" | cut -d " " -f 1)" = ' + $hash +
                '; dd if="$p" of=/dev/block/mmcblk0p42 bs=1048576 seek=' + $seek + ' count=128 conv=notrunc; sync; rm "$p"'
            adb -s $serial shell $command
            if ($LASTEXITCODE) { throw "Write failed at $($volume.Name) + $offset MiB" }
        }
    } finally {
        $fd.Dispose()
        if (Test-Path -LiteralPath $chunk) { Remove-Item -LiteralPath $chunk }
    }
    $result = adb -s $serial shell "dd if=/dev/block/mmcblk0p42 bs=1048576 skip=$($volume.Start) count=$($volume.Size) 2>/dev/null | sha256sum"
    if ($LASTEXITCODE -or ($result -split ' ')[0] -ne $volume.Hash) {
        throw "Read-back verification failed for $($volume.Name)"
    }
    "Verified on Xperia: $($volume.Name) $result"
}
