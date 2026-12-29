<#
.SYNOPSIS
  Wintainer 배포 묶음을 만든다(D-20261029-04). 빌드 결과물, 게스트 파일, 프로파일·계약, 실행기를 한 폴더로 모은다.
.DESCRIPTION
  호스트에는 아무것도 설치하지 않는다. 결과는 tmp\dist\Wintainer-<시각> 폴더 하나다.
    dbictl.exe, DbiView.exe, wintainer-gui.exe, GuestControl.exe   호스트 쪽 실행 파일(wintainer-gui.exe = 모아 보기, 빌드의 Wintainer.exe;
                                                    이름을 바꿔 cmd.exe의 wintainer 가 wintainer.cmd 로 가게 한다)
    WorkspaceAgent.exe, WorkspaceSession.exe, GuiProbe.exe   VM 시작 때 붙는 게스트 페이로드
    DbiBoot.exe                                     레이어에 들어가는 부트스트랩(빌드당 레이어 1개)
    profiles\, contracts\                           호스트 빌드 프로파일과 실행 계약
    wintainer.ps1, wintainer.cmd                        도커식 명령줄(scripts\wintainer.ps1; .cmd는 cmd.exe용)
    wintainer-core.ps1                                실행기(scripts\dbi-workspace.ps1과 같은 내용; 모아 보기도 이것을 부른다)
    wintainer.json                                    작업 환경 위치(root). 같은 root를 써야 기본 이미지를 재사용한다
    manifest.json                                   파일 해시, 레이어 지문, 페이로드 해시, 빌드 정보
    README.txt                                      사용법
  DbiBoot.exe는 레이어에 들어가는 유일한 제품 파일이라 바뀌면 모든 PC가 다음 start에서 새 레이어를 만든다.
  그래서 scripts\layer-inputs.json의 고정값과 다르면 묶음을 만들지 않는다. 의도한 변경이면 고정값과 이유를 고치고,
  레이어가 아직 없는 PC에서 쓸 묶음(다른 MSVC로 빌드한 새 저장소 등)과 실험용 묶음은 -NewLayer 로 이번 한 번
  허용한다(manifest에 dbiboot_pinned=false로 남는다).
.EXAMPLE
  .\scripts\package-wintainer.ps1
  .\scripts\package-wintainer.ps1 -Root D:\Wintainer\root
#>
[CmdletBinding()]
param(
    [string]$Build,
    [string]$Output,
    [string]$Root,
    # Also writes <Output>.zip and <Output>.zip.sha256 (a release to hand out).
    [switch]$Zip,
    # Allows a DbiBoot.exe other than the pinned one for this package (a lab package): every PC that runs it
    # prepares a new layer.
    [switch]$NewLayer
)
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path $PSScriptRoot -Parent
if (-not $Build) { $Build = Join-Path $projectRoot 'tmp\build\windows-x64-debug' }
if (-not $Output) { $Output = Join-Path $projectRoot ('tmp\dist\Wintainer-{0:yyyyMMdd-HHmmss}' -f (Get-Date)) }
if (-not $Root) { $Root = Join-Path $projectRoot 'tmp\l0-product-b' }
if (Test-Path -LiteralPath $Output) { throw "출력 폴더가 이미 있습니다(덮어쓰지 않음): $Output" }

