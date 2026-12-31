param(
    [string]$PortName = 'COM5',
    [Parameter(Mandatory)][string]$Output,
    [switch]$StopOnDisconnect,
    [switch]$Lab39,
    [switch]$Lab40,
    [switch]$Lab42,
    [switch]$Lab43,
    [switch]$Lab44,
    [switch]$Lab45,
    [switch]$Lab46,
    [switch]$Lab47,
    [switch]$Lab48,
    [switch]$Lab49,
    [switch]$Lab50,
    [switch]$Lab51,
    [switch]$Lab52,
    [switch]$Lab53,
    [switch]$Lab54,
    [switch]$Lab55,
    [switch]$Lab56,
    [switch]$Lab57,
    [switch]$Lab58,
    [switch]$Lab59,
    [switch]$Lab60,
    [switch]$Lab61,
    [switch]$Lab62,
    [switch]$Lab63,
    [switch]$Lab64,
    [switch]$Lab65,
    [switch]$Lab66,
    [switch]$Lab67,
    [switch]$Lab68,
    [switch]$Lab69,
    [switch]$Lab70,
    [switch]$Lab71,
    [switch]$Full70
)
$ErrorActionPreference = 'Stop'
if (@(@($Lab39,$Lab40,$Lab42,$Lab43,$Lab44,$Lab45,$Lab46,$Lab47,$Lab48,$Lab49,$Lab50,$Lab51,$Lab52,$Lab53,$Lab54,$Lab55,$Lab56,$Lab57,$Lab58,$Lab59,$Lab60,$Lab61,$Lab62,$Lab63,$Lab64,$Lab65,$Lab66,$Lab67,$Lab68,$Lab69,$Lab70,$Lab71) | Where-Object { $_.IsPresent }).Count -gt 1) {
    throw 'Choose only one display lab version'
}
$labMode = $Lab39 -or $Lab40 -or $Lab42 -or $Lab43 -or $Lab44 -or $Lab45 -or $Lab46 -or $Lab47 -or $Lab48 -or $Lab49 -or $Lab50 -or $Lab51 -or $Lab52 -or $Lab53 -or $Lab54 -or $Lab55 -or $Lab56 -or $Lab57 -or $Lab58 -or $Lab59 -or $Lab60 -or $Lab61 -or $Lab62 -or $Lab63 -or $Lab64 -or $Lab65 -or $Lab66 -or $Lab67 -or $Lab68 -or $Lab69 -or $Lab70 -or $Lab71
$labVersion = if ($Lab71) { 'v71' } elseif ($Lab70) { 'v70' } elseif ($Lab69) { 'v69' } elseif ($Lab68) { 'v68' } elseif ($Lab67) { 'v67' } elseif ($Lab66) { 'v66' } elseif ($Lab65) { 'v65' } elseif ($Lab64) { 'v64' } elseif ($Lab63) { 'v63' } elseif ($Lab62) { 'v62' } elseif ($Lab61) { 'v61' } elseif ($Lab60) { 'v60' } elseif ($Lab59) { 'v59' } elseif ($Lab58) { 'v58' } elseif ($Lab57) { 'v57' } elseif ($Lab56) { 'v56' } elseif ($Lab55) { 'v55' } elseif ($Lab54) { 'v54' } elseif ($Lab53) { 'v53' } elseif ($Lab52) { 'v52' } elseif ($Lab51) { 'v51' } elseif ($Lab50) { 'v50' } elseif ($Lab49) { 'v49' } elseif ($Lab48) { 'v48' } elseif ($Lab47) { 'v47' } elseif ($Lab46) { 'v46' } elseif ($Lab45) { 'v45' } elseif ($Lab44) { 'v44' } elseif ($Lab43) { 'v43' } elseif ($Lab42) { 'v42' } elseif ($Lab40) { 'v40' } else { 'v39' }
$labPattern = if ($Lab71) {
    'Sumire v71: (display lab|scratch 16 MiB)|V71 (plugin=48|home |stock |access )|Sumire v71 idle cap'
} elseif ($Lab70) {
    'Sumire v70: (display lab|scratch 16 MiB)|V70 (plugin=47|home |stock |access )|Sumire v70 USB ready'
} elseif ($Lab69) {
    'Sumire v69: (display lab|scratch 16 MiB)|V69 (plugin=46|home |stock |library )|Sumire (catalog step=|apps id=|fault k=)'
} elseif ($Lab68) {
    'Sumire v68: (display lab|scratch 16 MiB)|V68 (plugin=45|home |stock )|Sumire catalog step='
} elseif ($Lab67) {
    'Sumire v67: (display lab|scratch 16 MiB)|V67 (plugin=44|home |stock )'
} elseif ($Lab66) {
    'Sumire v66: (display lab|scratch 16 MiB)|V66 (plugin=43|home |stock )'
} elseif ($Lab65) {
    'Sumire v65: (display lab|scratch 16 MiB)'
} elseif ($Lab64) {
    'Sumire v64: (display lab|scratch 16 MiB)|V64 (plugin=42|home )'
} elseif ($Lab63) {
    'Sumire v63: (display lab|scratch 16 MiB)|V63 (plugin=41|home )'
} elseif ($Lab62) {
    'Sumire v62: (display lab|scratch 16 MiB)|V62 (plugin=40|home |registration )'
} elseif ($Lab61) {
    'Sumire v61: (display lab|scratch 16 MiB)|Sumire (metacheck app|rendered tick)='
} elseif ($Lab60) {
    'Sumire v60: (display lab|scratch 16 MiB)|V60 plugin=39 |Sumire tone due='
} elseif ($Lab59) {
    'Sumire v59: (display lab|scratch 16 MiB)|Sumire TSENS two_point='
} elseif ($Lab58) {
    'Sumire v58: (display lab|scratch 16 MiB)|Sumire tone tick='
} elseif ($Lab57) {
    'Sumire v57: (display lab|scratch 16 MiB)|Sumire scratch reserved_mib='
} elseif ($Lab56) {
    'Sumire v56: (display lab|scratch 192 MiB)|Sumire PCM tick='
} elseif ($Lab55) {
    'Sumire v55: (display lab|scratch 192 MiB)|Sumire photojob state=|Sumire metadata app='
} elseif ($Lab54) {
    'Sumire v54: display lab|V54 (plugin=37|av |hud |click |center |panel |wallpaper )'
} elseif ($Lab53) {
    'Sumire v53: display lab|V53 (plugin=36|av |hud |click |center |panel |wallpaper )'
} elseif ($Lab52) {
    'Sumire v52: display lab|V52 (plugin=35|av |hud |click |center |panel |stills )'
} elseif ($Lab51) {
    'Sumire v51: display lab|V51 (plugin=34|av |hud |click |center |panel |stills )'
} elseif ($Lab50) {
    'Sumire v50: display lab|V50 (plugin=33|av |hud |click |center |panel )'
} elseif ($Lab49) {
    'Sumire v49: display lab|V49 (plugin=32|av |hud |click |center )|Sumire (wakeprime|wakephase|prefabort) tick='
} elseif ($Lab48) {
    'Sumire v48: display lab|V48 (plugin=31|av |hud |click )|Sumire (wakeprime|wakephase) tick='
} elseif ($Lab47) {
    'Sumire v47: display lab|V47 (plugin=30|session|notice)|Sumire (wakeprime|wakephase) tick='
} elseif ($Lab46) {
    'Sumire v46: display lab|Sumire (poll|squares|sweep|sweeprefuse|keyprobe) tick=|Sumire keyprobe ready='
} elseif ($Lab45) {
    'Sumire v45: display lab|Sumire (wire|align|sensor|sync|phase45) tick='
} elseif ($Lab44) {
    'Sumire v44: display lab|Sumire (mdss|mdp|panelstart|panelend|misr) tick='
} elseif ($Lab43) {
    'Sumire v43: display lab|Sumire (tx|traffic|usage|verify) tick=|Sumire link (inactive )?tick='
} elseif ($Lab42) {
    'Sumire v42: display lab|Sumire tiles tick=|Sumire pace tick=|Sumire pool tick=|Sumire surface tick='
} elseif ($Lab40) {
    'Sumire v40: display lab|Sumire pixels tick=|Sumire IO2 tick=|Sumire IO2: root-priority='
} else {
    'Sumire v39: display lab|Sumire metal: v27 bytes verified|Sumire frames tick='
}
$validTags = if ($Lab69 -or $Lab68 -or $Lab67 -or $Lab66 -or $Lab65 -or $Lab64 -or $Lab63 -or $Lab62 -or $Lab61 -or $Lab60 -or $Lab59 -or $Lab58 -or $Lab57 -or $Lab56 -or $Lab55 -or $Lab54 -or $Lab53 -or $Lab52 -or $Lab51 -or $Lab50 -or $Lab49 -or $Lab48 -or $Lab47 -or $Lab46) { '^[A-Z0-7]$' } elseif ($Lab45) { '^[A-Z0-6]$' } elseif ($Lab44) { '^[ABMQSRNCDTVUWGFPXYIOHJKLEZ]$' } elseif ($Lab43) { '^[ABMQSRNCDTVUWGFPXYIO]$' } elseif ($Lab42) { '^[ABMQSRNCDTVUW]$' } elseif ($Lab40) { '^[ABMQSRNCD]$' } else { '^[ABMQS]$' }
$Output = [IO.Path]::GetFullPath($Output)
$events = "$Output.events.txt"
$stopFile = "$Output.stop"
$tagFile = "$Output.tag"
$labReady = $false
$labTail = ''
$port = $null
$connected = $false
$buffer = [byte[]]::new(16384)

