param([Parameter(Mandatory)][string]$ExpectedKernelHash)
$ErrorActionPreference = 'Stop'
$shellDir = $PSScriptRoot
$packer = Join-Path $shellDir '../build-hfs-handoff.cjs'
$out = Join-Path $shellDir '../../../outputs/sumire-touch-gpio-reset.img'
$kernel = Join-Path $shellDir 'mach.development.sumire.touch-gpio-reset'
$payload = Join-Path $shellDir 'touch-gpio-reset-payload.bin'
$py = 'C:\Program Files\WindowsApps\OpenAI.CodexPrimaryRuntime.v26-1205-1369-0_26.1205.1369.0_x64__3k8sg7r9htsxt\dependencies\python\python.exe'
if ((Get-FileHash $kernel).Hash -ne $ExpectedKernelHash) { throw 'Kernel SHA-256 mismatch' }
Push-Location (Join-Path $shellDir '../../../../../2026-12-02/new-chat')
try {
    & $py -B work/ios-sumire/device/payload/mkpayload.py $kernel work/adt-sumire-ramoops-20261204.bin $payload --cmdline 'debug=0x144 serial=3 rd=md0 sumire_touch_probe=1 sumire_touch_skip_reset=1' --ramdisk "$shellDir/upload.hfs"
    if ($LASTEXITCODE -ne 0) { throw 'Payload packaging failed' }
    node $packer $payload $out
    if ($LASTEXITCODE -ne 0) { throw 'Boot image packaging failed' }
    Get-FileHash $out
} finally {
    Pop-Location
}















