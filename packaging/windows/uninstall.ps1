# crossfade per-user uninstaller.
#
# Removes the installed program under %LOCALAPPDATA%\crossfade, the Start Menu
# shortcuts, the optional sign-in Run entry and the Apps & Features entry.
# User data under %APPDATA%\crossfade is kept by default; pass -PurgeData (or
# answer yes when prompted) to remove settings, library and caches too.

param([switch]$Silent, [switch]$PurgeData)

$ErrorActionPreference = "Stop"
$Root    = "$env:LOCALAPPDATA\crossfade"
$PyDir   = "$env:LOCALAPPDATA\Programs\crossfade-python"
$Config  = "$env:APPDATA\crossfade"
$StartMenu = "$env:APPDATA\Microsoft\Windows\Start Menu\Programs"
$RunKey  = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"
$AppKey  = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\crossfade"

if (-not $Silent -and $Host.Name -eq "ConsoleHost") {
    if (-not $PurgeData) {
        $answer = Read-Host "Also delete crossfade settings, library and caches in $Config? [y/N]"
        if ($answer -match '^(y|yes)$') {
            $PurgeData = $true
        }
    }
    $confirm = Read-Host "Uninstall crossfade? [Y/n]"
    if ($confirm -match '^(n|no)$') {
        exit 0
    }
}

Get-Process -Name crossfade,crossfade-align -ErrorAction SilentlyContinue |
    Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300

Remove-Item "$StartMenu\crossfade.lnk" -Force -ErrorAction SilentlyContinue
Remove-Item "$StartMenu\crossfade-login.lnk" -Force -ErrorAction SilentlyContinue
Remove-Item "$StartMenu\Uninstall crossfade.lnk" -Force -ErrorAction SilentlyContinue
Remove-ItemProperty -Path $RunKey -Name crossfade -ErrorAction SilentlyContinue
Remove-Item -Path $AppKey -Recurse -Force -ErrorAction SilentlyContinue

if (Test-Path $Root) {
    Remove-Item $Root -Recurse -Force -ErrorAction SilentlyContinue
    if (Test-Path $Root) {
        # A locked file (for example the running script itself) can block
        # removal; finish with a detached rmdir after this process exits.
        Start-Process -FilePath "cmd.exe" -WindowStyle Hidden -ArgumentList `
            "/c", "timeout /t 2 /nobreak >nul & rmdir /s /q `"$Root`"" `
            -ErrorAction SilentlyContinue | Out-Null
    }
}
if (Test-Path $PyDir) {
    Remove-Item $PyDir -Recurse -Force -ErrorAction SilentlyContinue
}
if ($PurgeData -and (Test-Path $Config)) {
    Remove-Item $Config -Recurse -Force -ErrorAction SilentlyContinue
}

if (-not $Silent -and $Host.Name -eq "ConsoleHost") {
    Write-Host ""
    Write-Host "crossfade was uninstalled." -ForegroundColor Green
    if (-not $PurgeData) {
        Write-Host "Your settings, library and caches were kept at $Config"
    }
    Read-Host "Press Enter to close" | Out-Null
}
