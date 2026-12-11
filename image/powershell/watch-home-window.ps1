param(
    [Parameter(Mandatory)][string]$Log,
    [switch]$Replay
)
$ErrorActionPreference = 'Stop'
$locked = $false
$handOff = $false
$lightOn = $false
$ready = $false
$finished = $false
$clickCount = 0
$clickInWindow = $false

# For a live run, attach to a new capture before starting fastboot.
if (!$Replay -and (Get-Item -LiteralPath $Log).Length -gt 0) {
    throw 'Live monitoring requires an empty capture. Use -Replay for an existing log.'
}
Get-Content -LiteralPath $Log -Wait:(!$Replay) | ForEach-Object {
    $line = $_
    if ($line -match 'DISPLAY HAND-OFF TO USERLAND') { $handOff = $true }
    if ($line -match 'Received new UI lock state: state=UI (locked|unlocked)') {
        $locked = $Matches[1] -eq 'locked'
    }
    if ($line -match 'backboardd\| Setting backlight factor:([\d.]+)') {
        $lightOn = [double]::Parse($Matches[1], [cultureinfo]::InvariantCulture) -gt 0
    }
    if ($line -match 'SpringBoard\| Animating backlight to factor 0(?:\.0+)? ') {
        $lightOn = $false
    }
    $nowReady = $handOff -and $locked -and $lightOn
    if ($nowReady -and !$ready -and !$finished) {
        'WINDOW OPEN: one short camera press now'
        if (!$Replay) { [System.Console]::Beep(880, 250) }
    }
    if (!$nowReady -and $ready) { 'WINDOW CLOSED' }
    $ready = $nowReady
    if ($line -match 'Sumire camera Home: down ') {
        $clickCount++
        $clickInWindow = $ready
        if ($ready) { $finished = $true }
        "camera down #$clickCount inWindow=$clickInWindow"
    }
    if ($line -match 'Sumire camera Home: up ') {
        "camera up #$clickCount stillInWindow=$ready"
    }
    if ($line -match 'Home usagePage:|EMU (down|eat up)|terminate with count:|perform(SinglePressUpActions|InitialButtonDownActions)|not unlocking|Received new UI lock state:|new expected trigger is:|Setting backlight factor:|Animating backlight to factor|OP2 Buttons: posted key .*kbd32|representsHomeButton: YES|Normal single press up|Received menu button single press|GR config: single press') {
        $line.Trim()
    }
}
