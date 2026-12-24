# build-windows.ps1 - build ModernFlurry.scr on Windows, and with -Test run the tests.
#
#   scripts\build-windows.ps1                  build ModernFlurry.scr (Release, x64)
#   scripts\build-windows.ps1 -Test            build everything and run the tests
#   scripts\build-windows.ps1 -BuildDir DIR    use DIR as the build directory
#
# If PowerShell refuses to run scripts on this machine, start it this way instead:
#   powershell -ExecutionPolicy Bypass -File scripts\build-windows.ps1 -Test
#
# The build directory defaults to build\ in the repository, the one docs/BUILD.md
# uses; it is in .gitignore. A directory that has been configured before is built as
# it is: the Visual Studio build re-runs CMake itself when CMakeLists.txt changes, and
# the directory keeps the generator and source path it was first configured with. A
# new directory is configured for Visual Studio 2022, x64.
#
# cmake and ctest come from PATH, or else from the Visual Studio installation that
# vswhere finds, so a plain PowerShell window works as well as a Developer prompt.
#
# Nothing is installed. To install the result, right-click ModernFlurry.scr and
# choose Install (docs/INSTALL.md). Commit first if the build is to be tested: the
# build label names the commit it was built from, with +dirty for uncommitted changes.
#
# The macOS counterpart is scripts/install-macos.sh. This one is written for Windows
# PowerShell 5.1 and kept to ASCII, because 5.1 reads a script that has no byte-order
# mark in the ANSI code page.

param(
    [switch]$Test,
    [string]$BuildDir = ''
)

function Fail([string]$Message) {
    Write-Host "ERROR: $Message" -ForegroundColor Red
    exit 1
}

# A native program that fails does not stop the script, so each exit code is checked.
function Invoke-Checked([string]$Exe, [string[]]$Arguments) {
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) {
        Fail "$(Split-Path -Leaf $Exe) failed with exit code $LASTEXITCODE."
    }
}

# The directory holding cmake.exe and ctest.exe: PATH first, then Visual Studio's copy.
function Find-CMakeBin {
    $onPath = Get-Command cmake.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($onPath) { return (Split-Path -Parent $onPath.Path) }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { return $null }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath |
        Select-Object -First 1
    if (-not $vs) { return $null }
    $bin = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
    if (Test-Path (Join-Path $bin 'cmake.exe')) { return $bin }
    return $null
}

if ($env:OS -ne 'Windows_NT') {
    Fail 'This script builds the Windows screensaver; on macOS use scripts/install-macos.sh.'
}

$Repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..') -ErrorAction Stop).Path
if ($BuildDir -eq '') {
    $BuildDir = Join-Path $Repo 'build'
} elseif (-not [System.IO.Path]::IsPathRooted($BuildDir)) {
    $BuildDir = Join-Path (Get-Location).Path $BuildDir
}

$bin = Find-CMakeBin
if (-not $bin) {
    Fail "cmake was not found on PATH or in a Visual Studio installation. Install Visual Studio 2022 with the 'Desktop development with C++' workload."
}
$cmake = Join-Path $bin 'cmake.exe'
$ctest = Join-Path $bin 'ctest.exe'
if (-not (Test-Path $ctest)) { Fail "ctest.exe is missing beside $cmake." }
Write-Host "==> CMake: $cmake"

# The commit being built, so a build made after a OneDrive sync can be checked.
if (Get-Command git.exe -ErrorAction SilentlyContinue) {
    $head = & git.exe -C $Repo log -1 --oneline
    if ($LASTEXITCODE -eq 0 -and $head) { Write-Host "==> HEAD: $head" }
}

if (Test-Path (Join-Path $BuildDir 'CMakeCache.txt')) {
    Write-Host "==> Using the existing build directory $BuildDir"
} else {
    Write-Host "==> Configuring $BuildDir (Visual Studio 2022, x64)"
    Invoke-Checked $cmake @('-B', $BuildDir, '-S', $Repo, '-G', 'Visual Studio 17 2022', '-A', 'x64')
}

if ($Test) {
    Write-Host '==> Building ModernFlurry.scr and the tests'
    Invoke-Checked $cmake @('--build', $BuildDir, '--config', 'Release', '--parallel')
    Write-Host '==> Running the tests'
    # --no-tests=error: a build directory configured with FLURRY_BUILD_TESTS=OFF has
    # no tests, and that must not read as a pass. --parallel: the tests are separate
    # single-threaded programs that write no files, so they run side by side, one per CPU.
    & $ctest --test-dir $BuildDir -C Release --output-on-failure --no-tests=error --parallel ([Environment]::ProcessorCount)
    if ($LASTEXITCODE -ne 0) { Fail "the tests did not all pass (ctest exit code $LASTEXITCODE)." }
} else {
    Write-Host '==> Building ModernFlurry.scr'
    Invoke-Checked $cmake @('--build', $BuildDir, '--config', 'Release', '--target', 'Flurry', '--parallel')
}

$scr = Join-Path $BuildDir 'Release\ModernFlurry.scr'
if (-not (Test-Path $scr)) { Fail "$scr was not produced." }
Write-Host "Built $scr"
Write-Host 'To install it, right-click it and choose Install (docs/INSTALL.md).'
