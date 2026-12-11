param([Parameter(Mandatory)][string]$ExpectedKernelHash)
$ErrorActionPreference = 'Stop'
$shellDir = $PSScriptRoot
$packer = Join-Path $shellDir '../build-hfs-handoff.cjs'
$out = Join-Path $shellDir '../../../outputs/sumire-emmc-ios-op2-sha256-lsd-build-trace.img'
$kernel = Join-Path $shellDir 'mach.development.sumire.emmc-ios-sha256-lsd-build-trace'
$payload = Join-Path $shellDir 'emmc-ios-op2-sha256-lsd-build-trace-payload.bin'
$py = 'C:\Program Files\WindowsApps\OpenAI.CodexPrimaryRuntime.v26-1208-852-0_26.1208.852.0_x64__3k8sg7r9htsxt\dependencies\python\python.exe'
if ((Get-FileHash $kernel).Hash -ne $ExpectedKernelHash) { throw 'Kernel SHA-256 mismatch' }
Push-Location (Join-Path $shellDir '../../../../../2026-12-02/new-chat')
try {
    & $py -B work/ios-sumire/device/payload/mkpayload.py $kernel work/adt-sumire-ramoops-20261204.bin $payload --cmdline 'debug=0x144 serial=3 rd=emmcroot0 sumire_emmc_probe=1 emmcrw=0 rootrw=0 sumire_var=1 sumire_stack=1 sumire_ipc=1 op2_emmc_dma=0 op2_emmc_multi=0 emmcroot=userdata op2_autoinput=0 cpus=4 op2fb_client_ui=1 op2fb_keepon=1 metal=0 op2fb_hwscale=0 cs_debug=1' --ramdisk "$shellDir/upload.hfs"
    if ($LASTEXITCODE -ne 0) { throw 'Payload packaging failed' }
    node $packer $payload $out
    if ($LASTEXITCODE -ne 0) { throw 'Boot image packaging failed' }
    Get-FileHash $out
} finally {
    Pop-Location
}