$files = 'dbictl.exe', 'DbiView.exe', 'Wintainer.exe', 'GuestControl.exe', 'WorkspaceAgent.exe', 'WorkspaceSession.exe', 'GuiProbe.exe', 'DbiBoot.exe'
foreach ($f in $files) { if (-not (Test-Path -LiteralPath (Join-Path $Build $f))) { throw "빌드 결과물이 없습니다: $f (먼저 .\scripts\build-dbi.ps1)" } }
# Wintainer Display (D-20261110-02): the VM's virtual monitor for --resolution. Built only with the WDK NuGet package
# (build-dbi.ps1); dbictl puts the pair into the agent payload when both sit next to it (guest_payload.hpp).
$display = 'WintainerDisplay.exe', 'WintainerDisplay.dll'
$displayFound = @($display | Where-Object { Test-Path -LiteralPath (Join-Path $Build $_) })
if ($displayFound.Count -eq 2) { $files += $display }
else { Write-Warning "Wintainer Display가 빌드에 없습니다(WDK NuGet 없이 빌드됨): 이 묶음에서는 --resolution(VM 안 가상 모니터)을 쓸 수 없습니다" }
foreach ($d in 'profiles', 'contracts') { if (-not (Test-Path -LiteralPath (Join-Path $projectRoot $d))) { throw "폴더가 없습니다: $d" } }
# The layer's only product file (D-20261103-01 review): checked before anything is written.
$pinPath = Join-Path $PSScriptRoot 'layer-inputs.json'
$pin = try { Get-Content -LiteralPath $pinPath -Raw -Encoding UTF8 | ConvertFrom-Json } catch { throw "레이어 입력 고정값을 읽지 못했습니다: $pinPath" }
if ($pin.kind -ne 'wintainer.layer-inputs-pin' -or [string]$pin.dbiboot_sha256 -notmatch '^[0-9a-f]{64}$') { throw "레이어 입력 고정값 형식이 아닙니다: $pinPath" }
$dbiboot = (Get-FileHash -LiteralPath (Join-Path $Build 'DbiBoot.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
$dbibootPinned = $dbiboot -eq $pin.dbiboot_sha256
if (-not $dbibootPinned) {
    # The compiler this build used (CMakeCache.txt) against the one the pin was made with: the usual cause on another PC.
    $builtWith = try { $m = Select-String -LiteralPath (Join-Path $Build 'CMakeCache.txt') -Pattern '^CMAKE_CXX_COMPILER:FILEPATH=.*/MSVC/([0-9.]+)/' | Select-Object -First 1; if ($m) { $m.Matches[0].Groups[1].Value } } catch { $null }
    $compilers = if ($builtWith -or $pin.msvc) { " 이 빌드의 MSVC $(if ($builtWith) { $builtWith } else { '알 수 없음' }), 고정값의 MSVC $(if ($pin.msvc) { $pin.msvc } else { '기록 없음' })." } else { '' }
    $what = "DbiBoot.exe가 고정값과 다릅니다(빌드 $dbiboot, 고정 $($pin.dbiboot_sha256)).$compilers 이 묶음을 쓰는 모든 PC가 다음 start에서 새 레이어를 만듭니다."
    if (-not $NewLayer) {
        throw ("$what 소스를 바꾸지 않았다면 MSVC 버전이 다르거나 빌드 경로가 다른 것이 원인입니다. " +
               "이 묶음을 Wintainer 레이어가 아직 없는 PC(새로 받은 저장소 등)에서 쓴다면 어차피 그 PC에 레이어를 새로 만들므로 -NewLayer 로 만들면 됩니다. " +
               "이미 레이어를 쓰는 PC에 줄 묶음이고 의도한 변경이면 $pinPath 의 dbiboot_sha256·msvc와 이유를 고친 뒤 다시 만드세요.")
    }
    Write-Warning "$what (-NewLayer: 이번 묶음만 허용)"
}
# The licence texts THIRD-PARTY-NOTICES.txt is made of (below): looked for before anything is written.
$jsonLicense = Join-Path $projectRoot 'third_party\licenses\nlohmann-json-MIT.txt'
$displayLicense = Join-Path $projectRoot 'src\guest\WintainerDisplay\LICENSE-MSPL.txt'
foreach ($f in @($jsonLicense) + $(if ($displayFound.Count -eq 2) { @($displayLicense) } else { @() })) {
    if (-not (Test-Path -LiteralPath $f -PathType Leaf)) { throw "라이선스 고지에 넣을 파일이 없습니다: $f" }
}

New-Item -ItemType Directory -Path $Output | Out-Null
foreach ($f in $files) { Copy-Item -LiteralPath (Join-Path $Build $f) -Destination (Join-Path $Output $(if ($f -eq 'Wintainer.exe') { 'wintainer-gui.exe' } else { $f })) }
# The pin describes the file that was packaged, not one the build folder held a moment earlier.
$copied = (Get-FileHash -LiteralPath (Join-Path $Output 'DbiBoot.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
if ($copied -ne $dbiboot) { throw "빌드 폴더의 DbiBoot.exe가 묶는 동안 바뀌었습니다(확인 $dbiboot, 복사본 $copied). 빌드가 끝난 뒤 다시 만드세요: $Output" }
foreach ($d in 'profiles', 'contracts') {
    New-Item -ItemType Directory -Path (Join-Path $Output $d) | Out-Null
    Get-ChildItem -LiteralPath (Join-Path $projectRoot $d) -File | Where-Object { $_.Extension -in '.json', '.md' } |
        ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $Output "$d\$($_.Name)") }
}
# The command line (docker-style, scripts\wintainer.ps1) in front of the launcher it hands work to (wintainer-core.ps1).
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'dbi-workspace.ps1') -Destination (Join-Path $Output 'wintainer-core.ps1')
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'wintainer.ps1') -Destination (Join-Path $Output 'wintainer.ps1')
# cmd.exe: wintainer ps (ASCII only: cmd reads a batch file in the console code page).
[IO.File]::WriteAllText((Join-Path $Output 'wintainer.cmd'),
    "@echo off`r`npowershell.exe -NoProfile -ExecutionPolicy Bypass -File `"%~dp0wintainer.ps1`" %*`r`nexit /b %ERRORLEVEL%`r`n",
    (New-Object Text.ASCIIEncoding))
[IO.File]::WriteAllText((Join-Path $Output 'wintainer.json'),
    (@{ product = 'Wintainer'; root = $Root } | ConvertTo-Json), (New-Object Text.UTF8Encoding($false)))
# The MCP server (2026-12-03): an AI tool starts it as a stdio server; it runs wintainer.ps1 next to it.
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'wintainer-mcp.ps1') -Destination (Join-Path $Output 'wintainer-mcp.ps1')
# Optional application recipes are scripts and pinned dependency metadata only. No Epic or network-helper binary
# is redistributed; the UEFN recipe downloads its verified helper on request and runs it inside the guest only.
Copy-Item -LiteralPath (Join-Path $projectRoot 'apps') -Destination (Join-Path $Output 'apps') -Recurse
[IO.File]::WriteAllText((Join-Path $Output 'wintainer-mcp.cmd'),
    "@echo off`r`npowershell.exe -NoProfile -ExecutionPolicy Bypass -File `"%~dp0wintainer-mcp.ps1`" %*`r`nexit /b %ERRORLEVEL%`r`n",
    (New-Object Text.ASCIIEncoding))
