<#
.SYNOPSIS
  Wintainer Display 드라이버(src/guest/WintainerDisplay) 빌드에 쓰는 WDK를 NuGet 패키지로 tmp\wdk 에 받는다(D-20261110-02).
.DESCRIPTION
  호스트에 WDK를 설치하지 않는다. Microsoft.Windows.WDK.x64 패키지(라이선스 동의가 필요한 Microsoft 패키지)를
  nuget.org에서 받아 SHA-256을 확인한 뒤 tmp\wdk\<버전> 에 푼다. build-dbi.ps1이 tmp\wdk\<버전>\c 를 찾으면
  CMake에 DBI_WDK_DIR로 넘겨 드라이버와 WintainerDisplay.exe를 함께 빌드한다. 없으면 그 둘만 빼고 빌드한다.
.EXAMPLE
  .\scripts\fetch-wdk.ps1
#>
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path $PSScriptRoot -Parent
$version = '10.0.26100.6584'
$sha256 = 'C393D03DFB640B5C92F546B32F6770EF68CD3AAF691956E7D66D8E2C28A1B55E'
$target = Join-Path $projectRoot "tmp\wdk\$version"
if (Test-Path -LiteralPath (Join-Path $target 'c\Include\wdf\umdf\2.25\wdf.h')) { Write-Host "이미 있습니다: $target"; return }
$download = Join-Path $projectRoot 'tmp\wdk\download'
New-Item -ItemType Directory -Force -Path $download | Out-Null
$package = Join-Path $download "microsoft.windows.wdk.x64.$version.nupkg"
if (-not (Test-Path -LiteralPath $package)) {
    $url = "https://api.nuget.org/v3-flatcontainer/microsoft.windows.wdk.x64/$version/microsoft.windows.wdk.x64.$version.nupkg"
    Write-Host "받는 중(약 106 MB): $url"
    Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile "$package.part"
    Move-Item -LiteralPath "$package.part" -Destination $package
}
$actual = (Get-FileHash -LiteralPath $package -Algorithm SHA256).Hash
if ($actual -ne $sha256) {
    Remove-Item -LiteralPath $package -Force
    throw "WDK 패키지의 SHA-256이 다릅니다(받은 것 $actual, 고정값 $sha256). 지웠습니다."
}
$zip = "$package.zip"
Copy-Item -LiteralPath $package -Destination $zip -Force
try { Expand-Archive -LiteralPath $zip -DestinationPath $target -Force } finally { Remove-Item -LiteralPath $zip -Force -ErrorAction SilentlyContinue }
Write-Host "WDK $version : $target\c (build-dbi.ps1이 자동으로 씁니다)"
