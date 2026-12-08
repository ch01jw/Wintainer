[CmdletBinding()]
# -Configuration Release builds the optimized programs into tmp\build\windows-x64-release (what a release package is
# made from: package-wintainer.ps1 -Build that folder). The default stays the Debug build every other script uses.
param([switch]$SkipTests, [switch]$Fresh, [ValidateSet('Debug', 'Release')][string]$Configuration = 'Debug')
$ErrorActionPreference = 'Stop'
$projectRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$toolTemp = Join-Path $projectRoot 'tmp\build-tool-temp'
New-Item -ItemType Directory -Path $toolTemp -Force | Out-Null
$env:TEMP = $toolTemp
$env:TMP = $toolTemp
$env:PYTHONDONTWRITEBYTECODE = '1'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$installation = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or -not $installation) { throw 'MSVC Build Tools not found' }
$installation = ($installation | Select-Object -First 1).Trim()
Import-Module (Join-Path $installation 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $installation -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$env:VSLANG = '1033'
$cmakeRoot = Join-Path $installation 'Common7\IDE\CommonExtensions\Microsoft\CMake'
$cmake = Join-Path $cmakeRoot 'CMake\bin\cmake.exe'
$ctest = Join-Path $cmakeRoot 'CMake\bin\ctest.exe'
$env:PATH = (Join-Path $cmakeRoot 'Ninja') + ';' + $env:PATH
Push-Location -LiteralPath $projectRoot
$previousEncoding = [Console]::OutputEncoding
try {
    # Keep cl /showIncludes and CMake's prefix detection on the same code page.
    [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
    & chcp.com 65001 | Out-Null
    $preset = if ($Configuration -eq 'Release') { 'windows-x64-release' } else { 'windows-x64-debug' }
    $configureArgs = @('--preset', $preset)
    if ($Fresh) { $configureArgs += '--fresh' }
    # Wintainer Display (D-20261110-02): the driver builds only with the WDK's headers and libraries, taken from the
    # Microsoft.Windows.WDK.x64 NuGet package unpacked under tmp\wdk (nothing is installed on this PC). Without it the
    # rest builds as before and the agent payload goes without the display driver.
    $wdk = Join-Path $projectRoot 'tmp\wdk\10.0.26100.6584\c'
    if (Test-Path -LiteralPath (Join-Path $wdk 'Include\wdf\umdf\2.25\wdf.h')) { $configureArgs += "-DDBI_WDK_DIR=$wdk" }
    else { Write-Warning "WDK NuGet not found at $wdk - building without the Wintainer Display driver (get it with .\scripts\fetch-wdk.ps1)" }
    & $cmake @configureArgs
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed: $LASTEXITCODE" }
    $buildArgs = @('--build', '--preset', $preset, '--parallel', '4')
    if ($Fresh) { $buildArgs += '--clean-first' }
    & $cmake @buildArgs
    if ($LASTEXITCODE -ne 0) { throw "Build failed: $LASTEXITCODE" }
    if (-not $SkipTests) {
        & $ctest --preset $preset
        if ($LASTEXITCODE -ne 0) { throw "Tests failed: $LASTEXITCODE" }
    }
} finally {
    [Console]::OutputEncoding = $previousEncoding
    Pop-Location
}
