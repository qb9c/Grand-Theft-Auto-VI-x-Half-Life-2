$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
$CfgPath = Join-Path $Root 'config.json'

Get-Process -Name 'hl2-bridge','hl2' -ErrorAction SilentlyContinue | ForEach-Object {
    Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
}

if (Test-Path $CfgPath) {
    $cfg = Get-Content $CfgPath -Raw | ConvertFrom-Json
    $plugin = Join-Path $cfg.vodka_dir 'plugins\gta6-hl2-mashup.asi'
    if (Test-Path $plugin) {
        Remove-Item $plugin -Force
        Write-Host "[OK] Removed $plugin" -ForegroundColor Green
    }
    if (Test-Path $cfg.stage_hl2) {
        $ans = Read-Host "Also delete stripped HL2 stage folder '$($cfg.stage_hl2)' (~2.3 GB)? (y/N)"
        if ($ans -eq 'y' -or $ans -eq 'Y') {
            Remove-Item $cfg.stage_hl2 -Recurse -Force
            Write-Host "[OK] Removed $($cfg.stage_hl2)" -ForegroundColor Green
        }
    }
    Remove-Item $CfgPath -Force
} else {
    Write-Host "No config.json found; nothing installed to remove."
}
Write-Host "Uninstall complete." -ForegroundColor Yellow
