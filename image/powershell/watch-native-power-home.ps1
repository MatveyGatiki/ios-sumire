param(
    [Parameter(Mandatory)][string]$Log,
    [switch]$Replay
)
$ErrorActionPreference = 'Stop'
if (!$Replay -and (Get-Item -LiteralPath $Log).Length -gt 0) {
    throw 'Start the live monitor before boot, or use -Replay.'
}

$locked = $false
$stage = 'wait for sleep'
$powerReleased = $false
$unblanked = $false
$lit = $false
$cameraDown = $false
Get-Content -LiteralPath $Log -Wait:(!$Replay) | ForEach-Object {
    $line = $_
    if ($line -match 'Received new UI lock state: state=UI (unlocked|locked)') {
        $locked = $Matches[1] -eq 'locked'
        if (!$locked) { $stage = 'unlocked' }
        $line.Trim()
    }
    if ($line -match 'backboardd\| Setting backlight factor:([\d.]+)') {
        $lit = [double]::Parse($Matches[1], [cultureinfo]::InvariantCulture) -gt 0
        if (!$lit -and $locked -and $stage -in @('wait for sleep', 'press home')) {
            $stage = 'press power'
            $unblanked = $false
            $powerReleased = $false
            $cameraDown = $false
            'DISPLAY ASLEEP: one short side Power press.'
            if (!$Replay) { [Console]::Beep(550, 250) }
        }
        if ($lit -and $stage -eq 'press power') { $stage = 'wait for sleep' }
    }
    if ($line -match 'OP2 Buttons: posted key 0x30 DOWN' -and $stage -eq 'press power') {
        $stage = 'wait for wake'
    }
    if ($stage -eq 'wait for wake') {
        if ($line -match 'OP2 Buttons: posted key 0x30 UP') { $powerReleased = $true }
        if ($line -match 'SpringBoard\| Got notification that a deferred screen unblank has completed') {
            $unblanked = $true
        }
        if ($powerReleased -and $unblanked -and $lit -and $locked) {
            $stage = 'press home'
            'DISPLAY AWAKE: one short full camera press.'
            if (!$Replay) { [Console]::Beep(1100, 250) }
        }
    }
    if ($stage -eq 'press home' -and $line -match 'Sumire camera Home: down ') {
        $cameraDown = $true
    }
    if ($cameraDown -and $line -match 'Sumire camera Home: up ') {
        $cameraDown = $false
        $stage = 'observe'
    }
    if ($line -match 'OP2 Buttons: posted key|Home usagePage:|usage:0x30 |Normal single press up|perform(InitialButtonDown|SinglePressUp)Actions result:|Received menu button single press|\[UIUnlock\]|passcode.*(presented|visible)|representsHomeButton: YES') {
        $line.Trim()
    }
}