function Log-Event([string]$Message) {
    Add-Content -LiteralPath $events -Value "$([DateTimeOffset]::Now.ToString('o')) $Message"
}

$fullState = $null
$fullBytes = $null
if ($Full70) {
    if (!$Lab70 -or !$StopOnDisconnect -or $PortName -cne 'COM5') {
        throw 'Full70 requires a dedicated COM5 capture for lab 70'
    }
    if ((Test-Path -LiteralPath $Output) -or (Test-Path -LiteralPath $events)) {
        throw 'Full70 requires a new log file'
    }
    . (Join-Path $PSScriptRoot 'sumire-full70.ps1')
    $fullState = New-SumireFull70State
    $fullBytes = Get-SumireFull70Data
}

if (Test-Path -LiteralPath $stopFile) { throw "Stop file already exists: $stopFile" }
if ($labMode -and (Test-Path -LiteralPath $tagFile)) { throw "Stale test tag: $tagFile" }
$stream = [IO.File]::Open($Output, [IO.FileMode]::Append, [IO.FileAccess]::Write, [IO.FileShare]::Read)
try {
    Log-Event "capture started pid=$PID port=$PortName"
    while (!(Test-Path -LiteralPath $stopFile)) {
        if (!$port) {
            $candidate = [IO.Ports.SerialPort]::new($PortName, 115200)
            $candidate.DtrEnable = $true
            $candidate.RtsEnable = $true
            $candidate.ReadTimeout = 500
            if ($labMode) { $candidate.WriteTimeout = 500 }
            try { $candidate.Open() } catch {
                $candidate.Dispose()
                Start-Sleep -Milliseconds 500
                continue
            }
            $port = $candidate
            $connected = $true
            Log-Event "connected"
        }

        # The normal capture stays receive-only. The lab mode consumes a
        # single local tag after seeing the lab kernel on the same port.
        if (!$Lab71 -and !$Lab70 -and $labMode -and $labReady -and (Test-Path -LiteralPath $tagFile)) {
            try {
                $tag = [IO.File]::ReadAllText($tagFile).Trim()
                if ($tag -cmatch $validTags) {
                    $port.Write("@Z39$tag")
                    Log-Event "sent lab tag $tag"
                } else {
                    Log-Event 'ignored invalid lab tag'
                }
                [IO.File]::Delete($tagFile)
            } catch {
                Log-Event "lab tag error: $($_.Exception.Message)"
            }
        }
        try {
            $count = $port.Read($buffer, 0, $buffer.Length)
        } catch [TimeoutException] {
            if ([IO.Ports.SerialPort]::GetPortNames() -contains $PortName) { continue }
            $count = -1
        } catch {
            Log-Event "serial read failed: $($_.Exception.Message)"
            $count = -1
        }
        if ($count -lt 0) {
            $port.Dispose()
            $port = $null
            $labReady = $false
            $labTail = ''
            Log-Event "disconnected"
            if ($StopOnDisconnect -and $connected) { break }
            continue
        }
        if ($count -gt 0) {
            $stream.Write($buffer, 0, $count)
            $stream.Flush()
            if ($labMode) {
                $text = [Text.Encoding]::ASCII.GetString($buffer, 0, $count)
                if ($Full70 -and (Update-SumireFull70State $fullState $text)) {
                    try {
                        Log-Event 'v70 fixed profile requested'
                        $ms = Send-SumireFull70Data $port $fullState $fullBytes
                        Log-Event "v70 host wrote $($fullState.Sent) bytes in $ms ms"
                    } catch {
                        Log-Event "v70 incomplete host write $($fullState.Sent), no retry"
                    } finally {
                        $fullBytes = $null
                    }
                }
                $labTail += $text
                if (!$labReady -and $labTail -match $labPattern) {
                    $labReady = $true
                    Log-Event "lab $labVersion detected"
                }
                if ($labTail.Length -gt 96) { $labTail = $labTail.Substring($labTail.Length - 96) }
            }
        }
    }
} finally {
    if ($port) { $port.Dispose() }
    $stream.Dispose()
    Log-Event "capture stopped"
}
