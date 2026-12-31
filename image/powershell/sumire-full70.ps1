# Фиксированное дополнение к временному образу v70. Никаких команд.
# Данные проверяются до открытия порта и повторно при передаче.
function Test-SumireFull70Digest([byte[]]$Data) {
    if ($null -eq $Data -or $Data.Length -ne 123781120) { return $false }
    $hash = [Security.Cryptography.SHA256]::Create()
    try {
        $hex = [BitConverter]::ToString($hash.ComputeHash($Data)).Replace('-', '')
        return $hex -ceq '97695AADFF963ADD92134BCA3066CAFB240B3FE8294799A8EB5C99960926292B'
    } finally {
        $hash.Dispose()
    }
}

function Get-SumireFull70Data {
    $path = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../build/lab-v70/full.bin'))
    if ((Get-Item -LiteralPath $path -Force).Length -ne 123781120) { throw 'Unexpected v70 profile size' }
    $data = [IO.File]::ReadAllBytes($path)
    if (!(Test-SumireFull70Digest $data)) { throw 'Wrong v70 lab profile' }
    return ,$data
}

function New-SumireFull70State {
    return @{ Stage=0; Used=$false; Ready=$false; Tail=''; Sent=0 }
}

function Update-SumireFull70State([hashtable]$State, [string]$Text) {
    if ($State.Used) { return $false }
    # Начало вывода ядра бывает до подключения COM5. Здесь нужны только
    # законченные строки этого сеанса в порядке, в котором их печатает ядро.
    $lines = ($State.Tail + $Text) -csplit '[\r\n]'
    $State.Tail = $lines[-1]
    if ($State.Tail.Length -gt 152) { $State.Tail = '~' }
    for ($i=0; $i -lt $lines.Count-1; $i++) {
        $line = $lines[$i]
        if ($line -ceq 'OP2 USB: configured: CDC-ACM console + CDC-ECM up') {
            $State.Stage = 1
        } elseif ($State.Stage -eq 1 -and $line -ceq 'Sumire bus: verified 8-bit SDR, CMD17+CMD18, 20 MHz PIO') {
            $State.Stage = 2
        } elseif ($State.Stage -eq 2 -and $line -ceq 'Sumire metal: v27 bytes verified, RAM trial enabled size=143760') {
            $State.Stage = 3
        } elseif ($State.Stage -eq 3 -and $line -ceq 'Sumire var: /dev/disk0s2 volatile view at userdata + 8 GiB (2048 MiB)') {
            $State.Stage = 4
        } elseif ($line -clike 'Sumire v70 USB ready*') {
            $State.Used = $true
            $State.Tail = ''
            $State.Ready = $State.Stage -eq 4 -and $line -ceq 'Sumire v70 USB ready bytes=123781120 code=97695aad' -and
                $Text -cnotmatch 'Sumire v70 (USB finished=|full rejected )'
            return $State.Ready
        } elseif ($line -cmatch '^Sumire v70 (USB finished=|full rejected )') {
            $State.Used = $true
            return $false
        }
    }
    return $false
}

function Send-SumireFull70Data($Port, [hashtable]$State, [byte[]]$Bytes) {
    if (!$State.Used -or !$State.Ready -or $State.Stage -ne 4 -or $State.Sent -ne 0) {
        throw 'No fresh v70 request'
    }
    $State.Sent = -1
    if (!(Test-SumireFull70Digest $Bytes)) { throw 'Unexpected v70 profile digest' }
    $duration = [Diagnostics.Stopwatch]::StartNew()
    $Port.WriteTimeout = 3000
    for ($at = 0; $at -lt $Bytes.Length; $at += $amount) {
        if (!$Port.IsOpen -or $duration.ElapsedMilliseconds -ge 67000) { throw 'Stopped v70 transfer' }
        $amount = [Math]::Min(262144, $Bytes.Length-$at)
        $Port.Write($Bytes, $at, $amount)
        $State.Sent = $at + $amount
    }
    return $duration.ElapsedMilliseconds
}
