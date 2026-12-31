# Проверки на Mac не нужны, Windows с PowerShell 5.1+. Ни одного порта не открываем.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../../image/powershell/sumire-full70.ps1')
function Assert-SumireHost70([bool]$ok) { if (!$ok) { throw "Failure in host test $($MyInvocation.ScriptLineNumber)" } }
function New-SumireTestSink70 {
    $sink=[pscustomobject]@{ IsOpen=$true; WriteTimeout=0; Sent=0; Writes=0; Fail=0 }
    $sink | Add-Member -MemberType ScriptMethod -Name Write -Value {
        param([byte[]]$data,[int]$start,[int]$count)
        if ($start -ne $this.Sent -or $count -le 0 -or $count -gt 262144 -or $count%8192 -or
            $start+$count -gt $data.Length) { throw 'range' }
        $this.Writes++
        if ($this.Fail -eq $this.Writes) { throw 'test stop' }
        $this.Sent+=$count
    }
    return $sink
}
$cap=Join-Path $PSScriptRoot '../../image/powershell/capture-sumire-serial.ps1'
$source=[IO.File]::ReadAllText($cap)
$tokens=$null
$parseErrors=$null
[void][Management.Automation.Language.Parser]::ParseInput($source,[ref]$tokens,[ref]$parseErrors)
Assert-SumireHost70 ($parseErrors.Count -eq 0)
$sample = Join-Path $PSScriptRoot '../../outputs/sumire-v70-audio-run1.txt'
$old = Join-Path $PSScriptRoot '../../outputs/sumire-v69-audio-run1.txt'
$eol = [string][char]10 + [char]13
$ready = 'Sumire v70 USB ready bytes=123781120 code=97695aad'
$bus = 'Sumire bus: verified 8-bit SDR, CMD17+CMD18, 20 MHz PIO'
$metal = 'Sumire metal: v27 bytes verified, RAM trial enabled size=143760'
$var = 'Sumire var: /dev/disk0s2 volatile view at userdata + 8 GiB (2048 MiB)'
$config = 'OP2 USB: configured: CDC-ACM console + CDC-ECM up'
$positive = (@($config, $bus, $metal, $var, $ready, '') -join $eol)
$oldContent = $positive.Replace('v70 USB ready','v69 USB ready')
if (Test-Path -LiteralPath $old) {
    $oldContent = Get-Content -LiteralPath $old -Raw -Encoding ASCII
}
if (Test-Path -LiteralPath $sample) {
    $content = Get-Content -LiteralPath $sample -Raw -Encoding ASCII
    $end = $content.IndexOf($ready+$eol,[StringComparison]::Ordinal)
    Assert-SumireHost70 ($end -gt 0)
    $positive = $content.Substring(0,$end+$ready.Length+$eol.Length)
    Assert-SumireHost70 (!$positive.Contains('Sumire v70: display lab'))
    "Run 1 preamble $($positive.Length) bytes"
}
foreach($len in @(1,2,5,11,65,96,128,256,511,4096,8192,16384,65536)) {
    $state = New-SumireFull70State
    $commands=0
    for($i=0; $i -lt $positive.Length; $i+=$len) {
        if (Update-SumireFull70State $state $positive.Substring($i,[Math]::Min($len,$positive.Length-$i))) { $commands++ }
    }
    Assert-SumireHost70 ($commands -eq 1 -and $state.Used)
    Assert-SumireHost70 (!(Update-SumireFull70State $state $positive))
}
foreach ($variant in @($positive.Replace($eol,[string][char]10), $positive.Replace($eol,[string][char]13),
        "Sumire v70: display lab, test$eol$positive", $positive.Replace($eol,([string][char]13+[char]10)))) {
    $state = New-SumireFull70State
    Assert-SumireHost70 (Update-SumireFull70State $state $variant)
}
$wrongSessions = @($oldContent, ($ready+$eol), $positive.Replace($config,''),
        $positive.Replace($bus,''), $positive.Replace($metal,''), $positive.Replace($var,''),
        $positive.Replace($metal,'TEMP').Replace($var,$metal).Replace('TEMP',$var),
        $positive.Replace('97695aad','97695AA1'), $positive.Replace('123781120','123781121'),
        $positive.Replace('97695aad','97695aad '), $positive.Replace('Sumire v70 USB','xSumire v70 USB'),
        $positive.Replace('143760','143761'), $positive.Replace('v70 USB','v69 USB'),
        $positive.Replace($ready, $config+$eol+$ready), $positive.TrimEnd(),
        ($positive+'Sumire v70 USB finished=0 rc=5 ms=8000'+$eol),
        ($positive.Replace('97695aad','97695aa1')+$positive), ($ready+$eol+$positive))
foreach($wrong in $wrongSessions) {
    $state = New-SumireFull70State
    Assert-SumireHost70 ($wrong -is [string] -and $wrong.Length -gt 2)
    Assert-SumireHost70 (!(Update-SumireFull70State $state $wrong))
    Assert-SumireHost70 (!$state.Ready)
}
$state=New-SumireFull70State
Assert-SumireHost70 (!(Update-SumireFull70State $state ($positive.Replace($metal,''))))
Assert-SumireHost70 (!(Update-SumireFull70State $state $positive))
$state=New-SumireFull70State
Assert-SumireHost70 (!(Update-SumireFull70State $state ('A'*8192)))
Assert-SumireHost70 ($state.Tail.Length -le 152)
Assert-SumireHost70 (!(Update-SumireFull70State $state ((@($config,$bus,$metal,$var,$ready,'') -join $eol))))
$data=Get-SumireFull70Data
Assert-SumireHost70 ($wrongSessions.Count -eq 18)
$state=New-SumireFull70State
$sink=New-SumireTestSink70
$noFresh=$false
try { [void](Send-SumireFull70Data $sink $state $data) } catch { $noFresh=$true }
Assert-SumireHost70 ($noFresh -and !$sink.Sent)

foreach ($mode in @(0,1,2,3)) {
    $state = New-SumireFull70State
    $sink=New-SumireTestSink70
    Assert-SumireHost70 (Update-SumireFull70State $state $positive)
    if ($mode -eq 1) { $sink.Fail = 3 }
    if ($mode -eq 2) { $sink.IsOpen = $false }
    if ($mode -eq 3) { $data[99999] = $data[99999] -bxor 1 }
    $failed=$false
    try { [void](Send-SumireFull70Data $sink $state $data) } catch { $failed=$true }
    Assert-SumireHost70 ($failed -eq ($mode -ne 0))
    if ($mode -eq 0) { Assert-SumireHost70 ($sink.Sent -eq 123781120 -and $state.Sent -eq $sink.Sent -and $sink.Writes -eq 473) }
    if ($mode -eq 1) { Assert-SumireHost70 ($sink.Sent -eq 524288) }
    if ($mode -ge 2) { Assert-SumireHost70 ($sink.Sent -eq 0) }
    $failed=$false
    try { [void](Send-SumireFull70Data $sink $state $data) } catch { $failed=$true }
    Assert-SumireHost70 $failed
}
"Host v70. No serial devices opened. 13 chunk sizes, $($wrongSessions.Count) wrong sessions, valid stream, disconnect, stopped write, mutation and repetitions OK"