# Other people's work inside the executables (2026-12-07): nlohmann/json (MIT) is compiled into them and the display
# driver is adapted from a Microsoft sample (MS-PL). Both licences want their text to go with every copy. A LICENSE
# or NOTICE file at the top of the source tree (a tree that has chosen a licence of its own) goes along as well.
$rule = '-' * 78
$notices = @("Third-party notices`n`nThe executables in this folder contain work of other people. Their licences follow.",
             ("$rule`nnlohmann/json 3.12.0 (https://github.com/nlohmann/json)`nCompiled into the executables.`n$rule`n`n" + [IO.File]::ReadAllText($jsonLicense).Trim()))
if ($displayFound.Count -eq 2) {
    $notices += "$rule`nWintainerDisplay.dll (the VM's virtual display driver)`nThe notice kept next to its source (src\guest\WintainerDisplay):`n$rule`n`n" + [IO.File]::ReadAllText($displayLicense).Trim()
}
[IO.File]::WriteAllText((Join-Path $Output 'THIRD-PARTY-NOTICES.txt'), ((($notices -join "`n`n") -replace "`r?`n", "`r`n") + "`r`n"), (New-Object Text.UTF8Encoding($false)))
foreach ($name in 'LICENSE', 'LICENSE.txt', 'NOTICE', 'NOTICE.txt', 'NOTICE.md') {
    $own = Join-Path $projectRoot $name
    if (Test-Path -LiteralPath $own -PathType Leaf) { Copy-Item -LiteralPath $own -Destination (Join-Path $Output $name) }
}

