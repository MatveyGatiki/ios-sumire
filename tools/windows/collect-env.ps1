# Собирает сведения об окружении для порта sumire. Только чтение: ничего не меняет.
# Запуск:  powershell -ExecutionPolicy Bypass -File .\collect-env.ps1
# Результат: sumire-port\_env-report.txt (UTF-8), его читает агент.

$ErrorActionPreference = 'SilentlyContinue'
$root  = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$out   = Join-Path $root '_env-report.txt'
$lines = New-Object 'System.Collections.Generic.List[string]'

function Section([string]$name, [scriptblock]$body) {
    $lines.Add('')
    $lines.Add("===== $name =====")
    try {
        $text = (& $body) 2>&1 | Out-String
        $lines.Add($text.TrimEnd())
    } catch {
        $lines.Add("ERROR: $($_.Exception.Message)")
    }
}

Section 'host' {
    "computer : $env:COMPUTERNAME"
    "user     : $env:USERNAME"
    "os       : $([Environment]::OSVersion.VersionString)"
    "powershell: $($PSVersionTable.PSVersion)"
}

Section 'git' {
    "version : $(git --version)"
    "name    : $(git config --get user.name)"
    "email   : $(git config --get user.email)"
}

Section 'wsl-list' {
    wsl -l -v
}

Section 'wsl-home' {
    wsl -e sh -c 'echo HOME=$HOME; echo ---; ls -ld ~/xnu-work 2>&1; echo ---; du -sh ~/xnu-work 2>/dev/null; echo ---; ls ~/xnu-work 2>/dev/null | head -40'
}

Section 'wsl-unc' {
    "| \\wsl.localhost |"
    Get-ChildItem '\\wsl.localhost' | Select-Object -ExpandProperty Name
    "| \\wsl$ |"
    Get-ChildItem '\\wsl$' | Select-Object -ExpandProperty Name
}

Section 'adb' {
    $adb = Get-Command adb -ErrorAction SilentlyContinue
    if (-not $adb) { "adb: not on PATH" } else {
        "adb     : $($adb.Source)"
        (adb version 2>&1 | Select-Object -First 2)
        "devices :"
        adb devices -l
    }
}

Section 'usb-sony' {
    Get-PnpDevice -PresentOnly |
        Where-Object { $_.FriendlyName -match 'Sony|Xperia|ADB|Android|Fastboot' } |
        Select-Object Status, Class, FriendlyName, InstanceId | Format-Table -AutoSize
}

Section 'disk' {
    Get-PSDrive -PSProvider FileSystem |
        Select-Object Name,
            @{n='FreeGB'; e={[math]::Round($_.Free / 1GB, 1)}},
            @{n='UsedGB'; e={[math]::Round($_.Used / 1GB, 1)}} |
        Format-Table -AutoSize
}

Section 'repo' {
    Push-Location $root
    "branch  : $(git branch --show-current)"
    "remote  :"
    git remote -v
    "status  :"
    git status --short
    "log     :"
    git log --oneline -3
    Pop-Location
}

Set-Content -LiteralPath $out -Value ($lines -join "`r`n") -Encoding UTF8
Write-Host "Report written to: $out"
