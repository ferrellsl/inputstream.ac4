# Builds the add-on and dist\inputstream.ac4-<version>.zip for 64-bit Windows.
# Needs Visual Studio 2022 (C++), CMake, Git, and MSYS2 with make.
param([string]$Msys2 = 'C:\msys64')
$ErrorActionPreference = 'Stop'
$ffmpegCommit = '6f15ff6045'          # FFmpeg master that the patches apply to
$kodiTag = '21.3-Omega'

$work = "$PSScriptRoot\work"; $dist = "$PSScriptRoot\dist"
New-Item -ItemType Directory -Force $work, $dist | Out-Null
function Test-Exit($what) { if ($LASTEXITCODE -ne 0) { throw "$what failed" } }

if (-not (Test-Path "$work\kodi")) {
    git clone -q --depth 1 --branch $kodiTag --filter=blob:none --sparse https://github.com/xbmc/xbmc "$work\kodi"; Test-Exit 'Getting Kodi'
    git -C "$work\kodi" sparse-checkout set xbmc/addons/kodi-dev-kit/include; Test-Exit 'Getting the Kodi headers'
}
if (-not (Test-Path "$work\ffmpeg-src")) {
    git clone -q -c core.autocrlf=false --filter=blob:none --no-checkout https://github.com/FFmpeg/FFmpeg "$work\ffmpeg-src"; Test-Exit 'Getting FFmpeg'
    git -C "$work\ffmpeg-src" checkout -q $ffmpegCommit; Test-Exit 'Checking out FFmpeg'
    Get-ChildItem "$PSScriptRoot\ffmpeg\*.patch" | Sort-Object Name | ForEach-Object {
        git -C "$work\ffmpeg-src" apply $_.FullName; Test-Exit "Applying $($_.Name)"
    }
}

# the environment of the Visual Studio x64 compiler
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -version '[17,18)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio 2022 with C++ was not found' }
cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul 2>nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($Matches[1])" $Matches[2] }
}

if (-not (Test-Path "$work\ffmpeg\lib\avcodec.lib")) {
    $env:MSYS2_PATH_TYPE = 'inherit'; $env:CHERE_INVOKING = '1'
    & "$Msys2\usr\bin\bash.exe" -l "$PSScriptRoot/ffmpeg/build.sh".Replace('\', '/') "$work\ffmpeg-src" "$work\ffmpeg-build" "$work\ffmpeg"
    Test-Exit 'Building FFmpeg'
}

cmake -S $PSScriptRoot -B "$work\build" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DKODI_INCLUDE_DIR=$work/kodi/xbmc/addons/kodi-dev-kit/include" "-DFFMPEG_DIR=$work/ffmpeg"
Test-Exit 'CMake'
cmake --build "$work\build"; Test-Exit 'Building the add-on'

$version = ([xml](Get-Content -Raw "$PSScriptRoot\inputstream.ac4\addon.xml")).addon.version
$stage = "$work\stage"; Remove-Item -Recurse -Force $stage -ErrorAction SilentlyContinue
New-Item -ItemType Directory "$stage\inputstream.ac4" | Out-Null
Copy-Item "$PSScriptRoot\inputstream.ac4\addon.xml", "$work\build\inputstream.ac4.dll" "$stage\inputstream.ac4"
Copy-Item "$PSScriptRoot\LICENSE" "$stage\inputstream.ac4\LICENSE.txt"
$zip = "$dist\inputstream.ac4-$version-windows-x64.zip"; Remove-Item $zip -ErrorAction SilentlyContinue
& "$env:SystemRoot\System32\tar.exe" -a -c -f $zip -C $stage inputstream.ac4; Test-Exit 'Packing'
"Done: $zip"