# Read-only plan from the packaged dbictl: the layer fingerprint and payload this package will use.
$plan = $null
try { $plan = & (Join-Path $Output 'dbictl.exe') image plan 2>&1 | Out-String | ConvertFrom-Json } catch {}
$version = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$entries = Get-ChildItem -LiteralPath $Output -Recurse -File | Where-Object { $_.Name -ne 'manifest.json' } | Sort-Object FullName | ForEach-Object {
    [ordered]@{ path = $_.FullName.Substring($Output.Length + 1); size = $_.Length; sha256 = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLower() }
}
$manifest = [ordered]@{
    product = 'Wintainer'
    created_at = (Get-Date).ToString('o')
    built_from = $Build
    host_build = "$($version.CurrentBuild).$($version.UBR)"
    root = $Root
    layer_fingerprint = if ($plan) { $plan.automation_scope_viewer_sha256 } else { $null }
    # The layer fingerprint also hashes this PC's sysprep/PBR action files, so it differs per Windows build; the
    # product's own part of it is DbiBoot.exe, pinned in scripts\layer-inputs.json.
    dbiboot_sha256 = $dbiboot
    dbiboot_pinned = $dbibootPinned
    payload_sha256 = if ($plan) { $plan.payload_sha256 } else { $null }
    contract = if ($plan -and $plan.contract) { $plan.contract.id } else { $null }
    # A v4 scope (D-20261103-01) runs any payload; a v3 scope only the one it pins.
    contract_payload_matches = [bool]($plan -and $plan.contract -and ($plan.contract.execution_scope.version -eq 4 -or
        $plan.contract.execution_scope.payload_sha256 -eq $plan.payload_sha256))
    contract_scope_version = if ($plan -and $plan.contract -and $plan.contract.execution_scope) { $plan.contract.execution_scope.version } else { $null }
    files = @($entries)
}
[IO.File]::WriteAllText((Join-Path $Output 'manifest.json'), ($manifest | ConvertTo-Json -Depth 5), (New-Object Text.UTF8Encoding($false)))

$readme = @"
Wintainer — AI용 Windows 작업 환경

관리자 PowerShell에서 이 폴더로 이동한 뒤 실행합니다(cmd.exe에서는 wintainer ... 로 같은 일을 합니다).
이 PC는 시험 단계 빌드입니다. Wintainer 설치(이 폴더를 쓰는 것)를 그 동의로 보고 실행합니다(끄기: .\wintainer config trial off).

도커처럼 쓰기
  .\wintainer run --name 보고서 -v C:\자료 -v C:\결과:rw     새 VM. -v 는 이 PC의 폴더·파일을 VM 바탕화면에 붙입니다
                                 (기본 읽기 전용, :rw 는 VM에서 고칠 수 있음, 파일은 복사본). -d 는 창을 열지 않습니다
  .\wintainer run --resolution 1920x1080   VM 화면 크기(VM 안 가상 모니터라 VM마다 따로, 바탕화면이 없어도 됩니다)
  .\wintainer resolution 보고서 2560x1440   켜진 VM의 화면 크기를 바꿉니다(모아 보기 창의 카드 메뉴 '화면 크기'와 같음)
  .\wintainer run --app notepad    VM 이미지에는 메모장이 없어서, 이 PC의 메모장을 복사해 VM 바탕화면에 '메모장'으로 붙입니다
                                 (이 묶음에는 들어 있지 않고 켤 때마다 이 PC에서 복사, VM을 끄면 복사본도 지움.
                                 켜진 VM에는 .\wintainer mount 보고서 --app notepad)
  .\wintainer ps                   켜진 VM 목록(-a 꺼진 것까지, -q ID만)
  .\wintainer exec 보고서 cmd.exe /c dir     VM 안에서 프로그램을 실행합니다. 콘솔 프로그램은 출력을 보여 주고 그 종료 코드로
                                 끝납니다. 창 프로그램은 시작만 합니다(-d: 기다리지 않고 VM 바탕화면에 띄움, --wait: 끝까지 기다림)
  .\wintainer cp C:\자료\in.csv 보고서:C:\Users\Public\in.csv    파일·폴더를 VM에 넣습니다(거꾸로 쓰면 꺼냅니다)
  .\wintainer windows 보고서 / click 보고서 300 200 / type 보고서 안녕 / key 보고서 ctrl+s    VM 화면 조작
  .\wintainer view 보고서           그 VM 창을 엽니다(닫아도 VM과 AI 작업은 계속됩니다)
  .\wintainer screenshot 보고서 -o 화면.png   VM 화면을 저장합니다
  .\wintainer mount 보고서 C:\새자료         켜진 VM에 폴더·파일을 더 붙입니다
  .\wintainer logs 보고서 / inspect 보고서    기록 보기
  .\wintainer stop 보고서           끕니다(rm 도 같습니다. VM은 한 번 쓰고 버립니다)
  .\wintainer gui                  모아 보기 창: 켜진 VM들을 한 화면에 보고 더블클릭으로 그 VM 창을 띄웁니다(새 VM·끄기 버튼)
  .\wintainer images               이 PC에 남긴 레이어·폴더 보기(지우지 않음)
  .\wintainer help                 전체 명령
  AI 도구 연결(MCP): wintainer-mcp.ps1 을 stdio 서버로 등록합니다(관리자 권한으로 켠 AI 도구에서).
      powershell.exe -NoProfile -ExecutionPolicy Bypass -File <이 폴더>\wintainer-mcp.ps1 -AllowHostPath C:\work
      -AllowHostPath 로 준 폴더 안에서만 AI가 이 PC의 파일을 VM과 주고받을 수 있습니다(주지 않으면 전부 거부).
  <VM> 은 이름 또는 ID 앞부분(3자 이상)입니다. 빼면 마지막으로 켠 VM입니다(exec, type, cp 제외).
  진짜 바탕화면은 run 뒤 약 1분에 뜹니다(작업 표시줄·시작 메뉴·Win+R 포함).

