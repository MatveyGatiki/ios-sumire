param(
    [Parameter(Mandatory)][string]$Log,
    [switch]$Replay
)
$ErrorActionPreference = 'Stop'
if (!$Replay -and (Get-Item -LiteralPath $Log).Length) {
    throw 'Start live monitoring on a new, empty capture before boot.'
}
$waitingForUnblank = $false
$homeLightRequested = $false
Get-Content -LiteralPath $Log -Wait:(!$Replay) | ForEach-Object {
    if ($_ -match 'SpringBoard\| prepareToWakeForSource: home button') {
        $waitingForUnblank = $true
        $homeLightRequested = $false
        'Home wake requested'
    } elseif ($_ -match 'SpringBoard\| Animating backlight to factor ([\d.]+).*source:\d+ \(([^)]+)\)') {
        $homeLightRequested = $waitingForUnblank -and $Matches[2] -eq 'home button' -and
            [double]::Parse($Matches[1], [cultureinfo]::InvariantCulture) -gt 0
    } elseif ($homeLightRequested -and $_ -match 'SpringBoard\| Got notification that a deferred screen unblank has completed') {
        'Home wake confirmed: press camera once'
        if (!$Replay) { [Console]::Beep(1100, 350) }
        exit 0
    }
}
