# Builds the plugin and packs release\FasterCompare-<version>-x64.zip, with its SHA-256 next to it.
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..").Path
$version = [regex]::Match((Get-Content "$root\src\plugin\version.h" -Raw), 'VERSION_TEXT "([\d.]+)"').Groups[1].Value
$dll = "$root\build\FasterCompare.dll"
$started = Get-Date
& "$PSScriptRoot\build.ps1" | Out-Null
if ((Get-Item $dll).LastWriteTime -lt $started) { throw 'the build left an old DLL' }
$info = (Get-Item $dll).VersionInfo
if ($info.FileVersion -ne $version -or "$($info.FileMajorPart).$($info.FileMinorPart).$($info.FileBuildPart)" -ne $version) { throw "the DLL says version $($info.FileVersion), version.h says $version" }

$bytes = [IO.File]::ReadAllBytes($dll)
foreach ($text in [Text.Encoding]::ASCII.GetString($bytes), [Text.Encoding]::Unicode.GetString($bytes)) {
	if ($text.IndexOf($root, [StringComparison]::OrdinalIgnoreCase) -ge 0 -or $text.IndexOf($env:USERPROFILE, [StringComparison]::OrdinalIgnoreCase) -ge 0) { throw "the DLL contains a path of this computer" }
}

$out = "$root\release"; $stage = "$out\stage"
if (Test-Path $stage) { Remove-Item $stage -Recurse }
New-Item -ItemType Directory -Force $stage | Out-Null
Copy-Item $dll $stage # at the top of the ZIP, as Notepad++'s plugin list requires
Copy-Item "$root\LICENSE" "$stage\LICENSE.txt"
Copy-Item "$root\third_party\boost_regex\LICENSE_1_0.txt" "$stage\LICENSE-Boost.txt"
Copy-Item "$root\README.md" $stage
$zip = "$out\FasterCompare-$version-x64.zip"
Compress-Archive "$stage\*" $zip -Force
Remove-Item $stage -Recurse
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
[IO.File]::WriteAllText("$zip.sha256", "$hash  $(Split-Path $zip -Leaf)`n") # a plain newline, or sha256sum cannot read it
"$zip"
"SHA-256 $hash"
