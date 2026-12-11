param(
    [string]$PortName = 'COM5',
    [Parameter(Mandatory)][string]$Output,
    [switch]$StopOnDisconnect
)
$ErrorActionPreference = 'Stop'
$Output = [IO.Path]::GetFullPath($Output)
$events = "$Output.events.txt"
$stopFile = "$Output.stop"
$port = $null
$connected = $false
$buffer = [byte[]]::new(16384)

function Log-Event([string]$Message) {
    Add-Content -LiteralPath $events -Value "$([DateTimeOffset]::Now.ToString('o')) $Message"
}

if (Test-Path -LiteralPath $stopFile) { throw "Stop file already exists: $stopFile" }
$stream = [IO.File]::Open($Output, [IO.FileMode]::Append, [IO.FileAccess]::Write, [IO.FileShare]::Read)
try {
    Log-Event "capture started pid=$PID port=$PortName"
    while (!(Test-Path -LiteralPath $stopFile)) {
        if (!$port) {
            $candidate = [IO.Ports.SerialPort]::new($PortName, 115200)
            $candidate.DtrEnable = $true
            $candidate.RtsEnable = $true
            $candidate.ReadTimeout = 500
            try { $candidate.Open() } catch {
                $candidate.Dispose()
                Start-Sleep -Milliseconds 500
                continue
            }
            $port = $candidate
            $connected = $true
            Log-Event "connected"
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
            Log-Event "disconnected"
            if ($StopOnDisconnect -and $connected) { break }
            continue
        }
        if ($count -gt 0) {
            $stream.Write($buffer, 0, $count)
            $stream.Flush()
        }
    }
} finally {
    if ($port) { $port.Dispose() }
    $stream.Dispose()
    Log-Event "capture stopped"
}
