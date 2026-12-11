param(
    [Parameter(Mandatory)][string]$PortName,
    [Parameter(Mandatory)][string]$Binary
)
$ErrorActionPreference = 'Stop'
$bytes = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $Binary).Path)
if ($bytes.Length -lt 32 -or $bytes.Length -gt 262144 -or [BitConverter]::ToUInt32($bytes,0) -ne 0xFEEDFACFu) {
    throw 'Expected a Mach-O file between 32 and 262144 bytes'
}
$port = [IO.Ports.SerialPort]::new($PortName, 115200)
$port.DtrEnable = $true
$port.RtsEnable = $true
$port.ReadTimeout = 5000
$port.WriteTimeout = 1500
function Exchange([string]$Command, [string]$Expected) {
    $port.Write($Command + "`r")
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 8) {
        $line = $port.ReadLine().Trim()
        if ($line.EndsWith($Expected)) { return }
        if ($line -match 'PUT_[A-Z_]*(ERRNO|FAILED|INACTIVE)') { throw $line }
    }
    throw "Missing reply $Expected"
}
$port.Open()
try {
    Exchange 'put-begin' 'PUT_BEGIN_OK'
    for ($offset=0; $offset -lt $bytes.Length; $offset+=120) {
        $count=[Math]::Min(120,$bytes.Length-$offset)
        $hex=[Convert]::ToHexString($bytes,$offset,$count).ToLowerInvariant()
        Exchange "+$hex" 'PUT_CHUNK_OK'
    }
    Exchange 'put-end' 'PUT_END_OK'
    "Uploaded $($bytes.Length) bytes to /tmp/display"
} finally {
    $port.Dispose()
}
