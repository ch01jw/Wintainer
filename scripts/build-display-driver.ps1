<#
.SYNOPSIS
  Wintainer Display(IddCx 가상 디스플레이 드라이버, src/guest/WintainerDisplay)를 빌드한다(D-20261110-02).
.DESCRIPTION
  드라이버 헤더·라이브러리는 WDK NuGet 패키지(Microsoft.Windows.WDK.x64)를 풀어 둔 폴더에서 가져온다(호스트에 WDK를
  설치하지 않는다). 컴파일러는 제품 빌드와 같은 MSVC(vswhere), CRT는 정적(/MT)이다: VM 이미지에는 VC 런타임이 없다.
  결과: <Output>\WintainerDisplay.dll. 서명은 하지 않는다 - VM 안에서 WintainerDisplay.exe가 일회용 인증서로 한다.
.EXAMPLE
  .\scripts\build-display-driver.ps1
#>
[CmdletBinding()]
param(
    [string]$Wdk,
    [string]$Output
)
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path $PSScriptRoot -Parent
if (-not $Wdk) { $Wdk = Join-Path $projectRoot 'tmp\wdk\10.0.26100.6584\c' }
if (-not $Output) { $Output = Join-Path $projectRoot 'tmp\build\display' }
$umdf = '2.25'; $iddcx = '1.2'; $sdk = '10.0.26100.0'
foreach ($p in "$Wdk\Include\wdf\umdf\$umdf\wdf.h", "$Wdk\Include\$sdk\um\iddcx\$iddcx\IddCx.h", "$Wdk\Lib\wdf\umdf\x64\$umdf\WdfDriverStubUm.lib",
               "$Wdk\Lib\$sdk\um\x64\iddcx\$iddcx\iddcxstub.lib") {
    if (-not (Test-Path -LiteralPath $p)) { throw "WDK 파일이 없습니다: $p (WDK NuGet 패키지를 tmp\wdk 아래에 푸세요)" }
}
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'MSVC Build Tools not found' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
New-Item -ItemType Directory -Force -Path $Output | Out-Null
$src = Join-Path $projectRoot 'src\guest\WintainerDisplay'
$obj = Join-Path $Output 'obj'
New-Item -ItemType Directory -Force -Path $obj | Out-Null
$defines = '/DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DUMDF_VERSION_MAJOR=2 /DUMDF_VERSION_MINOR=25 /DIDDCX_VERSION_MAJOR=1 /DIDDCX_VERSION_MINOR=2'
$includes = "/I`"$src`" /external:W0 /external:I`"$Wdk\Include\wdf\umdf\$umdf`" /external:I`"$Wdk\Include\$sdk\um\iddcx\$iddcx`""
$cl = "cl /nologo /c /std:c++20 /EHsc /O2 /MT /W4 /WX /permissive- /Zc:__cplusplus /guard:cf /Qspectre- $defines $includes /Fo`"$obj\\`" `"$src\driver.cpp`""
$link = "link /nologo /DLL /OUT:`"$Output\WintainerDisplay.dll`" /SUBSYSTEM:WINDOWS /DYNAMICBASE /NXCOMPAT /GUARD:CF /Brepro " +
        "`"$obj\driver.obj`" `"$Wdk\Lib\wdf\umdf\x64\$umdf\WdfDriverStubUm.lib`" `"$Wdk\Lib\$sdk\um\x64\iddcx\$iddcx\iddcxstub.lib`" " +
        "d3d11.lib dxgi.lib avrt.lib advapi32.lib ntdll.lib"
$cmd = "call `"$vcvars`" >nul && $cl && $link"
& cmd.exe /c $cmd
if ($LASTEXITCODE -ne 0) { throw "드라이버 빌드 실패($LASTEXITCODE)" }
Copy-Item -LiteralPath (Join-Path $src 'WintainerDisplay.inf') -Destination $Output -Force
$hash = (Get-FileHash -LiteralPath (Join-Path $Output 'WintainerDisplay.dll') -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host "Wintainer Display: $Output\WintainerDisplay.dll sha256 $hash"
