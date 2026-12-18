param(
    [switch]$OnlyBridge,
    [string]$ViseSdkInclude = ''
)
$ErrorActionPreference = 'Stop'

$Root = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $Root 'build'
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

$vcvarsCandidates = @(
    'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
)
$vcvars = $vcvarsCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $vcvars) {
    throw "Visual Studio 2022 vcvars64.bat not found. Install VS 2022 C++ x64 build tools."
}

if ([string]::IsNullOrWhiteSpace($ViseSdkInclude)) {
    $sdkCand = Join-Path $Root 'deps\vise\sdk\VISE-Offline-Luau-0.1.0-windows-x64\include'
    if (Test-Path $sdkCand) { $ViseSdkInclude = $sdkCand }
}

$batPath = Join-Path $BuildDir 'compile_step.bat'
$lines = @(
    '@echo off',
    "call `"$vcvars`" >nul",
    'if errorlevel 1 exit /b 1',
    'echo === Building source_movement_test.exe ===',
    "cl.exe /nologo /std:c++20 /O2 /EHsc /W3 /Fe:`"$BuildDir\source_movement_test.exe`" /Fo:`"$BuildDir\source_movement_test.obj`" `"$Root\src\tests\source_movement_test.cpp`"",
    'if errorlevel 1 exit /b 2',
    'echo === Building hl2-bridge.exe ===',
    "cl.exe /nologo /std:c++20 /O2 /EHsc /W3 /DUNICODE /D_UNICODE /Fe:`"$BuildDir\hl2-bridge.exe`" /Fo:`"$BuildDir\hl2_bridge.obj`" `"$Root\src\hl2_bridge\main.cpp`"",
    'if errorlevel 1 exit /b 3'
)

if (-not $OnlyBridge -and (Test-Path "$Root\src\gta6_plugin\gta6_hl2_plugin.cpp")) {
    if ([string]::IsNullOrWhiteSpace($ViseSdkInclude) -or -not (Test-Path $ViseSdkInclude)) {
        Write-Warning "VISE SDK headers not found. Pass -ViseSdkInclude <path-to-vise-include> to build gta6-hl2-mashup.asi."
    } else {
        $lines += @(
            'echo === Building gta6-hl2-mashup.asi ===',
            "cl.exe /nologo /std:c++20 /O2 /EHsc /W3 /LD /DUNICODE /D_UNICODE /I`"$ViseSdkInclude`" /Fe:`"$BuildDir\gta6-hl2-mashup.asi`" /Fo:`"$BuildDir\gta6_hl2_plugin.obj`" `"$Root\src\gta6_plugin\gta6_hl2_plugin.cpp`" user32.lib",
            'if errorlevel 1 exit /b 4'
        )
    }
}

$lines += 'echo === BUILD OK ==='
[System.IO.File]::WriteAllText($batPath, ($lines -join "`r`n") + "`r`n", [System.Text.ASCIIEncoding]::new())

cmd.exe /c $batPath
if ($LASTEXITCODE -ne 0) {
    throw "Build failed with code $LASTEXITCODE"
}
