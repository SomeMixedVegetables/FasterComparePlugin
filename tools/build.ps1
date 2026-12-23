# Builds FasterCompare.dll (plugin), FasterCompareBench.dll (same, with stage timers), gen.exe and fcmp.exe. Pass -ComparePlus <checkout> to include its algorithm as "--algo cp".
param([string]$Out = "$PSScriptRoot\..\build", [string]$ComparePlus)
$ErrorActionPreference = 'Stop'
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
New-Item -ItemType Directory -Force $Out | Out-Null
$root = (Resolve-Path "$PSScriptRoot\..").Path
$cp = if ($ComparePlus) { "/DWITH_COMPAREPLUS /DMULTITHREAD /I`"$ComparePlus\src\Engine`"" }
$bat = Join-Path $Out 'build.cmd'
@"
@echo off
call "$vs\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
cd /d "%~dp0"
set F=/nologo /O2 /std:c++20 /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS
cl %F% "$root\bench\gen.cpp" /Fe:gen.exe || exit /b 1
cl %F% $cp "$root\tools\fcmp.cpp" /Fe:fcmp.exe || exit /b 1
rc /nologo /fo plugin.res "$root\src\plugin\plugin.rc" || exit /b 1
set P=%F% /d1trimfile:"$root\\" /bigobj /LD /DUNICODE /D_UNICODE /DBOOST_REGEX_STANDALONE /I"$root\third_party\npp" /I"$root\third_party\boost_regex\include" "$root\src\plugin\plugin.cpp" plugin.res
cl %P% /Fo:plugin.obj /Fe:FasterCompare.dll /link user32.lib gdi32.lib uxtheme.lib || exit /b 1
cl %P% /DFASTCMP_BENCH /Fo:pluginbench.obj /Fe:FasterCompareBench.dll /link user32.lib gdi32.lib uxtheme.lib || exit /b 1
"@ | Set-Content -Encoding ascii $bat
cmd /c "`"$bat`"" | Tee-Object -Variable log
if ($LASTEXITCODE) { $log | Select-String "error" | Out-Host }
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
