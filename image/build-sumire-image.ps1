param(
    [Parameter(Mandatory)][string]$Kernel,
    [string]$Cmdline = 'debug=324 serial=3 rd=emmcroot0 sumire_emmc_probe=1 emmcrw=0 rootrw=0 sumire_var=1 sumire_stack=2 gpu_xl=1 op2_emmc_dma=0 op2_emmc_multi=1 emmcroot=userdata op2_autoinput=0 sumire_camera_home=1 cpus=4 op2fb_client_ui=1 op2fb_keepon=0 metal=0 stouch=2',
    [string]$Name = 'sumire',
    [string]$Out = 'outputs/sumire-metal0.img',
    [string]$Shim = '',
    [string]$Dtb = '',
    [string]$Ramdisk = '',
    [string]$MetalBase = '',
    [string]$MetalTrial = '',
    [string]$AudioTrial = ''
)
# Builds a `fastboot boot` image in the exact layout of the phone-proven v16 image:
# kernel = gzip(shim) + real Sony DTB, OP2XNU01 payload in ramdisk, dt_size = 0.
# Nothing is flashed; no phone needed.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build'
New-Item -ItemType Directory -Force $build, (Join-Path $root 'outputs') | Out-Null
$sumboot = Join-Path $root 'tools/sumboot/target/release/sumboot.exe'
if (-not $Shim) { $Shim = Join-Path $build 'v16-shim.bin' }
if (-not $Dtb) { $Dtb = Join-Path $build 'v16-dtb.bin' }
if (-not $Ramdisk) { $Ramdisk = Join-Path $build 'upload.hfs' }
if (-not (Test-Path $sumboot)) {
    # Rust here is gnullvm-only and cargo has no mingw linker.
    $rustHome = if ($env:RUSTUP_HOME) { $env:RUSTUP_HOME } else { Join-Path $HOME '.rustup' }
    $lld = Join-Path $rustHome 'toolchains\stable-x86_64-pc-windows-gnullvm\lib\rustlib\x86_64-pc-windows-gnullvm\bin\rust-lld.exe'
    if (-not (Test-Path $lld)) { throw "missing linker: $lld" }
    $env:RUSTFLAGS = "-C linker=$lld"
    cargo build --release --manifest-path (Join-Path $root 'tools/sumboot/Cargo.toml') --quiet
    if ($LASTEXITCODE) { throw 'sumboot build failed' }
}
foreach ($p in @($Kernel, $Shim, $Dtb, $Ramdisk)) {
    if (-not (Test-Path $p)) { throw "missing input: $p" }
}
if ($Cmdline.Length -gt 255) { throw "cmdline is $($Cmdline.Length) bytes; XNU BOOT_LINE_LENGTH is 256" }

$adt = Join-Path $build 'adt-sumire.bin'
$payload = Join-Path $build 'payload.bin'
$kblob = Join-Path $build 'kernel-shim-dtb.bin'

# Ramoops console address 0x1fe70000 and the seed are the ones read back from v16.
python -B (Join-Path $root 'tools/adt/mkadt_sumire.py') $adt --ramoops-base 0x1fe70000 --seed '3c3feb0beea96149eebd874380225311fc8931b6ccfa818b814b7f317c4329c43c3feb0beea96149eebd874380225311fc8931b6ccfa818b814b7f317c4329c4'
if ($LASTEXITCODE) { throw 'ADT generation failed' }

$metalArgs = @()
if ($AudioTrial -and !($MetalBase -and $MetalTrial)) { throw 'AudioTrial requires MetalBase and MetalTrial' }
if ($MetalBase -or $MetalTrial) {
    if (!$MetalBase -or !$MetalTrial) { throw 'Both MetalBase and MetalTrial are required' }
    $metalArgs = @('--metal-base', $MetalBase, '--metal-trial', $MetalTrial)
    if ($AudioTrial) { $metalArgs += @('--audio-trial', $AudioTrial) }
}
python -B (Join-Path $root 'tools/payload/mkpayload.py') $Kernel $adt $payload --cmdline $Cmdline --ramdisk $Ramdisk @metalArgs
if ($LASTEXITCODE) { throw 'payload packaging failed' }

python -B (Join-Path $root 'image/gzip-kernel.py') $Shim $Dtb $kblob
if ($LASTEXITCODE) { throw 'kernel blob failed' }

# Header fields taken from the v16 image: dt_size 0, tags 0x1e00000, ramdisk 0x02000000.
& $sumboot pack $kblob (Join-Path $root $Out) --ramdisk $payload --base 0x0 --kernel-offset 0x80000 --ramdisk-offset 0x02000000 --tags-offset 0x1e00000 --page-size 4096 --cmdline 'console=ttyHSL0,115200,n8 androidboot.hardware=qcom androidboot.sumire_probe=stockram01' --name $Name
if ($LASTEXITCODE) { throw 'image packaging failed' }
& $sumboot info (Join-Path $root $Out)
Get-FileHash (Join-Path $root $Out)