예전 쓰는 법도 그대로 됩니다
  .\wintainer.ps1 qualify -Trial   이 PC·Windows 빌드에서 처음 쓰거나 Windows 업데이트 뒤에 한 번: 이 PC를 검증합니다(수 분)
  .\wintainer.ps1 start -Trial -Name 보고서 -Share "C:\자료|C:\자료\메모.txt" -ShareWritable "C:\결과"
  .\wintainer.ps1 demo             AI 조작 데모
  .\wintainer.ps1 cleanup -Execute         다른 Windows 빌드용 레이어만 지웁니다('삭제' 입력으로 확인)
  .\wintainer.ps1 cleanup -All -Execute    전부 지웁니다(제거). 작업 환경을 모두 끈 뒤에 합니다

작업 환경 위치(root)는 wintainer.json에 있습니다. 같은 위치를 써야 이미 만든 기본 이미지를 재사용합니다.
레이어는 Windows 빌드당 하나입니다. Windows 업데이트 뒤 start 하면 새 레이어가 생기고, 옛 레이어는 cleanup -Execute 로 지웁니다.
이 PC의 Windows 빌드: $($manifest.host_build). 실행 계약: $($manifest.contract) (시험 단계, 설치로 동의함).
VM은 기본으로 네트워크가 없습니다. 시험 기능: start -Trial -Network proxy -Allow example.com,*.github.com 은
허용한 이름으로만 HTTPS가 나갑니다(연결 기록: root\workspaces\<id>\egress.jsonl). 화면은 640x480입니다.

실행 파일에 들어 있는 다른 사람의 저작물과 그 라이선스는 THIRD-PARTY-NOTICES.txt에 있습니다.
"@
[IO.File]::WriteAllText((Join-Path $Output 'README.txt'), $readme, (New-Object Text.UTF8Encoding($true)))
Write-Host "Wintainer 묶음: $Output"
if ($Zip) {
    $zipPath = $Output.TrimEnd('\') + '.zip'
    if (Test-Path -LiteralPath $zipPath) { throw "이미 있는 파일입니다(지우지 않음): $zipPath" }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    # The folder itself is the top entry, so unpacking gives one folder.
    [IO.Compression.ZipFile]::CreateFromDirectory($Output, $zipPath, [IO.Compression.CompressionLevel]::Optimal, $true)
    $zipHash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
    [IO.File]::WriteAllText($zipPath + '.sha256', "$zipHash  $(Split-Path $zipPath -Leaf)`n", (New-Object Text.ASCIIEncoding))
    Write-Host ("압축 파일: {0} ({1:N1} MB, sha256 {2})" -f $zipPath, ((Get-Item -LiteralPath $zipPath).Length / 1MB), $zipHash)
}
Write-Host ("파일 {0}개, 레이어 지문 {1}, 페이로드 {2}, 계약 일치 {3}, DbiBoot 고정값 일치 {4}" -f $entries.Count, $manifest.layer_fingerprint, $manifest.payload_sha256, $manifest.contract_payload_matches, $dbibootPinned)
