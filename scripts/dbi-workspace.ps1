<#
.SYNOPSIS
  Wintainer(D-20261029-04): AI용 Windows 작업 환경을 이 PC에서 켜고, 보고, AI 조작 데모를 하고, 끄는 실행기.
.DESCRIPTION
  dbictl workspace 명령을 사람이 쓰기 쉬운 단계로 묶는다. 관리자(High) PowerShell에서 실행한다.
    start   새 작업 환경을 준비·부팅하고(처음엔 이미지 준비로 수 분) 창(DbiView)을 연다
    viewer  창을 다시 연다(AI가 일하는 화면 그대로. 작업 환경마다 하나씩 동시에 열 수 있고,
            닫아도 VM과 자동화는 계속 돈다. -RdpViewer 는 예전 WindowsSandboxClient 창)
    view    AI 자동화 세션 화면을 브라우저로 본다(127.0.0.1 전용, 토큰 필요)
    demo    AI 쪽 조작 데모: 게스트에서 앱을 띄우고 클릭·한글 입력·Enter 후 캡처를 파일로 저장한다
    run     게스트 안에서 프로그램 하나를 띄운다(-Exe "명령줄"; 기본은 시험 앱 GuiProbe)
    desktop 이 VM을 로그인된 진짜 바탕화면으로 만든다(D-20261029-03). 화면에는 아무것도 뜨지 않고
            약 1분 뒤 창이 바탕화면으로 바뀐다. 호스트당 VM 하나만 된다(I-99). start가 자동으로 한다
            (-NoDesktop이면 하지 않음).
    resolution  켜진 VM의 화면 크기를 바꾼다(-Id VM -Resolution 1920x1080). start/desktop 의 -Resolution 과 같은
            방식이다: VM 안 가상 모니터(Wintainer Display, D-20261110-02)라 바탕화면이 있든 없든 VM마다 된다.
    hub     모아 보기 창(Wintainer.exe): 켜진 VM들을 실시간 썸네일로 한 화면에 보여 준다. 더블클릭(또는 열기)하면
            그 VM 창을 내 화면에 띄우고, 새 VM·끄기 버튼이 있다(-Trial 은 새 VM에 그대로 전달). 닫아도 VM은 계속 돈다.
    qualify 이 PC·Windows 빌드에서 Wintainer를 쓸 수 있게 검증한다(D-20261030-02). start -Trial 도 검증 전인 빌드·묶음이면
            먼저 이것을 스스로 한다(D-20261103-01). 로컬 계약은 묶음 버전과 무관하다(scope v4: 새 묶음은 다시 검증하지 않음).
            이 PC를 관측해 로컬 프로파일과
            이 빌드용 로컬 시험 계약을 dbictl 옆(profiles.local, contracts.local)에 쓰고, 켜기·AI 연결·앱 캡처·
            진짜 바탕화면·끄기 자체 시험을 돌려 결과를 qualifications.local에 남긴다. -Trial 이 있어야 쓰고 실행한다
            (없으면 할 일만 보여 줌). 진짜 바탕화면이 안 되면 그 결과를 남기고 start 는 앱 창 보기로 쓴다(-NoDesktop 이면
            그 시험만 건너뛴다). Wintainer가 기대는 Windows Sandbox 구성요소의 판도 남겨, 그 뒤에 바뀌면 start 가 알린다
            (knowledge/platform-dependencies.md). Windows 업데이트로 빌드가 바뀌면 다시 실행한다.
    prepare Windows 업데이트 반영(2026-11-13): start가 다음에 할 재검증(qualify)을 미리 하고, 옛 레이어 자동 정리(-AutoClean on)가
            켜져 있으면 켜진 VM이 없을 때 다른 빌드용 레이어·같은 빌드의 옛 이미지를 지운다(cleanup -Execute 와 같은 검사).
            할 일이 없으면 호스트 점검 한 번(몇 초)으로 끝난다. 모아 보기 창이 열 때·30분마다·끄기 뒤에 스스로 실행하고,
            상태를 실행기 폴더의 prepare-state.json 에 남긴다. 재부팅 대기 중, 사용자 Sandbox 실행 중, 2시간 안에 실패한
            검증은 다음으로 미룬다. start 는 prepare 가 도는 동안 기다린다.
    status  상태 보기
    start -Name '보고서 정리' 새 VM에 이름을 붙인다(모아 보기 타일·창 제목·status에 보인다, 64자까지).
    start -Share 'C:\자료|C:\문서\보고서.pdf' -ShareWritable 'C:\결과'
            새 VM에 이 PC의 폴더·파일을 붙인다(VM 바탕화면에 같은 이름으로 보인다). -Share 는 읽기 전용,
            -ShareWritable 은 VM에서 고칠 수 있다. 파일은 실행기 폴더에 복사본을 두고 그 폴더를 읽기 전용으로 붙인다
            (원본은 바뀌지 않는다). Windows·제품·작업 폴더와 겹치는 경로, 드라이브 루트, 네트워크 경로는 거부된다.
    start -App notepad
            이 PC의 메모장(notepad.exe와 언어 파일)을 VM별 복사본 폴더에 넣어 읽기 전용으로 붙이고, VM 바탕화면에 '메모장'으로
            보인다(VM 이미지에는 메모장이 없다. 묶음에 넣지 않고 켤 때마다 이 PC에서 복사한다. VM을 끄면 복사본도 지운다).
            켜진 VM에는 mount -App notepad.
    start -Network proxy -Allow example.com,*.github.com
            네트워크를 허용 목록으로만 연다(D-20261103-05). VM에는 네트워크 카드가 없고, VM 안 앱은 127.0.0.1:3128 프록시로
            HTTPS(CONNECT)만 할 수 있다. 이 PC의 프록시가 연결마다 허용 목록·공용 주소만(이 PC·사설망 차단)으로 판정하고
            작업 폴더의 workspaces\<id>\egress.jsonl 에 남긴다. 기본(-Network none)은 네트워크 없음.
    stop    작업 환경을 끄고 정리한다(만든 이미지는 남는다, P3-06)
    ps      VM 목록(-All 꺼진 것까지, -Quiet ID만). mount: 켜진 VM에 -Share/-ShareWritable 를 더 붙인다.
            inspect: VM 기록(JSON). logs: VM 기록 시각과 연결 기록(-Tail). screenshot: 화면 PNG(-Out).
            이 다섯 개와 -Id <이름|ID 앞부분>은 도커식 앞단 wintainer.ps1(scripts\wintainer.ps1)이 쓴다.
    yield   Windows 누적 업데이트에 길 내주기(2026-11-15, I-180). Windows 업데이트는 컨테이너 레이어가 둘 이상이면 누적 업데이트
            설치를 포기한다(오류 0x8000ffff). Wintainer 이미지는 Windows Sandbox 기본 레이어 옆에 생기므로, 업데이트가 기다리는
            동안 이 작업 폴더의 이미지를 모두(지금 쓰는 것도) 지운다. 폴더·설정·동의는 남고, 업데이트·재부팅 뒤 prepare(또는
            다음 run)가 새 이미지를 준비한다. 기본은 보기만 하고, -Execute 일 때 cleanup 과 같은 검사·확인을 거쳐 지운다.
            자동 정리(-AutoClean on)가 켜져 있으면 prepare 와 마지막 VM의 stop 이 스스로 하되 사람의 yield 보다 좁다: 설치 실패가
            최근 7일 안에 기록돼 있고, 이 작업 폴더의 이미지만 치우면 레이어가 하나 이하로 남고, 그 이미지를 전부 지울 수 있을
            때만(끊기거나 실패한 이미지·출처 기록 없는 옛 이미지가 있으면 하지 않는다) 같은 업데이트에 두 번까지 한다.
    cleanup Wintainer가 이 PC에 만든 레이어·폴더를 보여 주고 지운다. 기본은 보기만 한다.
            지금 빌드의 레이어는 남기고 다른 빌드의 레이어만 지운다(-All 이면 전부 + 작업 폴더 = 제거).
            같은 빌드에 이미지가 여럿이면 가장 최근 작업 환경이 쓰는 것만 남기고 나머지(옛 이미지)도 지운다.
            -Execute 일 때만 지우며, 지울 목록을 보여 준 뒤 '삭제' 입력을 받는다. 입력 대신 사람이 목록을 보고
            -ExpectLayer <레이어 GUID...|none>(-All 이면 -ExpectRemove <root 전체 경로>도)를 적을 수 있다.
            켜진 작업 환경, 정리가 확인되지 않은 기록, 실행 중인 사용자 Windows Sandbox가 있으면 거부한다.
            준비가 중간에 끊긴 이미지(재부팅·강제 종료)와 준비가 실패로 끝난 이미지도 -Execute 로 지운다.
            이 PC 전체의 컨테이너 레이어(Windows Sandbox 기본, 이 작업 폴더, 그 밖)도 함께 보여 준다. 지우는 것은 이 작업
            폴더의 것뿐이다. 다른 작업 폴더가 만든 이 빌드용 레이어가 둘 이상이면 start 는 새 이미지를 만들지 않는다
            (-AllowExtraImage 로만, 2026-11-15 I-181).
            재부팅·비정상 종료로 끝난 작업 환경의 디스크(VM 쓰기 저장소)도 보여 주고 -Execute 의 같은 확인으로 지운다
            (입력 대신 -ExpectStorage <저장소 GUID...|none>).
  오류 복구(2026-11-01): 이미지 준비(최대 1시간)와 VM 켜기(10분)는 시간 예산이 따로다. VM이 시간 안에 켜지지 않으면
  start가 한 번 더 시도한다. 끊긴 이미지 준비는 PC가 다시 시작된 뒤 남은 것이 없으면 자동으로 치우고 다시 준비한다
  (남아 있으면 cleanup -Execute 안내).
  재부팅·비정상 종료로 끝난 작업 환경의 디스크(그 VM 안의 파일)는 한 번 동의하면 start 가 VM을 켠 뒤 묻지 않고 지운다
  (D-20261101-01, 2026-11-02 사용자 선택). 동의 전에는 start 가 한 번 묻고(대화형 창일 때), 답을 이 작업 폴더의 실행기
  기록(disk-policy.json)에 남긴다. -AutoDelete on|off 로 언제든 바꾼다(cleanup -AutoDelete off 는 정책만 바꾸고 보기만 한다).
  사용자 Windows Sandbox가 실행 중이면 다음 start로 미룬다. 레이어·폴더는 자동으로 지우지 않는다.
  예외(2026-11-13): -AutoClean on(wintainer config autoclean on, 기본 꺼짐)이면 Windows 업데이트로 남은 옛 레이어(다른 빌드용,
  같은 빌드의 옛 이미지)를 prepare 와 마지막 VM의 stop 이 켜진 VM이 없을 때 지운다. 지금 쓰는 이미지, 끊긴 이미지, VM 디스크,
  폴더는 지우지 않는다. 기록은 layer-policy.json, 자동 삭제 중 안전 검사에 걸리면 정책이 스스로 꺼진다.
  2026-11-15부터 이 정책은 Windows 누적 업데이트가 Wintainer 이미지 때문에 설치되지 못할 때(업데이트 엔진 로그의 실패 기록 +
  대기 중인 업데이트) 켜진 VM이 없으면 지금 쓰는 이미지도 치운다(yield). 그 전에 켠 정책은 다시 켜야 이 일을 포함한다.
  26200.9711처럼 실행 계약이 '시험(trial)'인 빌드에서는 -Trial 을 붙여야 한다(D-20261028-01).
.EXAMPLE
  .\scripts\dbi-workspace.ps1 start -Trial
  .\scripts\dbi-workspace.ps1 demo
  .\scripts\dbi-workspace.ps1 stop
  .\scripts\dbi-workspace.ps1 cleanup -All
  .\scripts\dbi-workspace.ps1 cleanup -All -Execute -Trial
#>
[CmdletBinding()]
param(
    # ps, mount, inspect, logs, screenshot: the Docker-style commands behind mb.ps1 (2026-11-03, user request).
    # exec, cp and the input commands (2026-12-03): a program's output and exit code, files in and out, and the
    # clicks and keys an AI tool sends, each as one command.
    [Parameter(Position = 0)][ValidateSet('start', 'viewer', 'view', 'desktop', 'demo', 'run', 'status', 'stop', 'cleanup', 'yield', 'hub', 'qualify', 'prepare',
                                          'ps', 'mount', 'inspect', 'logs', 'screenshot', 'resolution', 'rm',
                                          'exec', 'cp', 'click', 'move', 'scroll', 'drag', 'type', 'key', 'windows', 'clipboard')][string]$Command = 'status',
    [string]$Root,
    [string]$Id,
    [int]$MemoryMb = 4096,
    [switch]$Trial,
    [switch]$NoViewer,
    [switch]$NoDesktop,
    # start: the run ends only when the logged-on desktop is ready or was refused, also where the logon would be left
    # to finish by itself (2026-12-08). The --json answer names the desktop's state either way (desktop).
    [switch]$WaitDesktop,
    [switch]$RdpViewer,
    [switch]$SeparateSession,
    [string]$Text = '안녕하세요! AI가 Wintainer 안에서 입력한 글입니다.',
    [string]$Exe = 'C:\Windows\DBI\bin\GuiProbe.exe --instance mine --seconds 3600 --size 520x380',
    [int]$TimeoutMinutes = 75,
    [switch]$All,
    [switch]$Execute,
    [string[]]$ExpectLayer,
    [string[]]$ExpectStorage,
    [string]$ExpectRemove,
    [switch]$Desktop,
    # desktop -TakeOver (D-20261104-04): when another VM has the logged-on desktop, its console session is
    # logged off (its desktop programs close; that VM goes on in the app-window view) and this VM logs on.
    [switch]$TakeOver,
    [ValidateSet('on', 'off')][string]$AutoDelete,
    # The layer policy (2026-11-13): on - prepare and the stop of the last VM delete the old layers a Windows update
    # leaves behind (Set-LayerPolicy). Default off.
    [ValidateSet('on', 'off')][string]$AutoClean,
    # cleanup -ForUpdate (the yield command, 2026-11-15, I-180): every image of this work folder goes, the one in use
    # too, so a waiting Windows cumulative update can install; the folders stay and the next run prepares it again.
    [switch]$ForUpdate,
    # start: prepare this work folder's image although other work folders already hold two or more layers for this
    # Windows build (dbictl --allow-extra-image; layer_census.hpp, I-181).
    [switch]$AllowExtraImage,
    # The VM's screen size (D-20261110-02): its own virtual monitor (Wintainer Display), in every VM, with or without a
    # logged-on desktop. -ResolutionVia rdp keeps the old way (P2-GUI-05, D-20261102-02): a hidden RDP client takes the
    # logged-on desktop over at that size - one VM per PC, costs an RDP connection, no larger than this PC's screen.
    [ValidatePattern('(?-i)^[0-9]{3,4}x[0-9]{3,4}$')][string]$Resolution,
    [ValidateSet('display', 'rdp')][string]$ResolutionVia = 'display',
    # Network (D-20261103-05): none (default, no network) or proxy (no NIC; HTTPS to the -Allow list only,
    # through an egress proxy on this PC that decides and logs every connection).
    # How the logged-on desktop is made (D-20261105-03 (b)): self (default) - the guest's own console logon, no
    # WindowsSandboxClient and no password outside the VM (dbictl workspace desktop-logon); viewer - the hidden
    # WindowsSandboxClient logon used before (workspace viewer --console --hidden). One desktop per host either way.
    [ValidateSet('self', 'viewer')][string]$DesktopVia = 'self',
    [ValidateSet('none', 'proxy')][string]$Network = 'none',
    [string[]]$Allow,
    # Kernel debugger (start, D-20261104-05): this VM alone boots with the kernel debugger on COM1, a named pipe
    # \\.\pipe\dbi-kd-<id> that kd/WinDbg (as administrator) attach to. Still a trial feature: -Trial too.
    [switch]$KernelDebug,
    # With -KernelDebug: the kd window is not opened for the person; the command is only shown.
    [switch]$NoKdWindow,
    # Folders or files to put in the new VM (start): -Share read-only, -ShareWritable writable. Several paths go
    # as an array or separated by '|'. Each appears on the VM's Public Desktop under its own name.
    [string[]]$Share,
    [string[]]$ShareWritable,
    # Programs of this PC to put in the new VM (start) or a running one (mount), 2026-11-04 user request: the VM image
    # has no Notepad. notepad: this PC's own notepad.exe and its language files, copied at run time into a read-only
    # share (never shipped in the package) and shown on the VM's Public Desktop as 메모장.
    [ValidateSet('notepad')][string[]]$App,
    # The new VM's name (start): shown on its tile in hub, in its window and in status. Up to 64 characters.
    [string]$Name,
    # A kept VM (D-20261209-03, lab I-236 and I-238): a VM whose disk stays when it is stopped, so what was installed
    # and written in it is there the next time. start -Keep -Name <name> makes one (the name: 1 to 32 of a-z, 0-9,
    # '-' and '_'); start -Resume <name> runs it again on its disk; rm -Id <name> deletes it with its disk; ps -All
    # lists the stopped ones too. One VM, not a template: it runs once at a time, on the image it was made on.
    [switch]$Keep,
    [string]$Resume,
    # The one program the new VM opens (start, D-20261105-06): its window is the view, so no logged-on desktop is
    # prepared (-NoDesktop). A full path to a program on this PC is run from its folder, put in the VM read-only;
    # this PC's notepad comes as -App notepad; Windows' own programs and any other text run in the VM as they are.
    [string]$Program,
    # ps: only the VM ids, one per line (docker ps -q).
    [switch]$Quiet,
    # prepare run by the overview (2026-11-13): it also waits for AC power and 15 minutes after a boot, and backs off
    # after failed checks; a person's `wintainer prepare` does not.
    [switch]$Background,
    # screenshot: where the PNG goes (default: this root's launcher folder).
    [string]$Out,
    # logs: how many of the last connection lines to show.
    [int]$Tail = 50,
    # exec (-Exe is the command line): auto - a console program is waited for, its output shown and its exit code
    # returned, a window program is only started; wait - waited for whatever it is; detach - only started, on the
    # VM's desktop (what `run` does).
    [ValidateSet('auto', 'wait', 'detach')][string]$ExecMode = 'auto',
    # exec: the program's folder in the VM.
    [string]$WorkDir,
    # exec: seconds after which the program is ended (exit code 124). 0: no limit.
    [ValidateRange(0, 86400)][int]$TimeoutSeconds = 0,
    # exec: how the program's output bytes are read: oem (the system's console code page, what cmd.exe writes),
    # utf8, or a code page number.
    [string]$OutputEncoding = 'oem',
    # One JSON object (ASCII only) as the command's result on the output, for a program that calls this launcher
    # (ps, exec, cp, screenshot, windows, the input commands, start, stop). Progress lines then go to stderr.
    [switch]$Json,
    # cp: to_vm copies -HostPath (a file or a folder of this PC) to -GuestPath in the VM; from_vm the other way.
    [ValidateSet('to_vm', 'from_vm')][string]$Direction,
    [string]$HostPath,
    [string]$GuestPath,
    # click, move, scroll, drag: screen coordinates in the VM (x y, for drag x1 y1 x2 y2).
    [int[]]$Point,
    [switch]$RightButton,
    [switch]$DoubleClick,
    # scroll: wheel notches, positive away from the user (up), or to the right with -Horizontal.
    [int]$Delta,
    [switch]$Horizontal,
    # key: one key or a chord (enter, ctrl+s, alt+f4, win+r).
    [string]$Keys,
    # click, type, key, screenshot: one window of the VM instead of its screen, as HWND or HWND:PID (from `windows`).
    [string]$Window,
    # clipboard: get, or set with -Text.
    [ValidateSet('get', 'set')][string]$ClipboardAction = 'get'
)
$ErrorActionPreference = 'Stop'
# The language of the messages (ko|en), the same rules as wintainer.ps1, Wintainer.exe and DbiView: WINTAINER_LANG (ko|en),
# then "language" in <root>.launcher\settings.json (ko|en; auto, anything else or nothing: next rule), then the Windows
# display language (Korean: ko, anything else: en). Values compare in any case with surrounding spaces trimmed. Read
# here without the file (the root is not known yet) and again once it is.
function Get-WintainerLanguage([string]$settingsPath, [string]$uiLanguage = [Globalization.CultureInfo]::CurrentUICulture.TwoLetterISOLanguageName) {
    $fromEnv = ([string]$env:WINTAINER_LANG).Trim().ToLowerInvariant()
    if ($fromEnv -in 'ko', 'en') { return $fromEnv }
    if ($settingsPath -and (Test-Path -LiteralPath $settingsPath -PathType Leaf)) {
        $saved = $null
        try { $saved = [IO.File]::ReadAllText($settingsPath) | ConvertFrom-Json } catch { $saved = $null }
        $fromFile = if ($saved -is [Management.Automation.PSCustomObject]) { ([string]$saved.language).Trim().ToLowerInvariant() } else { '' }
        if ($fromFile -in 'ko', 'en') { return $fromFile }
    }
    if ($uiLanguage -eq 'ko') { return 'ko' }
    return 'en'
}
# One message in the chosen language: L '한국어' 'English'.
function L([string]$ko, [string]$en) { if ($script:WintainerLang -eq 'en') { $en } else { $ko } }
# The windows' theme for the children (light|dark), or $null to leave it to them: WINTAINER_THEME (light|dark), then
# "theme" in the same settings.json (light|dark; auto, anything else or nothing: $null), compared like the language.
function Get-WintainerTheme([string]$settingsPath) {
    $fromEnv = ([string]$env:WINTAINER_THEME).Trim().ToLowerInvariant()
    if ($fromEnv -in 'light', 'dark') { return $fromEnv }
    if ($settingsPath -and (Test-Path -LiteralPath $settingsPath -PathType Leaf)) {
        $saved = $null
        try { $saved = [IO.File]::ReadAllText($settingsPath) | ConvertFrom-Json } catch { $saved = $null }
        $fromFile = if ($saved -is [Management.Automation.PSCustomObject]) { ([string]$saved.theme).Trim().ToLowerInvariant() } else { '' }
        if ($fromFile -in 'light', 'dark') { return $fromFile }
    }
    return $null
}
$script:WintainerLang = Get-WintainerLanguage ''
$script:WintainerTheme = Get-WintainerTheme ''
$projectRoot = Split-Path $PSScriptRoot -Parent
# Packaged Wintainer (scripts\package-wintainer.ps1): dbictl.exe and wintainer.json sit next to this script
# as wintainer.ps1. Development: the build tree of this repository.
$packaged = Test-Path -LiteralPath (Join-Path $PSScriptRoot 'dbictl.exe')
# What a person types (the docker-style front end), named in advice instead of this core script.
$frontEnd = if ($packaged) { '.\wintainer.ps1' } else { '.\scripts\wintainer.ps1' }
$configPath = Join-Path $PSScriptRoot 'wintainer.json'
if (-not $Root -and (Test-Path -LiteralPath $configPath)) {
    try { $Root = [string](Get-Content -LiteralPath $configPath -Raw -Encoding UTF8 | ConvertFrom-Json).root }
    catch { throw (L "wintainer.json을 읽지 못했습니다: $configPath" "Could not read wintainer.json: $configPath") }
}
# Default root: the product root on this PC. Its image cache holds one layer per Windows build;
# the agent itself is staged under <root>\payload and attached at start. A different root would
# prepare a second image (and layer) for the same build, so a package keeps pointing here.
if (-not $Root -and $packaged) { throw (L 'wintainer.json에 작업 환경 위치(root)가 없습니다. -Root 로 지정하세요.' 'wintainer.json has no work folder (root). Give one with -Root.') }
if (-not $Root) { $Root = Join-Path $projectRoot 'tmp\l0-product-b' }
# A package's wintainer.json may name the work folder with environment variables (%LOCALAPPDATA%\Wintainer\root): a
# release that is unpacked on another PC still gets one fixed place per user there (2026-12-03).
$Root = [Environment]::ExpandEnvironmentVariables($Root)
# One spelling everywhere: a relative path would resolve differently for .NET and PowerShell, and a
# trailing backslash would escape the closing quote on dbictl's command line.
# A drive and a folder below it, with nothing left to expand: "C:rel" or "\x" would be another place in every folder the
# command is run from (and a second root prepares a second layer), and an unknown %NAME% would become a folder's name.
if ($Root -notmatch '^[A-Za-z]:\\' -or $Root -match '%[^%\\]+%') { throw (L "작업 환경 위치(root)는 드라이브에서 시작하는 전체 경로여야 합니다: $Root" "The work folder (root) must be a full path on a drive: $Root") }
# Not a drive itself ("C:\", "C:\x\.."): the product keeps a folder of its own, and the launcher's folder next to it
# ("<root>.launcher") would be "C:.launcher", a place that depends on the folder the command is run from.
if ([IO.Path]::GetFullPath($Root).TrimEnd('\').Length -le 2) { throw (L "작업 환경 위치(root)는 드라이브 자체가 아니라 그 아래의 폴더여야 합니다: $Root" "The work folder (root) must be a folder below a drive, not the drive itself: $Root") }
$Root = [IO.Path]::GetFullPath($Root).TrimEnd('\')
$dbictl = if ($packaged) { Join-Path $PSScriptRoot 'dbictl.exe' } else { Join-Path $projectRoot 'tmp\build\windows-x64-debug\dbictl.exe' }
if (-not (Test-Path -LiteralPath $dbictl)) { throw (L "dbictl.exe가 없습니다. 먼저 .\scripts\build-dbi.ps1 로 빌드하세요: $dbictl" "dbictl.exe is missing. Build it first with .\scripts\build-dbi.ps1: $dbictl") }
$principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw (L '관리자 PowerShell에서 실행하세요(제품 실행 범위가 administrator_high).' 'Run this in an administrator PowerShell (the product runs at administrator_high).') }
# The product creates $Root itself with a private ACL and refuses a directory it did not
# create, so the launcher keeps its own files next to it, never inside it.
$logDir = $Root.TrimEnd('\') + '.launcher'
# This script writes there as an administrator (request files, records, the transfer folders) and removes old request
# files from it: a link in its place would send all of that somewhere else (host-safety review 2026-12-07).
if ((Test-Path -LiteralPath $logDir) -and ((Get-Item -LiteralPath $logDir -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
    throw (L "실행기 폴더가 링크(정션, 심볼릭 링크)라 쓰지 않습니다: $logDir" "The launcher's folder is a link (junction or symbolic link), which is not used: $logDir")
}
$script:WintainerLang =Get-WintainerLanguage (Join-Path $logDir 'settings.json')
$script:WintainerTheme = Get-WintainerTheme (Join-Path $logDir 'settings.json')
# cleanup only reads it (and -All removes it), so cleanup does not create it.
if ($Command -notin 'cleanup', 'yield') { New-Item -ItemType Directory -Force -Path $logDir | Out-Null }
$idFile = Join-Path $logDir 'last-workspace-id.txt'

# With -Json the output carries only the result object: what a person would read goes to stderr.
function Say([string]$m) {
    # Text from a VM can be part of a message: no control character (an escape sequence can redraw this elevated
    # console) and no character that reorders text is ever printed. Tabs and line ends stay.
    $line = "[{0:HH:mm:ss}] {1}" -f (Get-Date), (([string]$m) -replace '[\x00-\x08\x0b\x0c\x0e-\x1f\x7f-\x9f\u061c\u200e\u200f\u202a-\u202e\u2066-\u2069]', '')
    if ($Json) { [Console]::Error.WriteLine($line) } else { Write-Host $line }
}
# A result as one line of JSON in ASCII (every other character as \uXXXX): whatever code page carries this
# process's output, the reader gets the same text.
function ConvertTo-AsciiJson($value) {
    $text = $value | ConvertTo-Json -Depth 8 -Compress
    return [regex]::Replace($text, '[^\x20-\x7e]', { param($m) '\u{0:x4}' -f [int][char]$m.Value })
}
# A child this launcher starts (dbictl, DbiView through it, the overview) speaks the launcher's language and gets its
# theme (when one is set); both variables are put back afterwards, because the launcher may run inside the person's
# own PowerShell (wintainer.ps1).
function Use-WintainerLanguage([scriptblock]$wintainerLangBlock) {
    $wintainerLangBefore = [Environment]::GetEnvironmentVariable('WINTAINER_LANG', 'Process')
    $wintainerThemeBefore = [Environment]::GetEnvironmentVariable('WINTAINER_THEME', 'Process')
    try {
        [Environment]::SetEnvironmentVariable('WINTAINER_LANG', $script:WintainerLang, 'Process')
        if ($script:WintainerTheme) { [Environment]::SetEnvironmentVariable('WINTAINER_THEME', $script:WintainerTheme, 'Process') }
        & $wintainerLangBlock
    } finally {
        [Environment]::SetEnvironmentVariable('WINTAINER_LANG', $wintainerLangBefore, 'Process')
        [Environment]::SetEnvironmentVariable('WINTAINER_THEME', $wintainerThemeBefore, 'Process')
    }
}
# The helper for Start-HelperProcess: starts a program that inherits three handles and no other (its input from NUL,
# its output and its errors into two files), in a hidden console window of its own, and returns it as a Process.
# Compiled the first time it is needed in a run. Its own type (not part of Wintainer.Launcher.Native): a PowerShell
# window that ran an older launcher keeps that type as it was.
function Use-LauncherHelper {
    if ('Wintainer.Launcher.Helper' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
namespace Wintainer.Launcher {
    public static class Helper {
        [StructLayout(LayoutKind.Sequential)]
        struct SecurityAttributes { public int length; public IntPtr descriptor; public int inherit; }
        [StructLayout(LayoutKind.Sequential)]
        struct StartupInfo {
            public int cb; public IntPtr reserved, desktop, title;
            public int x, y, xSize, ySize, xCountChars, yCountChars, fillAttribute, flags;
            public short showWindow, reserved2; public IntPtr reserved2Bytes, stdInput, stdOutput, stdError;
        }
        [StructLayout(LayoutKind.Sequential)]
        struct StartupInfoEx { public StartupInfo info; public IntPtr attributes; }
        [StructLayout(LayoutKind.Sequential)]
        struct ProcessInformation { public IntPtr process, thread; public int processId, threadId; }
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern IntPtr CreateFileW(string name, uint access, uint share, ref SecurityAttributes security, uint disposition, uint flags, IntPtr template);
        [DllImport("kernel32.dll", SetLastError = true)]
        static extern bool InitializeProcThreadAttributeList(IntPtr list, int count, int flags, ref IntPtr size);
        [DllImport("kernel32.dll", SetLastError = true)]
        static extern bool UpdateProcThreadAttribute(IntPtr list, int flags, IntPtr attribute, IntPtr value, IntPtr size, IntPtr previous, IntPtr returned);
        [DllImport("kernel32.dll")]
        static extern void DeleteProcThreadAttributeList(IntPtr list);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern bool CreateProcessW(string application, StringBuilder commandLine, IntPtr processAttributes, IntPtr threadAttributes, bool inherit, uint flags,
                                          IntPtr environment, string directory, ref StartupInfoEx startup, out ProcessInformation information);
        [DllImport("kernel32.dll", SetLastError = true)]
        static extern uint ResumeThread(IntPtr thread);
        [DllImport("kernel32.dll", SetLastError = true)]
        static extern bool TerminateProcess(IntPtr process, uint code);
        [DllImport("kernel32.dll")]
        static extern bool CloseHandle(IntPtr handle);
        static readonly IntPtr invalid = new IntPtr(-1);
        // A file (or NUL) opened so that a child can inherit the handle.
        static IntPtr Open(string name, uint access, uint disposition) {
            SecurityAttributes security = new SecurityAttributes();
            security.length = Marshal.SizeOf(typeof(SecurityAttributes));
            security.inherit = 1;
            // Shared for reading and writing: the launcher reads a helper's file while the helper still writes it.
            IntPtr handle = CreateFileW(name, access, 3, ref security, disposition, 0x80, IntPtr.Zero);
            if (handle == invalid) throw new Win32Exception(Marshal.GetLastWin32Error(), "could not open " + name);
            return handle;
        }
        // application: the program's full path. commandLine: the whole command line, the program first. The
        // program gets this process's environment. It is created suspended and let run only once the Process
        // object holds it, so that the object is this program whatever becomes of its id later.
        public static Process Start(string application, string commandLine, string directory, string outFile, string errFile) {
            IntPtr input = invalid, output = invalid, error = invalid, list = IntPtr.Zero, handles = IntPtr.Zero;
            bool listReady = false;
            try {
                input = Open("NUL", 0x80000000, 3);
                output = Open(outFile, 0x40000000, 2);
                error = Open(errFile, 0x40000000, 2);
                IntPtr size = IntPtr.Zero;
                InitializeProcThreadAttributeList(IntPtr.Zero, 1, 0, ref size);
                list = Marshal.AllocHGlobal(size);
                if (!InitializeProcThreadAttributeList(list, 1, 0, ref size)) throw new Win32Exception(Marshal.GetLastWin32Error());
                listReady = true;
                handles = Marshal.AllocHGlobal(3 * IntPtr.Size);
                Marshal.WriteIntPtr(handles, 0, input);
                Marshal.WriteIntPtr(handles, IntPtr.Size, output);
                Marshal.WriteIntPtr(handles, 2 * IntPtr.Size, error);
                // PROC_THREAD_ATTRIBUTE_HANDLE_LIST: of all the handles of this process that can be inherited, the
                // program gets these three only.
                if (!UpdateProcThreadAttribute(list, 0, new IntPtr(0x00020002), handles, new IntPtr(3 * IntPtr.Size), IntPtr.Zero, IntPtr.Zero)) throw new Win32Exception(Marshal.GetLastWin32Error());
                StartupInfoEx startup = new StartupInfoEx();
                startup.info.cb = Marshal.SizeOf(typeof(StartupInfoEx));
                // STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW, with SW_HIDE (0).
                startup.info.flags = 0x101;
                startup.info.showWindow = 0;
                startup.info.stdInput = input;
                startup.info.stdOutput = output;
                startup.info.stdError = error;
                startup.attributes = list;
                ProcessInformation information;
                // EXTENDED_STARTUPINFO_PRESENT | CREATE_NEW_CONSOLE | CREATE_SUSPENDED
                if (!CreateProcessW(application, new StringBuilder(commandLine), IntPtr.Zero, IntPtr.Zero, true, 0x00080014, IntPtr.Zero,
                                    String.IsNullOrEmpty(directory) ? null : directory, ref startup, out information)) {
                    throw new Win32Exception(Marshal.GetLastWin32Error(), "could not start " + application);
                }
                try {
                    Process started = Process.GetProcessById(information.processId);
                    IntPtr held = started.Handle;
                    if (held == IntPtr.Zero) throw new InvalidOperationException("no handle to the started program");
                    if (ResumeThread(information.thread) == 0xFFFFFFFF) throw new Win32Exception(Marshal.GetLastWin32Error());
                    return started;
                } catch {
                    // Never left behind suspended: it has not run a single instruction yet.
                    TerminateProcess(information.process, 1);
                    throw;
                } finally {
                    CloseHandle(information.thread);
                    CloseHandle(information.process);
                }
            } finally {
                if (listReady) DeleteProcThreadAttributeList(list);
                if (list != IntPtr.Zero) Marshal.FreeHGlobal(list);
                if (handles != IntPtr.Zero) Marshal.FreeHGlobal(handles);
                if (input != invalid) CloseHandle(input);
                if (output != invalid) CloseHandle(output);
                if (error != invalid) CloseHandle(error);
            }
        }
    }
}
'@
}
# Starts a helper that goes on after this run (the desktop logon, a viewer), its output in the file $out and its
# errors in $out.err. Start-Process gives such a child every handle of this process that can be inherited, and when
# a program reads this run's output through pipes (an MCP server, a script that captures `run --json`) those pipes
# are among them: the helper then keeps them open, and the reader, which reads to their end, gets this run's answer
# only when the helper is over (2026-12-08, I-221: an MCP vm_run answered when the desktop logon had ended, half a
# minute after the launcher). Taking the standard handles out of the inheritance is not enough: a .NET process holds
# a second handle to its output that can be inherited too. So the helper is started with a list of the handles it
# gets - its input (NUL) and its two files - and inherits nothing else. When that cannot be done it starts the old way.
function Start-HelperProcess([string]$file, [string[]]$arguments, [string]$out) {
    $ready = $false
    try { Use-LauncherHelper; $ready = $true } catch { }
    if ($ready) {
        $line = '"' + $file + '"' + $(if ($arguments.Count) { ' ' + ($arguments -join ' ') } else { '' })
        $directory = try { (Get-Location -PSProvider FileSystem).ProviderPath } catch { '' }
        try { return (Use-WintainerLanguage { [Wintainer.Launcher.Helper]::Start($file, $line, $directory, $out, ($out + '.err')) }) } catch { }
    }
    return (Use-WintainerLanguage { Start-Process -FilePath $file -ArgumentList $arguments -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput $out -RedirectStandardError ($out + '.err') })
}
# Whether no workspace broker runs on this PC at all: no \\.\pipe\dbi-workspace-* (dbictl names each root's broker
# pipe so, workspace_broker.cpp pipe_name; the broker holds it for its whole life). Listing the pipes does not connect,
# so it never takes a broker's one pipe instance. $false whenever it cannot be told; the caller then asks dbictl,
# which waits up to 10 s for a broker that is not there.
function Test-NoBroker {
    $pipes = $null
    try { $pipes = @([IO.Directory]::GetFiles('\\.\pipe\')) } catch { return $false }
    return -not @($pipes | Where-Object { $_ -like '*\dbi-workspace-*' }).Count
}
# A workspace's record file as the broker last wrote it (read only), or $null.
function Get-WorkspaceRecord([string]$wid) {
    if ($wid -notmatch '^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$') { return $null }
    $file = Join-Path $Root "workspaces\$wid.json"
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { return $null }
    $r = try { Get-Content -LiteralPath $file -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
    if ($r -and $r.kind -eq 'dbi.workspace' -and [string]$r.id -eq $wid) { return $r }
    return $null
}
function Invoke-Dbictl([string[]]$arguments, [switch]$NoBrokerRestart) {
    # Without any broker on this PC, the workspace requests that never start one (all but start, image-retire and
    # reconcile; workspace_broker.cpp) get dbictl's own answer at once instead of after its 10 s wait.
    if ($arguments.Count -ge 2 -and $arguments[0] -eq 'workspace' -and
        $arguments[1] -in 'list', 'status', 'stop', 'shutdown', 'control', 'shares', 'share', 'unshare', 'window', 'image-cleanup-plan' -and (Test-NoBroker)) {
        $text = '{"ok":false,"error":{"code":"broker_unavailable","message":"No workspace broker is listening"}}'
        return [pscustomobject]@{ Code = 3; Text = $text; Json = ($text | ConvertFrom-Json) }
    }
    # dbictl reports refusals as JSON on stderr; under 'Stop' Windows PowerShell would throw the
    # first stderr line instead of returning it.
    $ErrorActionPreference = 'Continue'
    # dbictl writes UTF-8. Windows PowerShell decodes a native program's output with [Console]::OutputEncoding, the
    # console code page (949 on Korean Windows): there a Korean name such as 보고서 swallows its closing quote and the
    # JSON does not parse (a teammate's run, 2026-11-07). UTF-8 for this call only; the console's own is put back.
    $previousEncoding = $null
    try { $previousEncoding = [Console]::OutputEncoding; [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false) } catch { $previousEncoding = $null }
    # dbictl (and DbiView, which `workspace window` starts) get the launcher's language and theme; put back afterwards.
    $langBefore = [Environment]::GetEnvironmentVariable('WINTAINER_LANG', 'Process')
    $themeBefore = [Environment]::GetEnvironmentVariable('WINTAINER_THEME', 'Process')
    try {
        [Environment]::SetEnvironmentVariable('WINTAINER_LANG', $script:WintainerLang, 'Process')
        if ($script:WintainerTheme) { [Environment]::SetEnvironmentVariable('WINTAINER_THEME', $script:WintainerTheme, 'Process') }
        $out = & $dbictl @arguments 2>&1 | ForEach-Object { "$_" } | Out-String
        $code = $LASTEXITCODE
    } finally {
        [Environment]::SetEnvironmentVariable('WINTAINER_LANG', $langBefore, 'Process')
        [Environment]::SetEnvironmentVariable('WINTAINER_THEME', $themeBefore, 'Process')
        if ($previousEncoding) { try { [Console]::OutputEncoding = $previousEncoding } catch {} }
    }
    $json = $null
    try { $json = $out | ConvertFrom-Json } catch {}
    # This root's broker is another dbictl build (e.g. Wintainer was updated while it ran; a broker older than
    # the check rejects the client_binary field). It is shut down only when no workspace runs (the broker
    # itself refuses otherwise), then the command runs once more against a broker of this build.
    $foreign = ($json -and $json.error.code -eq 'broker_version_mismatch') -or $out -match 'Unexpected request field: client_binary'
    if ($foreign -and -not $NoBrokerRestart -and -not $script:foreignBrokerKept -and $arguments[0] -eq 'workspace' -and $arguments[1] -ne 'shutdown') {
        $sh = Invoke-Dbictl @('workspace', 'shutdown', '--root', $Root, '--confirm-stop') -NoBrokerRestart
        if ($sh.Json -and $sh.Json.ok) {
            Say (L '이 작업 폴더의 브로커가 다른 버전의 Wintainer였습니다. 종료하고 이 버전으로 다시 시도합니다.' "This work folder's broker was another Wintainer version. It was shut down; trying again with this version.")
            Start-Sleep -Seconds 2
            # image-cleanup-plan does not start a broker; a dry-run reconcile does and deletes nothing.
            if ($arguments[1] -eq 'image-cleanup-plan') { $null = Invoke-Dbictl @('workspace', 'reconcile', '--root', $Root, '--dry-run') -NoBrokerRestart }
            return Invoke-Dbictl $arguments -NoBrokerRestart
        }
        $script:foreignBrokerKept = $true
        Say (L '이 작업 폴더의 브로커가 다른 버전의 Wintainer입니다. 켜진 작업 환경을 모두 끈 뒤(stop) 다시 실행하세요.' "This work folder's broker is another Wintainer version. Stop every running VM, then run this again.")
    }
    return [pscustomobject]@{ Code = $code; Text = $out; Json = $json }
}
function Resolve-Id {
    if ($Id) {
        # dbictl takes only the canonical (lower-case) form of an id.
        if ($Id -match '^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$') { return $Id.ToLowerInvariant() }
        # A name or the first characters of an id, as docker takes them.
        return [string](Find-OneWorkspace $Id @(Get-AllWorkspaces)).id
    }
    if (Test-Path -LiteralPath $idFile) { return (Get-Content -LiteralPath $idFile -Raw).Trim() }
    throw (L "VM을 정하지 않았고 마지막으로 켠 VM 기록도 없습니다. VM 이름이나 ID를 주세요(예: $frontEnd stop <VM>)." "No VM was given and there is no last started VM. Give a VM name or ID (for example $frontEnd stop <VM>).")
}
function Test-Ended([string]$state) { return $state -in 'Stopped', 'Failed', 'Rejected', 'Released' }
# The VMs a name or an id prefix names: an exact name first (letter case aside), else ids that begin with it
# (3 characters or more). Among several, the ones still running win.
function Find-Workspace([string]$key, $rows) {
    $rows = @($rows | Where-Object { $_ -and $_.id })
    $found = @($rows | Where-Object { [string]$_.label -and [string]$_.label -ieq $key })
    if (-not $found.Count -and $key -match '^[0-9a-fA-F-]{3,36}$') {
        $prefix = $key.ToLowerInvariant()
        $found = @($rows | Where-Object { ([string]$_.id).StartsWith($prefix) })
    }
    # Among several: the ones that really run, then records a restart or a crash left (NeedsReconcile: no VM is
    # behind them any more), then the ended ones. A NeedsReconcile record used to count as running, so a new VM of
    # its name made every command by that name ambiguous (host-safety review 2026-11-17, the user PC's `bugkd`).
    $running = @($found | Where-Object { -not (Test-Ended ([string]$_.state)) -and [string]$_.state -ne 'NeedsReconcile' })
    # Emitted one by one: callers collect them with @() (a returned array would arrive nested as one object).
    if ($running.Count) { return $running }
    $left = @($found | Where-Object { [string]$_.state -eq 'NeedsReconcile' })
    if ($left.Count) { return $left }
    return $found
}
function Find-OneWorkspace([string]$key, $rows) {
    $found = @(Find-Workspace $key $rows)
    if ($found.Count -eq 1) { return $found[0] }
    if ($found.Count -gt 1) {
        throw ((L "'{0}'에 맞는 VM이 여럿입니다: {1}. ID를 더 길게 주세요." "More than one VM matches '{0}': {1}. Give more of the ID.") -f $key, ((@($found) | ForEach-Object { ([string]$_.id).Substring(0, 12) }) -join ', '))
    }
    throw (L "'$key'에 맞는 VM이 없습니다(wintainer ps -a 로 확인하세요)." "No VM matches '$key' (see wintainer ps -a).")
}
# The label a -Name becomes (Request-Workspace sends the same): control characters and double quotes out, 64 at most.
function Get-NameLabel([string]$name) {
    $label = ($name -replace '[\x00-\x1f]', ' ' -replace '"', "'").Trim()
    if ($label.Length -gt 64) { $label = $label.Substring(0, 64) }
    return $label
}
# A name names one running VM (user PC 2026-11-16: a second `run --name bug1` made a second VM of that name, and every
# later command by that name ended with "more than one VM matches"). Only VMs that still run count: a stopped VM is a
# record and its name is free again; without a broker nothing runs. Not a lock: two runs at the same moment can both pass.
function Assert-NameFree([string]$name) {
    $label = Get-NameLabel $name
    if (-not $label) { return }
    $rows = Get-Workspaces
    if ($null -eq $rows) { return }
    $same = @($rows | Where-Object { $_ -and [string]$_.label -ieq $label -and [string]$_.state -notin 'Stopped', 'Failed', 'Rejected', 'Released', 'NeedsReconcile' })
    if (-not $same.Count) { return }
    throw ((L "'{0}' 이름의 VM이 이미 켜져 있습니다(ID {1}). 다른 이름을 주거나 그 VM을 먼저 끄세요({2} stop {1})." "A VM named '{0}' already runs (ID {1}). Give another name, or stop that VM first ({2} stop {1}).") -f $label, ([string]$same[0].id).Substring(0, 12), $frontEnd)
}
# ---- kept VMs (D-20261209-03) ----
# A kept VM's name as dbictl takes it (workspace.hpp valid_kept_name): lower case, 1 to 32 of a-z, 0-9, '-' and '_',
# starting with a letter or a digit. $null when the text cannot be one.
function Get-KeptName([string]$name) {
    $n = ([string]$name).Trim().ToLowerInvariant()
    if ($n -cmatch '^[a-z0-9][a-z0-9_-]{0,31}$') { return $n }
    return $null
}
# The kept VMs of this root, from the broker when one runs, else from its record files (dbictl does both; nothing is
# started for it). Emitted one by one (collect with @()); $script:keptUnknown says the list could not be read.
function Get-KeptVms {
    $script:keptUnknown = $false
    $r = Invoke-Dbictl @('workspace', 'kept', '--root', $Root)
    if (-not $r.Json -or -not $r.Json.ok) { $script:keptUnknown = $true; return }
    # No broker runs for this work folder (dbictl answered from the record files): a record that still says its VM
    # runs was cut off together with its broker (a restart of the PC, a broker that was ended). It is listed as cut
    # off; the next start of it lets the broker settle the record, and the disk stays.
    $fromFiles = ($r.Json.result.broker -eq $false)
    @($r.Json.result.kept | Where-Object { $_ -and $_.name } | ForEach-Object {
        if ($fromFiles -and [string]$_.state -in 'running', 'creating') { $_.state = 'needs_reconcile' }
        $_ })
}
function Find-KeptVm([string]$name) {
    $n = Get-KeptName $name
    if (-not $n) { $script:keptUnknown = $false; return $null }
    return @(Get-KeptVms | Where-Object { [string]$_.name -ceq $n }) | Select-Object -First 1
}
# What a kept VM's state means, for the lists.
function Get-KeptStateText($kept) {
    if ($kept.error) { return (L "기록을 읽지 못함($($kept.error))" "record unreadable ($($kept.error))") }
    switch ([string]$kept.state) {
        'stopped' { return (L '꺼짐(디스크 보관)' 'stopped (disk kept)') }
        'running' { return (L '켜짐' 'running') }
        'creating' { return (L '처음 켜는 중' 'first start') }
        'needs_reconcile' { return (L '끊김(디스크 보관, 다음 start 가 정리)' 'cut off (disk kept; the next start settles it)') }
        'lost' { return (L '디스크 없음(rm 으로 지우기)' 'disk gone (remove it with rm)') }
        default { return [string]$kept.state }
    }
}
# The images kept VMs hold: a kept VM's disk hangs on the layer of the image it was made on, so that image stays
# while the VM exists (dbictl refuses its retirement too: kept_vms_on_image). Read from this root's kept records,
# read only. Unknown: a record that cannot be read or names no image yet - every image then counts as held.
function Get-KeptPins {
    $rows = @(); $keys = @(); $unknown = $false
    $dir = Join-Path $Root 'kept'
    if (Test-Path -LiteralPath $dir -PathType Container) {
        foreach ($f in @(Get-ChildItem -LiteralPath $dir -Filter 'vm-*.json' -File -ErrorAction SilentlyContinue)) {
            $r = try { Get-Content -LiteralPath $f.FullName -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
            $key = if ($r -and [string]$r.image_key -cmatch '^[0-9a-f]{64}$') { [string]$r.image_key } else { '' }
            if ($key) { $keys += $key } else { $unknown = $true }
            $rows += [pscustomobject]@{ Name = $(if ($r -and $r.name) { [string]$r.name } else { $f.BaseName.Substring(3) })
                State = $(if ($r) { [string]$r.state } else { '' }); ImageKey = $key; Readable = [bool]$r }
        }
    }
    return [pscustomobject]@{ Rows = @($rows); Names = @($rows | ForEach-Object Name); Keys = @($keys | Select-Object -Unique); Unknown = $unknown }
}
function Test-KeptPinned($pins, [string]$key) { return [bool]($pins -and @($pins.Rows).Count -and ($pins.Unknown -or $key -in @($pins.Keys))) }
# A kept VM whose VM a restart or a crash ended waits for the broker's reconcile, which leaves its disk alone. This
# asks for exactly that: with no storage listed, the broker settles records whose disk is kept or already gone and
# deletes nothing (workspace.cpp reconcile, expect_storages).
function Resolve-KeptRecords {
    $r = Invoke-Dbictl @('workspace', 'reconcile', '--root', $Root, '--confirm-delete-storage', '--expect-storages', 'none')
    return [bool]($r.Json -and $r.Json.ok)
}
# Why dbictl did not remove a kept VM, in words.
function Get-KeptRemoveAdvice([string]$name, $result) {
    $reason = [string]$result.outcome.reason
    if (-not $reason -and $result.outcome.error) { $reason = [string]$result.outcome.error.code }
    switch ($reason) {
        'vm_present' { return (L "'$name' 의 VM이 아직 켜져 있습니다. 먼저 끄세요($frontEnd stop $name)." "The VM of '$name' still runs. Stop it first ($frontEnd stop $name).") }
        'storage_delete_unverified' { return (L "이 Windows 빌드($(Get-OsId))에서 디스크 삭제는 아직 시험 단계입니다. --trial 을 붙여 다시 실행하세요($frontEnd rm $name --trial)." "On this Windows build ($(Get-OsId)) the disk delete is still a trial. Run it again with --trial ($frontEnd rm $name --trial).") }
        'windows_sandbox_running' { return (L "Windows Sandbox가 켜져 있어 지우지 않았습니다. Sandbox를 닫은 뒤 다시 실행하세요." "Windows Sandbox runs, so nothing was deleted. Close it, then run this again.") }
        'record_identity_incomplete' { return (L "'$name' 의 기록에 마지막으로 켜진 VM의 ID가 없어, 그 VM이 꺼졌는지 확인할 수 없습니다. 지우지 않았습니다." "The record of '$name' does not name the VM that last ran on its disk, so it cannot be checked that the VM is gone. Nothing was deleted.") }
        'record_not_bound_to_image' { return (L "'$name' 이 만들어진 이미지가 이 작업 폴더에 없어 디스크가 이 제품 것인지 확인할 수 없습니다. 지우지 않았습니다." "The image '$name' was made on is not in this work folder, so its disk cannot be checked as this product's. Nothing was deleted.") }
        default { return (L "'$name' 을 지우지 못했습니다($reason). 지워진 것은 없습니다." "Could not remove '$name' ($reason). Nothing was deleted.") }
    }
}

# Every record of this root: from the broker when it runs, else the record files it keeps (read only). Emitted one
# by one (collect with @()). $script:workspacesFromFiles says which (the files hold the last state the broker wrote).
function Get-AllWorkspaces {
    $script:workspacesFromFiles = $false
    $ws = try { Get-Workspaces } catch { $null }
    if ($null -ne $ws) { return $ws }
    $script:workspacesFromFiles = $true
    $dir = Join-Path $Root 'workspaces'
    if (-not (Test-Path -LiteralPath $dir)) { return }
    Get-ChildItem -LiteralPath $dir -Filter '*.json' -File -ErrorAction SilentlyContinue | ForEach-Object {
        try { $r = Get-Content -LiteralPath $_.FullName -Raw -Encoding UTF8 | ConvertFrom-Json; if ($r.kind -eq 'dbi.workspace') { $r } } catch {} }
}
# "3분 전" from an ISO 8601 UTC time.
function Format-Age([string]$at, [datetime]$now = (Get-Date).ToUniversalTime()) {
    $t = [datetime]::MinValue
    if (-not [datetime]::TryParse($at, [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]'AdjustToUniversal, AssumeUniversal', [ref]$t)) { return '' }
    $s = ($now - $t).TotalSeconds
    if ($s -lt 60) { return (L '방금' 'just now') }
    if ($s -lt 3600) { return (L '{0}분 전' '{0} min ago') -f [int][Math]::Floor($s / 60) }
    if ($s -lt 86400) { return (L '{0}시간 전' '{0} h ago') -f [int][Math]::Floor($s / 3600) }
    return (L '{0}일 전' '{0} days ago') -f [int][Math]::Floor($s / 86400)
}
# One row of `ps`.
function ConvertTo-PsRow($w, [datetime]$now = (Get-Date).ToUniversalTime()) {
    $attached = @($w.host_shares | Where-Object { $_ -and $_.state -eq 'Attached' }).Count
    $row = [ordered]@{}
    $row['VM ID'] = ([string]$w.id).Substring(0, [Math]::Min(12, ([string]$w.id).Length))
    $row[(L '이름' 'NAME')] = [string]$w.label
    $row[(L '상태' 'STATE')] = [string]$w.state
    $row[(L '만든 때' 'CREATED')] = Format-Age ([string]$w.created_at) $now
    $row[(L '메모리' 'MEMORY')] = $(if ($w.memory_mb) { "$($w.memory_mb)MB" } else { '' })
    $row[(L '네트워크' 'NETWORK')] = $(if ($w.network) { [string]$w.network } else { 'none' })
    $row[(L '붙인 것' 'MOUNTS')] = $attached
    [pscustomobject]$row
}
function Get-State([string]$wid) {
    $r = Invoke-Dbictl @('workspace', 'status', '--root', $Root, '--id', $wid)
    if ($r.Json -and $r.Json.ok) { return $r.Json.result }
    return $null
}
function Open-Viewer([string]$wid) {
    $out = Join-Path $logDir ("viewer-{0:yyyyMMdd-HHmmss}.json" -f (Get-Date))
    # Default (D-20261029-02): DbiView, our own window. It shows the desktop the AI works on over
    # the agent's live-view channel and sends mouse and keyboard back; no RDP logon, so every
    # workspace can have its window open at once and opening it changes nothing in the guest.
    if (-not $RdpViewer -and -not $SeparateSession) {
        $r = Invoke-Dbictl @('workspace', 'window', '--root', $Root, '--id', $wid, '--report', ($out -replace '\.json$', '-dbiview.json'))
        if (-not $r.Json -or -not $r.Json.ok) { throw (L "창을 열지 못했습니다: $($r.Text.Trim())" "Could not open the window: $($r.Text.Trim())") }
        if ($r.Json.already_open) { Say (L '이미 열린 창을 앞으로 가져왔습니다.' 'The window was already open; it was brought to the front.') }
        else { Say (L "창을 열었습니다(DbiView pid $($r.Json.viewer_pid)). AI가 일하는 화면이 그대로 보이고, 창을 닫아도 VM과 AI 작업은 계속됩니다." "The window is open (DbiView pid $($r.Json.viewer_pid)). It shows the screen the AI works on; closing it does not stop the VM or the AI work.") }
        return $null
    }
    # -RdpViewer (D-20261029-01, Windows Sandbox's way): the window signs in with the console
    # account and the AI agent moves onto that desktop, so window and AI share one screen.
    # The first such window resets the AI desktop (programs it started before are closed),
    # which is why `start` opens it right away. -SeparateSession keeps the older separate
    # DbiViewer session instead.
    $viewerArgs = @('workspace', 'viewer', '--root', "`"$Root`"", '--id', $wid)
    if (-not $SeparateSession) { $viewerArgs += '--console' }
    $p = Start-HelperProcess $dbictl $viewerArgs $out
    if ($SeparateSession) { Say (L "창을 여는 중입니다(별도 세션, dbictl pid $($p.Id)). 창을 닫으면 그 세션만 로그오프되고 VM은 계속 돕니다." "Opening the window (a separate session, dbictl pid $($p.Id)). Closing it logs off only that session; the VM keeps running.") }
    else { Say (L "창을 여는 중입니다(AI와 같은 바탕화면, dbictl pid $($p.Id)). 창을 닫아도 VM과 AI 작업은 계속됩니다." "Opening the window (the same desktop as the AI, dbictl pid $($p.Id)). Closing it does not stop the VM or the AI work.") }
    return $p
}
# The logged-on desktop (D-20261029-03): by default the guest's own console logon (`workspace desktop-logon`,
# D-20261105-03 (b), I-156); with -DesktopVia viewer a hidden one-time logon (`workspace viewer --console --hidden`)
# whose session then moves to the guest console, where DbiView shows it. One workspace per host can
# have it (I-99); the others stay in the composed app-window view. Not while the user's own Windows
# Sandbox runs (host-safety, D-20261029-03).
#
# Returns { skipped = <reason> } when it does not try (qualify records that as "not tested", not as a failure).
# Whether a desktop result is the VM's refusal of a Windows part it has no analyzed row for (D-20261129-01), in every
# shape it comes in: the VM's own logon (logon.error, or console_logon_part_unverified when the desktop it was to
# report had gone), a dbictl error object or string, and the viewer way, where dbictl carries the VM's word only
# inside its message (viewer_credential_failed ... guest_error="viewer_part_unverified").
function Test-PartUnverified($r) {
    if (-not $r) { return $false }
    foreach ($t in @([string]$r.logon.error, [string]$r.error.code, [string]$r.error.message, $(if ($r.error -is [string]) { $r.error } else { '' }))) {
        if ($t -match 'viewer_part_unverified|console_logon_part_unverified') { return $true }
    }
    return $false
}
# Whether a desktop logon that was waited for left the VM without the desktop that was asked for: the start is then
# only partly done (exit code 3, which the overview shows). Not when it was not tried at all - the user's Sandbox
# runs, or another VM holds this PC's one desktop: that is said, and usual for a second VM. No result at all counts
# as missing.
function Test-DesktopMissing($r) {
    if ($r -and $r.skipped) { return $false }
    return (-not ($r -and $r.console_attached -and -not $r.hidden_logon_incomplete))
}
# What a start says about the logged-on desktop in its --json answer, from what Start-Desktop ended with: preparing
# (the logon was started and goes on after this run; --wait-desktop waits for it), skipped (not tried), failed, ready.
function Get-DesktopState($r) {
    if ($r -and $r.pending) { return 'preparing' }
    if ($r -and $r.skipped) { return 'skipped' }
    if (Test-DesktopMissing $r) { return 'failed' }
    return 'ready'
}
# -AcceptUnverifiedPart: this caller takes a Windows part the VM has no analyzed row for (D-20261129-01). The VM
# refuses the logon there otherwise (viewer_part_unverified). Given by qualify, whose hold follows, and by a start on
# a PC whose qualification record shows that hold passed with the oobe\UserOOBE.dll of now (Get-QualifiedDesktop).
function Start-Desktop([string]$wid, [switch]$Wait, [string]$Size, [switch]$AcceptUnverifiedPart) {
    # -Resolution: the size is set once the logon is done (the RDP takeover needs that desktop; the virtual monitor is
    # simply set after it rather than during the logon), so the logon is waited for.
    if ($Size) { $Wait = [switch]$true }
    # What this call ended with (the logon result, or { skipped }), for a caller that judges it: with -Size the
    # function returns the resolution's result instead.
    $script:lastDesktop = $null
    # The user's Sandbox itself (its VM or app process); a viewer client alone may be Wintainer's own. When the
    # compute systems cannot be listed the desktop is skipped too: that costs only the app-window view.
    $sp = Get-SandboxPresence
    if ($sp.Session) {
        Say (L '사용자 Windows Sandbox가 실행 중이라 진짜 바탕화면은 건너뜁니다(앱 창 보기로 씁니다).' "The user's Windows Sandbox is running, so the logged-on desktop is skipped (the app-window view is used).")
        $script:lastDesktop = [pscustomobject]@{ skipped = 'user_sandbox_running' }
        return $script:lastDesktop
    }
    if ($sp.Hcs -ne 'ok') {
        Say (L 'VM 목록(HCS)으로 사용자 Windows Sandbox가 없는지 확인하지 못해 진짜 바탕화면은 건너뜁니다(앱 창 보기로 씁니다).' "The VM list (HCS) could not show that no Windows Sandbox of the user runs, so the logged-on desktop is skipped (the app-window view is used).")
        $script:lastDesktop = [pscustomobject]@{ skipped = 'sandbox_presence_unknown' }
        return $script:lastDesktop
    }
    $list = Invoke-Dbictl @('workspace', 'list', '--root', $Root)
    if ($list.Json -and $list.Json.ok) {
        # Live holders only, as the broker counts them (workspace.cpp terminal()): a NeedsReconcile record left by a
        # host restart or a broker restart still names its old claim but holds nothing (I-140).
        $holder = @($list.Json.result.workspaces | Where-Object { $_.id -ne $wid -and $_.state -notin 'Stopped', 'Failed', 'NeedsReconcile' -and $_.viewer_session })
        if ($holder.Count) {
            Say (L "작업 환경 $($holder[0].id)이 진짜 바탕화면을 쓰고 있어 이 VM은 앱 창 보기로 둡니다(호스트당 하나, I-99). 그 VM을 끄면 wintainer desktop <이 VM> 으로 받을 수 있습니다." "VM $($holder[0].id) has the logged-on desktop, so this VM stays in the app-window view (one per PC, I-99). After that VM is stopped, wintainer desktop <this VM> gives it the desktop.")
            $script:lastDesktop = [pscustomobject]@{ skipped = 'held_by_other_workspace'; holder = [string]$holder[0].id }
            return $script:lastDesktop
        }
    }
    $out = Join-Path $logDir ("desktop-{0:yyyyMMdd-HHmmss}.json" -f (Get-Date))
    $logonArgs = if ($DesktopVia -eq 'viewer') { @('workspace', 'viewer', '--root', "`"$Root`"", '--id', $wid, '--console', '--hidden') }
                 else { @('workspace', 'desktop-logon', '--root', "`"$Root`"", '--id', $wid) + @(if ($AcceptUnverifiedPart) { '--accept-unverified-part' }) }
    $p = Start-HelperProcess $dbictl $logonArgs $out
    Say (L "진짜 바탕화면을 준비합니다(약 1분, 화면에는 아무것도 뜨지 않습니다). 끝나면 창이 바탕화면으로 바뀝니다. 기록: $out" "Preparing the logged-on desktop (about a minute; nothing shows on the screen meanwhile). The window then turns into the desktop. Record: $out")
    # Not waited for: the logon goes on after this run (Get-DesktopState says so in a start's --json answer).
    $script:lastDesktop = [pscustomobject]@{ pending = $true; report_file = $out }
    if ($Wait) {
        $null = $p.WaitForExit(600000)
        $r = $null
        # -Encoding UTF8: dbictl's redirected output is UTF-8 without a BOM, which Get-Content would read as ANSI.
        try { $r = Get-Content -LiteralPath $out -Raw -Encoding UTF8 | ConvertFrom-Json } catch {}
        # A refusal is JSON on stderr ({ok:false, error:{code,...}}): kept so the caller can name it.
        if (-not $r) { try { $r = Get-Content -LiteralPath ($out + '.err') -Raw -Encoding UTF8 | ConvertFrom-Json } catch {} }
        if ($r) { $r | Add-Member -NotePropertyName report_file -NotePropertyValue $out -Force }
        $script:lastDesktop = $r
        if ($r -and $r.already_logged_on -and $r.console_attached) { Say (L '이 VM은 이미 진짜 바탕화면입니다.' 'This VM already has the logged-on desktop.') }
        elseif ($r -and $r.already_logged_on) { Say (L '이 VM은 이미 로그인돼 있지만 콘솔에 붙어 있지 않습니다(앱 창 보기로 씁니다).' 'This VM is already logged on, but not on the console (the app-window view is used).') }
        elseif ($r -and $r.console_attached -and -not $r.hidden_logon_incomplete) { Say ((L '진짜 바탕화면 준비 완료({0:N0}초).' 'The logged-on desktop is ready ({0:N0} s).') -f ($r.elapsed_ms / 1000)) }
        elseif (Test-PartUnverified $r) {
            $partKo = "바탕화면이 기대는 Windows 구성요소(oobe\UserOOBE.dll 또는 빌드 계열)가 이 Wintainer 판이 확인해 둔 것이 아니고(Windows 업데이트로 바뀐 경우), 이 PC에서 바탕화면이 유지되는지도 아직 보지 않아 VM이 바탕화면 로그온을 받지 않았습니다. 앱 창 보기는 그대로 됩니다. "
            $partEn = "The Windows part the desktop depends on (oobe\UserOOBE.dll, or the build family) is not one this Wintainer version has checked (a Windows update changed it), and this PC has not yet seen the desktop hold with it, so the VM did not take the desktop logon. The app-window view still works. "
            # The viewer way of logging on (-DesktopVia viewer, and the RDP window) never takes such a part: only the VM's own logon does.
            if ($DesktopVia -eq 'viewer') { Say (L ($partKo + "-DesktopVia viewer 로는 이런 구성요소에서 바탕화면을 열 수 없습니다. 이 VM을 끈 뒤 그 옵션 없이 wintainer qualify 를 한 번 하세요(약 15분).") ($partEn + "-DesktopVia viewer cannot open the desktop on such a part. Stop this VM and run wintainer qualify once without that option (about 15 minutes).")) }
            else { Say (L ($partKo + "이 VM을 끈 뒤 wintainer qualify 를 한 번 하면(약 15분) 그다음부터 바탕화면을 씁니다.") ($partEn + "Stop this VM and run wintainer qualify once (about 15 minutes); after that the desktop is used.")) }
        }
        else { Say (L "진짜 바탕화면을 만들지 못했습니다. 앱 창 보기는 그대로 됩니다. 결과: $out" "Could not make the logged-on desktop. The app-window view still works. Result: $out") }
        # The self logon (D-20261105-03 (b)): an undone autologon left in the guest, or a result never confirmed (the VM keeps
        # this PC's one desktop so no other VM tries; stopping it ends that).
        if ($r -and $r.cleanup_incomplete) { Say (L "주의: VM 안의 자동 로그온 정리가 끝나지 않았습니다(결과: $out). 이 VM은 다 쓰면 끄세요." "Note: the automatic logon inside the VM was not fully undone (result: $out). Stop this VM when you are done with it.") }
        if ($r -and $r.claim_held_uncertain) { Say (L "바탕화면 로그온 결과를 확인하지 못했습니다. 다른 VM이 시도하지 않도록 이 VM이 바탕화면 자리를 계속 잡습니다(끄면 풀립니다)." "The desktop logon result could not be confirmed. This VM keeps the desktop slot so that no other VM tries (stopping it frees the slot).") }
        if ($Size -and $ResolutionVia -eq 'rdp') {
            if ($r -and ($r.console_attached -or $r.already_logged_on) -and -not $r.hidden_logon_incomplete) { return (Start-Resolution $wid $Size) }
            Say (L "해상도는 바꾸지 않았습니다: 진짜 바탕화면이 먼저 있어야 합니다." "The resolution was not changed: the logged-on desktop must come first.")
        }
        return $r
    }
    return $p
}
# The other live workspace that holds this host's logged-on desktop (its viewer_session), or $null. Live as the
# broker counts it (workspace.cpp terminal()).
function Get-DesktopHolder([string]$wid) {
    $list = Invoke-Dbictl @('workspace', 'list', '--root', $Root)
    if (-not ($list.Json -and $list.Json.ok)) { throw (L "VM 목록을 읽지 못했습니다: $($list.Text)" "Could not read the VM list: $($list.Text)") }
    $holder = @($list.Json.result.workspaces | Where-Object { $_.id -ne $wid -and $_.state -notin 'Stopped', 'Failed', 'NeedsReconcile' -and $_.viewer_session }) | Select-Object -First 1
    if ($holder) { return [string]$holder.id }
    return $null
}
# The logged-on desktop handed over (D-20261104-04): the holder's agent logs its console account's session off
# (console_logoff, asked again until it reports no such session: the agent itself may restart on the way,
# WorkspaceSession starts it again in the console session), and on "gone" the broker frees the holder's claim.
# A viewer window open on the holder is refused by the broker (viewer_busy): it stops here, nothing logged off.
# Returns Released, Reason, Seconds.
function Release-DesktopHolder([string]$holder, [int]$waitSeconds = 90, [int]$pollSeconds = 3) {
    $t0 = Get-Date
    $deadline = $t0.AddSeconds($waitSeconds)
    $reason = 'no_answer'
    while ((Get-Date) -lt $deadline) {
        $r = $null
        try { $r = Control $holder @{ cmd = 'console_logoff' } 'console-logoff' }
        catch {
            $m = $_.Exception.Message
            if ($m -match 'viewer_busy') {
                return [pscustomobject]@{ Released = $false; Seconds = 0
                    Reason = (L '그 VM의 바탕화면을 창(또는 -Resolution 연결)이 쓰고 있습니다. 창을 닫거나, -Resolution으로 켰다면 그 VM을 끈 뒤 다시 하세요' 'A window (or a -Resolution connection) uses that VM desktop. Close the window, or if it was started with -Resolution, stop that VM, then try again') }
            }
            # The agent between sessions (its session ended, WorkspaceSession starts it again): asked again.
            # Anything else (the guest refused the logoff, the VM is not running) stops here with its code.
            if ($m -match 'guest connection|guest_reply_failed|guest_command_timeout|Helper returned no reply') { $reason = 'agent_restarting' }
            else {
                $code = if ($m -match '"error"\s*:\s*"([a-z_]+)"') { $Matches[1] } elseif ($m -match '"code"\s*:\s*"([a-z_]+)"') { $Matches[1] } else { 'control_failed' }
                $win32 = if ($m -match '"win32"\s*:\s*(\d+)') { (L " Windows 오류 $($Matches[1])" " Windows error $($Matches[1])") } else { '' }
                return [pscustomobject]@{ Released = $false; Reason = "$code$win32"; Seconds = ((Get-Date) - $t0).TotalSeconds }
            }
        }
        if ($r -and $r.reply -and $r.reply.gone -eq $true) {
            # Released when the broker cleared the claim now, or the record holds none any more.
            $state = Invoke-Dbictl @('workspace', 'status', '--root', $Root, '--id', $holder)
            $held = if ($state.Json -and $state.Json.ok) { $state.Json.result.viewer_session } else { 'unknown' }
            $seconds = ((Get-Date) - $t0).TotalSeconds
            if ($r.desktop_released -or -not $held) { return [pscustomobject]@{ Released = $true; Reason = ''; Seconds = $seconds } }
            return [pscustomobject]@{ Released = $false; Reason = (L "세션은 끝났지만 바탕화면 자리가 남아 있습니다: $($held | ConvertTo-Json -Compress)" "The session ended, but the desktop slot is still held: $($held | ConvertTo-Json -Compress)"); Seconds = $seconds }
        }
        if ($r -and $r.reply -and $r.reply.error) { $reason = [string]$r.reply.error }
        elseif ($r) { $reason = 'logging_off' }
        Start-Sleep -Seconds $pollSeconds
    }
    return [pscustomobject]@{ Released = $false; Reason = (L "시간 안에 끝나지 않음($reason)" "Not done in time ($reason)"); Seconds = ((Get-Date) - $t0).TotalSeconds }
}
# -Resolution (P2-GUI-05): a hidden RDP client takes the logged-on desktop over at WxH and stays while the VM
# runs. Started WITHOUT output redirection: a redirected child inherits this launcher's output handles, and
# this one lives as long as the VM, so a caller reading the launcher's output would wait for it (2026-11-02).
# dbictl writes its result to the --report file instead.
function Start-Resolution([string]$wid, [string]$size) {
    $report = Join-Path $logDir ("resolution-{0:yyyyMMdd-HHmmss}.json" -f (Get-Date))
    # The question file is named like every request of this process and removed when the wait is over (see Wait-Agent).
    $file = Join-Path $logDir ("action-info-{0}-{1:HHmmss}.json" -f $PID, (Get-Date))
    [IO.File]::WriteAllText($file, '{"cmd":"info"}', (New-Object Text.UTF8Encoding($false)))
    try {
        # The session before the takeover: a session an earlier takeover left disconnected is remote already, so
        # success also needs its display epoch to move (dbictl's takeover_ready makes the same comparison).
        $before = Invoke-Dbictl @('workspace', 'control', '--root', $Root, '--id', $wid, '--action', $file)
        $baseline = if ($before.Json -and $before.Json.ok -and $before.Json.result.reply.ok) { $before.Json.result.reply } else { $null }
        $p = Use-WintainerLanguage { Start-Process -FilePath $dbictl -PassThru -WindowStyle Hidden -ArgumentList @('workspace', 'viewer', '--root', "`"$Root`"",
            '--id', $wid, '--console', '--hidden', '--resolution', $size, '--report', "`"$report`"") }
        Say (L "화면을 $size 로 바꿉니다: 숨긴 RDP 연결이 진짜 바탕화면을 그 크기로 이어받아 VM이 도는 동안 유지합니다(끄면 함께 끝남, RDP 비용이 듭니다). 기록: $report" "Changing the screen to ${size}: a hidden RDP connection takes the logged-on desktop over at that size and keeps it while the VM runs (it ends with the VM; RDP has a cost). Record: $report")
        return (Wait-Resolution $wid $size $p $report $baseline $file 180)
    } finally { Remove-Item -LiteralPath $file -Force -ErrorAction SilentlyContinue }
}
# Waits until the agent's session is remote (the takeover client drives it) at one size for two polls in a row
# and that is new against $baseline, or the takeover ended early (its report says why), or the time is up.
function Wait-Resolution([string]$wid, [string]$size, $process, [string]$report, $baseline, [string]$file, [int]$Seconds) {
    $baseRemote = $baseline -and $baseline.session_observation.remote_session_metric -eq $true
    $baseEpoch = if ($baseline) { "$($baseline.current_display_epoch)" } else { '' }
    $basePid = if ($baseline) { "$($baseline.pid)" } else { '' }
    $until = (Get-Date).AddSeconds($Seconds)
    $last = $null; $previous = $null
    do {
        if ($process.HasExited) {
            $why = try { Get-Content -LiteralPath $report -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
            if ($why -and $why.logon -and $why.logon.resolution_ended) {
                Say (L "해상도 연결이 끝났습니다($($why.logon.resolution_ended)). 세션은 끊긴 상태로 남을 수 있습니다(창 단위 자동화만, I-97). 기록: $report" "The resolution connection ended ($($why.logon.resolution_ended)). The session may stay disconnected (window-level automation only, I-97). Record: $report")
            } elseif ($why -and $why.logon -and -not $why.logon.ready) {
                Say (L "해상도를 바꾸지 못했습니다(이어받기 실패: $($why.logon.reason)). 기록: $report" "Could not change the resolution (the takeover failed: $($why.logon.reason)). Record: $report")
            } else {
                $text = if ($why -and $why.error) { if ($why.error.code) { "$($why.error.code): $($why.error.message)" } else { "$($why.error) $($why.message)" } } else { (L "종료 코드 $($process.ExitCode)" "exit code $($process.ExitCode)") }
                Say (L "해상도를 바꾸지 못했습니다($text). 기록: $report" "Could not change the resolution ($text). Record: $report")
            }
            return $why
        }
        $r = Invoke-Dbictl @('workspace', 'control', '--root', $Root, '--id', $wid, '--action', $file)
        if ($r.Json -and $r.Json.ok -and $r.Json.result.reply.ok) {
            $last = $r.Json.result.reply
            # An epoch compares only within one agent process (a restarted agent starts at a new random value).
            $remote = $last.session_observation.remote_session_metric -eq $true -and
                      (-not $baseRemote -or ("$($last.pid)" -eq $basePid -and "$($last.current_display_epoch)" -ne $baseEpoch))
            $now = "{0}x{1}" -f $last.width, $last.height
            if ($remote -and $previous -eq $now) {
                if ($now -eq $size) { Say (L "화면 크기 $now (세션 $($last.session))." "Screen size $now (session $($last.session)).") }
                else { Say (L "화면 크기 $now (요청 $size; 숨긴 창이 이 PC 화면보다 커질 수 없어 작아졌을 수 있습니다)." "Screen size $now (asked $size; the hidden window cannot be larger than this PC's screen, so it may be smaller).") }
                return $last
            }
            $previous = if ($remote) { $now } else { $null }
        }
        Start-Sleep -Seconds 3
    } while ((Get-Date) -lt $until)
    $seen = if ($last) { "{0}x{1}" -f $last.width, $last.height } else { (L '응답 없음' 'no answer') }
    Say (L "화면이 $size 로 바뀐 것을 확인하지 못했습니다(마지막 $seen). 기록: $report" "Could not confirm the screen changed to $size (last: $seen). Record: $report")
    return $last
}
# The agent arrives as a run-time payload (D-20261028-04): after Running, DbiBoot installs it and
# starts the session service, which takes about half a minute. Waits until the agent answers.
function Wait-Agent([string]$wid, [int]$Seconds = 180) {
    $until = (Get-Date).AddSeconds($Seconds)
    # The question file is named like every request of this process, so the next run removes it when this one is ended
    # from outside, and it is removed here when the wait is over (until 2026-12-05 one stayed behind per VM start).
    $file = Join-Path $logDir ("action-info-{0}-{1:HHmmss}.json" -f $PID, (Get-Date))
    [IO.File]::WriteAllText($file, '{"cmd":"info"}', (New-Object Text.UTF8Encoding($false)))
    try {
        do {
            $r = Invoke-Dbictl @('workspace', 'control', '--root', $Root, '--id', $wid, '--action', $file)
            if ($r.Json -and $r.Json.ok -and $r.Json.result.reply.ok) { return $r.Json.result.reply }
            Start-Sleep -Seconds 3
        } while ((Get-Date) -lt $until)
    } finally { Remove-Item -LiteralPath $file -Force -ErrorAction SilentlyContinue }
    throw (L "에이전트가 $Seconds 초 안에 응답하지 않았습니다. status로 payload_attached와 payload_error를 확인하세요." "The agent did not answer within $Seconds s. Check payload_attached and payload_error with status.")
}
# The -Allow entries (comma- or space-separated, or several arguments) as one list; dbictl and the broker check
# and normalize each entry (name, *.name, either with :port; 443 by default).
function Get-AllowList {
    $items = @($Allow | ForEach-Object { [string]$_ -split '[,\s]+' } | Where-Object { $_ })
    if (-not $items.Count) { throw (L '--network proxy 에는 --allow(-Allow) 로 허용할 주소가 하나 이상 필요합니다(예: --allow example.com,*.github.com).' '--network proxy needs at least one allowed name in --allow (-Allow), for example --allow example.com,*.github.com.') }
    return $items
}
# Network mode proxy: the guest's relay and proxy settings (after the desktop step, which can move the agent).
function Enable-Network([string]$wid) {
    $reply = $null
    for ($k = 0; $k -lt 6; $k++) {
        $reply = (Control-Retry $wid @{ cmd = 'network' } 'network').reply
        if (-not $reply -or $reply.relay -or -not $reply.retrying) { break }
        Start-Sleep -Seconds 5  # the port is still taken a moment after a session move; the agent keeps trying
    }
    if (-not ($reply -and $reply.relay)) { throw (L "네트워크 켜기 실패: $($reply | ConvertTo-Json -Compress -Depth 5)" "Could not turn the network on: $($reply | ConvertTo-Json -Compress -Depth 5)") }
    if (-not $reply.settings_complete) {
        Say ((L "VM 안 프록시 설정 일부가 실패했습니다({0}). 그 종류의 앱은 -x http://127.0.0.1:{1} 처럼 프록시를 직접 지정해야 합니다." "Some proxy settings inside the VM failed ({0}). Apps of that kind need the proxy given by hand, like -x http://127.0.0.1:{1}.") -f (@($reply.settings_failed) -join ', '), $reply.port)
    }
    Say ((L "네트워크: 허용 목록만 HTTPS로 나갑니다({0}). VM 안 프록시 127.0.0.1:{1}. 연결 기록: {2}" "Network: HTTPS goes out to the allow list only ({0}). Proxy inside the VM: 127.0.0.1:{1}. Connection log: {2}") -f ((Get-AllowList) -join ', '), $reply.port,
         (Join-Path $Root "workspaces\$wid\egress.jsonl"))
}
# -Share / -ShareWritable as one list of { Path, Writable } (array elements or '|'-separated; quotes trimmed).
function Get-ShareRequests {
    $requests = @()
    foreach ($pair in @(@($Share, $false), @($ShareWritable, $true))) {
        foreach ($item in @($pair[0])) {
            foreach ($part in ([string]$item -split '\|')) {
                $path = $part.Trim().Trim('"').Trim()
                if ($path) { $requests += [pscustomobject]@{ Path = $path; Writable = [bool]$pair[1] } }
            }
        }
    }
    return $requests
}
# Why a path cannot be put in a VM, or '' when it can. Only a full local path ('C:\...'): a relative path would be
# resolved against this process's directory, not the PowerShell location. Not Windows, ProgramData, the product
# folder or this launcher's root and its folder, not a network path or a removable drive. (dbictl checks a shared
# folder the same way and more; a file is checked here because what is shared is its copy.)
function Get-ShareRefusal([string]$path) {
    if ($path -notmatch '^[A-Za-z]:\\') { return (L '전체 경로(예: C:\자료)만 됩니다' 'only a full path works (for example C:\data)') }
    $full = try { [IO.Path]::GetFullPath($path).TrimEnd('\') } catch { return (L '경로를 읽을 수 없습니다' 'the path cannot be read') }
    if ($full.Length -le 2) { return (L '드라이브 루트는 붙이지 않습니다' 'a drive root is never mounted') }
    $drive = try { New-Object IO.DriveInfo($full.Substring(0, 1)) } catch { $null }
    if (-not $drive -or $drive.DriveType -ne [IO.DriveType]::Fixed) { return (L '고정 디스크의 경로만 됩니다(이동식·네트워크 드라이브 제외)' 'only paths on a fixed disk work (no removable or network drives)') }
    foreach ($protected in @($env:windir, $env:ProgramData, (Split-Path $dbictl -Parent), $Root, $logDir)) {
        if (-not $protected) { continue }
        $p = [IO.Path]::GetFullPath($protected).TrimEnd('\')
        if ($full -ieq $p -or $full.StartsWith($p + '\', [StringComparison]::OrdinalIgnoreCase) -or $p.StartsWith($full + '\', [StringComparison]::OrdinalIgnoreCase)) {
            return (L "보호된 폴더와 겹칩니다($p)" "it overlaps a protected folder ($p)")
        }
    }
    return ''
}
# A display name for the VM's Public Desktop: the folder's or file's own name, made unique among this start's
# ("보고서 (2).pdf"), at most 56 characters plus the number, never ending in a space or a dot, and never splitting
# a surrogate pair.
function Get-MountName([string]$path, [hashtable]$taken) {
    $leaf = Split-Path -Path $path -Leaf
    $clean = ($leaf -replace '[\x00-\x1f\\/:*?"<>|]', '_')
    $isFile = Test-Path -LiteralPath $path -PathType Leaf
    $ext = if ($isFile) { [IO.Path]::GetExtension($clean) } else { '' }
    if ($ext.Length -gt 16) { $ext = '' }
    $stem = if ($ext) { $clean.Substring(0, $clean.Length - $ext.Length) } else { $clean }
    $limit = 56 - $ext.Length
    if ($stem.Length -gt $limit) {
        $cut = $limit
        if ($cut -gt 0 -and [char]::IsHighSurrogate($stem[$cut - 1])) { $cut-- }
        $stem = $stem.Substring(0, $cut)
    }
    $stem = $stem.Trim().TrimEnd('.').Trim()
    if (-not $stem -or $stem -in '.', '..') { $stem = 'share' }
    $name = $stem + $ext
    for ($n = 2; $taken.ContainsKey($name.ToLowerInvariant()); $n++) { $name = "$stem ($n)$ext" }
    $taken[$name.ToLowerInvariant()] = $true
    return $name
}
# The folder that holds file copies: readable and writable only by this user, SYSTEM and Administrators, readable by
# the VMs' worker accounts (NT VIRTUAL MACHINE\Virtual Machines) that serve the shares, inheritance cut off so a
# root under C:\ does not let other local users read the copies.
function Get-FileCopyFolder {
    $folder = Join-Path $logDir 'files'
    if (-not (Test-Path -LiteralPath $folder)) {
        New-Item -ItemType Directory -Force -Path $folder | Out-Null
        $acl = New-Object Security.AccessControl.DirectorySecurity
        $acl.SetAccessRuleProtection($true, $false)
        $inherit = [Security.AccessControl.InheritanceFlags]'ContainerInherit, ObjectInherit'
        $none = [Security.AccessControl.PropagationFlags]::None
        $me = [Security.Principal.WindowsIdentity]::GetCurrent().User
        foreach ($sid in @($me, (New-Object Security.Principal.SecurityIdentifier('S-1-5-18')), (New-Object Security.Principal.SecurityIdentifier('S-1-5-32-544')))) {
            $acl.AddAccessRule((New-Object Security.AccessControl.FileSystemAccessRule($sid, 'FullControl', $inherit, $none, 'Allow')))
        }
        $acl.AddAccessRule((New-Object Security.AccessControl.FileSystemAccessRule((New-Object Security.Principal.SecurityIdentifier('S-1-5-83-0')),
            'ReadAndExecute', $inherit, $none, 'Allow')))
        Set-Acl -LiteralPath $folder -AclObject $acl
    }
    if (Test-LauncherPathLinked $folder) { throw (L "실행기의 파일 폴더가 링크입니다(쓰지 않음): $folder" "The launcher's files folder is a link (not used): $folder") }
    return $folder
}
# Whether a place below the launcher's folder is reached through a link (any reparse point): every folder that is
# there, from the place itself up to the launcher's folder, is looked at. The launcher's folder itself was looked at
# when this script started. This script writes and deletes below it as an administrator, and a link there would send
# that somewhere else (host-safety review 2026-12-07). Yes also when a folder cannot be read.
function Test-LauncherPathLinked([string]$path) {
    $base = [IO.Path]::GetFullPath($logDir).TrimEnd('\')
    $current = [IO.Path]::GetFullPath($path).TrimEnd('\')
    while ($current.Length -gt $base.Length -and $current.StartsWith($base + '\', [StringComparison]::OrdinalIgnoreCase)) {
        try { if ([IO.File]::GetAttributes($current) -band [IO.FileAttributes]::ReparsePoint) { return $true } }
        catch [IO.FileNotFoundException] { }
        catch [IO.DirectoryNotFoundException] { }
        catch { return $true }
        $current = Split-Path -Path $current -Parent
    }
    return $false
}
# File copies of workspaces that no longer run (a copy lives as long as its VM; stop in hub does not reach here,
# so every start and stop clears what is left).
function Clear-FileCopies([string]$except) {
    $folder = Join-Path $logDir 'files'
    if (-not (Test-Path -LiteralPath $folder)) { return }
    foreach ($dir in @(Get-ChildItem -LiteralPath $folder -Directory -Force)) {
        if ($dir.Name -eq $except -or $dir.Name -notmatch '^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$') { continue }
        # Only a VM known to have ended: its record says Stopped/Failed, or no broker runs (none of this root's VMs
        # does), or the broker has no such VM. Any other answer (a busy broker, a failed call) keeps the copies.
        $r = Invoke-Dbictl @('workspace', 'status', '--root', $Root, '--id', $dir.Name)
        $ended = if ($r.Json -and $r.Json.ok) { [string]$r.Json.result.state -in 'Stopped', 'Failed' }
                 else { [bool]($r.Json -and [string]$r.Json.error.code -in 'broker_unavailable', 'workspace_not_owned') }
        if (-not $ended) { continue }
        if ($dir.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
        try { [IO.Directory]::Delete($dir.FullName, $true) } catch { Say (L "끝난 VM의 파일 복사본을 지우지 못했습니다($($dir.FullName)): $($_.Exception.Message)" "Could not delete the file copies of an ended VM ($($dir.FullName)): $($_.Exception.Message)") }
    }
}
# One control call, tried again a few times: right after the logon the agent can be moving to the new session.
function Control-Retry([string]$wid, [hashtable]$action, [string]$tag, [switch]$AllowRefusal) {
    for ($attempt = 1; ; $attempt++) {
        try {
            $r = Control $wid $action $tag -AllowRefusal:$AllowRefusal
            # A guest response has a boolean ok. A helper connection-timeout reply only has error;
            # keep retrying that transport failure while the guest is moving sessions.
            if ($r.acknowledged -or ($AllowRefusal -and $r.reply.ok -is [bool]) -or $attempt -ge 4) { return $r }
        } catch { if ($attempt -ge 4) { throw } }
        Start-Sleep -Seconds 5
    }
}
# Shares each requested folder (a file: a read-only copy in a folder of its own) with the workspace and shows it on
# the VM's Public Desktop. A path that fails is reported and skipped; the VM keeps running. Returns how many were
# asked and how many arrived.
function Add-Shares([string]$wid) {
    $requests = @(Get-ShareRequests)
    $summary = [pscustomobject]@{ Asked = $requests.Count; Done = 0; Items = @() }
    if (-not $requests.Count) { return $summary }
    $taken = @{}
    foreach ($request in $requests) {
        $path = $request.Path
        $writable = $request.Writable
        $refusal = Get-ShareRefusal $path
        if ($refusal) { Say (L "붙이지 않습니다($path): $refusal" "Not mounted (${path}): $refusal"); continue }
        # Without its trailing backslash: Windows PowerShell quotes a path with spaces as "C:\a b\", and dbictl then
        # reads \" as a quote inside the argument (the rest of the command line joins the path).
        $full = [IO.Path]::GetFullPath($path).TrimEnd('\')
        $source = $null
        try {
            if (Test-Path -LiteralPath $full -PathType Leaf) {
                if ($writable) { Say (L "파일은 쓰기 허용으로 붙이지 않습니다. 읽기 전용 복사본을 붙입니다(고칠 파일은 폴더째 -ShareWritable): $full" "A file is never mounted writable; a read-only copy is mounted instead (mount its folder with :rw to change it): $full") }
                $copy = Join-Path (Get-FileCopyFolder) ("{0}\{1}" -f $wid, ([guid]::NewGuid().ToString('N').Substring(0, 8)))
                New-Item -ItemType Directory -Force -Path $copy | Out-Null
                try { Copy-Item -LiteralPath $full -Destination $copy -ErrorAction Stop }
                catch { Remove-Item -LiteralPath $copy -Recurse -Force -ErrorAction SilentlyContinue; throw }
                $source = $copy; $writable = $false
            } elseif (Test-Path -LiteralPath $full -PathType Container) {
                $source = $full
            } else {
                Say (L "없는 경로라 붙이지 않습니다: $full" "Not mounted, the path does not exist: $full")
                continue
            }
        } catch {
            Say (L "붙이지 못했습니다($full): 복사 실패 $($_.Exception.Message)" "Could not mount ${full}: the copy failed, $($_.Exception.Message)")
            continue
        }
        $name = Get-MountName $full $taken
        $arguments = @('workspace', 'share', '--root', $Root, '--id', $wid, '--path', $source, '--confirm-share')
        if ($writable) { $arguments += '--writable' }
        $r = Invoke-Dbictl $arguments
        if (-not $r.Json -or -not $r.Json.ok -or -not $r.Json.result.share_id) { Say (L "붙이지 못했습니다($full): $($r.Text.Trim())" "Could not mount ${full}: $($r.Text.Trim())"); continue }
        $shareId = [string]$r.Json.result.share_id
        $state = $null
        for ($k = 0; $k -lt 30; $k++) {
            Start-Sleep -Seconds 1
            $list = Invoke-Dbictl @('workspace', 'shares', '--root', $Root, '--id', $wid)
            $row = if ($list.Json -and $list.Json.ok) { @($list.Json.result.shares | Where-Object { $_.id -eq $shareId }) | Select-Object -First 1 } else { $null }
            if ($row -and $row.state -ne 'Attaching') { $state = [string]$row.state; break }
        }
        if ($state -ne 'Attached') { Say (L "붙이지 못했습니다($full): 공유 상태 $(if ($state) { $state } else { '확인 안 됨' })" "Could not mount ${full}: share state $(if ($state) { $state } else { 'not confirmed' })"); continue }
        $mount = @{ cmd = 'mount'; share = $shareId; name = $name }
        if ($source -ne $full) { $mount.file = Split-Path -Path $full -Leaf }  # a file: the file itself on the desktop
        $shown = $null
        for ($collision = 0; $collision -lt 16; $collision++) {
            $mount.name = $name
            $shown = try { (Control-Retry $wid $mount 'mount' -AllowRefusal).reply } catch { $null }
            if (-not $shown -or $shown.error -ne 'name_taken') { break }
            # Preserve an existing guest entry, including old kept-VM links without mount history.
            # Only a name collision chooses another name; other failures retain their actual diagnosis.
            if ($collision -lt 15) { $name = Get-MountName $full $taken }
        }
        $visible = [bool]($shown -and $shown.ok -and $shown.reachable)
        # The agent also gives the share a drive letter (Node/Electron programs such as VS Code need one).
        $drive = if ($shown -and $shown.drive) { (L " = VM 안 $($shown.drive)\" " = $($shown.drive)\ in the VM") }
                 elseif ($shown -and $shown.drive_error) { (L " (드라이브 문자 없음: $($shown.drive_error); VS Code 같은 프로그램은 이 경로로 안 뜰 수 있음)" " (no drive letter: $($shown.drive_error); programs such as VS Code may not start from this path)") }
                 else { '' }
        $why = if ($shown) { if ($shown.error) { $shown.error } else { (L '링크가 닿지 않음' 'the link does not reach it') } } else { (L '응답 없음' 'no answer') }
        $where = if ($visible) { (L "VM 바탕화면 '$name'$drive" "VM desktop '$name'$drive") }
                 else { (L "VM 안 경로 \\?\VMSMB\VSMB-{dcc079ae-60ba-4d07-847c-3493609c0870}\dbi-$shareId (바탕화면 표시 실패: $why)" "VM path \\?\VMSMB\VSMB-{dcc079ae-60ba-4d07-847c-3493609c0870}\dbi-$shareId (not shown on the desktop: $why)") }
        Say ((L "붙임: {0} → {1} ({2})" "Mounted: {0} -> {1} ({2})") -f $full, $where, $(if ($writable) { (L '쓰기 허용' 'writable') } else { (L '읽기 전용' 'read-only') }))
        $letter = if ($source -eq $full -and $shown -and $shown.drive) { [string]$shown.drive } else { $null }  # folders only
        $summary.Items += [pscustomobject]@{ Path = $full; Name = $name; ShareId = $shareId; Writable = $writable; Shown = $visible; Drive = $letter }
        if ($visible) { $summary.Done++ }
    }
    if ($summary.Done -lt $summary.Asked) { Say ((L "요청한 {0}개 중 {1}개만 VM 바탕화면에 붙었습니다." "Only {1} of the {0} asked for reached the VM desktop.") -f $summary.Asked, $summary.Done) }
    return $summary
}
# The files of one -App program on this PC, as { Source; Relative } (the program at the copy's top, its language files
# in <culture>\ beside it, the way Windows looks for them next to the program), and the name and file the VM's desktop
# link gets. Empty Files when this PC does not have the program.
function Get-AppFiles([string]$app, [string]$windir = $env:windir) {
    switch ($app) {
        'notepad' {
            $exe = Join-Path $windir 'System32\notepad.exe'
            $files = @()
            if (Test-Path -LiteralPath $exe -PathType Leaf) {
                $files += [pscustomobject]@{ Source = $exe; Relative = 'notepad.exe' }
                foreach ($dir in @(Get-ChildItem -LiteralPath (Join-Path $windir 'System32') -Directory -ErrorAction SilentlyContinue)) {
                    if ($dir.Name -notmatch '^[a-z]{2,3}(-[A-Za-z0-9]{2,8})*$') { continue }  # culture folders only
                    $mui = Join-Path $dir.FullName 'notepad.exe.mui'
                    if (Test-Path -LiteralPath $mui -PathType Leaf) { $files += [pscustomobject]@{ Source = $mui; Relative = "$($dir.Name)\notepad.exe.mui" } }
                }
            }
            # Name: the link on the VM desktop (fixed: -Program runs it by that path). Label: the program in messages.
            return [pscustomobject]@{ App = $app; Files = $files; Name = '메모장.exe'; File = 'notepad.exe'; Label = '메모장'; LabelEn = 'Notepad' }
        }
        default { throw (L "모르는 -App: $app" "Unknown -App: $app") }
    }
}
# -App: each program copied from this PC into a folder of its own under the file copies (read-only share, cleared with
# the VM like a file copy) and linked on the VM's Public Desktop. A program that fails is reported and skipped.
function Add-Apps([string]$wid) {
    $wanted = @($App | Where-Object { $_ } | Select-Object -Unique)
    $summary = [pscustomobject]@{ Asked = $wanted.Count; Done = 0; Items = @() }
    foreach ($app in $wanted) {
        $plan = Get-AppFiles $app
        $label = L $plan.Label $plan.LabelEn
        if (-not @($plan.Files).Count) { Say (L "이 PC에 $($plan.Label)(클래식)이 없어 붙이지 않습니다($app)." "This PC has no classic $label, so it is not mounted ($app)."); continue }
        $copy = Join-Path (Get-FileCopyFolder) ("{0}\{1}" -f $wid, ([guid]::NewGuid().ToString('N').Substring(0, 8)))
        try {
            New-Item -ItemType Directory -Force -Path $copy | Out-Null
            foreach ($f in $plan.Files) {
                $target = Join-Path $copy $f.Relative
                New-Item -ItemType Directory -Force -Path (Split-Path $target -Parent) | Out-Null
                Copy-Item -LiteralPath $f.Source -Destination $target -ErrorAction Stop
            }
        } catch {
            Remove-Item -LiteralPath $copy -Recurse -Force -ErrorAction SilentlyContinue
            Say (L "$($plan.Label)을(를) 붙이지 못했습니다: 복사 실패 $($_.Exception.Message)" "Could not mount ${label}: the copy failed, $($_.Exception.Message)")
            continue
        }
        $r = Invoke-Dbictl @('workspace', 'share', '--root', $Root, '--id', $wid, '--path', $copy, '--confirm-share')
        if (-not $r.Json -or -not $r.Json.ok -or -not $r.Json.result.share_id) { Say (L "$($plan.Label)을(를) 붙이지 못했습니다: $($r.Text.Trim())" "Could not mount ${label}: $($r.Text.Trim())"); continue }
        $shareId = [string]$r.Json.result.share_id
        $state = $null
        for ($k = 0; $k -lt 30; $k++) {
            Start-Sleep -Seconds 1
            $list = Invoke-Dbictl @('workspace', 'shares', '--root', $Root, '--id', $wid)
            $row = if ($list.Json -and $list.Json.ok) { @($list.Json.result.shares | Where-Object { $_.id -eq $shareId }) | Select-Object -First 1 } else { $null }
            if ($row -and $row.state -ne 'Attaching') { $state = [string]$row.state; break }
        }
        if ($state -ne 'Attached') { Say (L "$($plan.Label)을(를) 붙이지 못했습니다: 공유 상태 $(if ($state) { $state } else { '확인 안 됨' })" "Could not mount ${label}: share state $(if ($state) { $state } else { 'not confirmed' })"); continue }
        $shown = try { (Control-Retry $wid @{ cmd = 'mount'; share = $shareId; name = $plan.Name; file = $plan.File } 'mount').reply } catch { $null }
        $visible = [bool]($shown -and $shown.ok -and $shown.reachable)
        if ($visible) { Say ((L "붙임: 이 PC의 {0} → VM 바탕화면 '{1}' (읽기 전용 복사본, 파일 {2}개)" "Mounted: this PC's {0} -> VM desktop '{1}' (a read-only copy, {2} files)") -f $label, $plan.Label, @($plan.Files).Count) }
        else { Say ((L "{0}을(를) 바탕화면에 보이지 못했습니다({1}). VM 안 경로: \\?\VMSMB\VSMB-{{dcc079ae-60ba-4d07-847c-3493609c0870}}\dbi-{2}\{3}" "Could not show {0} on the desktop ({1}). VM path: \\?\VMSMB\VSMB-{{dcc079ae-60ba-4d07-847c-3493609c0870}}\dbi-{2}\{3}") -f $label,
               $(if ($shown) { if ($shown.error) { $shown.error } else { (L '링크가 닿지 않음' 'the link does not reach it') } } else { (L '응답 없음' 'no answer') }), $shareId, $plan.File) }
        $summary.Items += [pscustomobject]@{ App = $app; ShareId = $shareId; Files = @($plan.Files).Count; Shown = $visible }
        if ($visible) { $summary.Done++ }
    }
    return $summary
}
# What -Program asks for (D-20261105-06): host (a program on this PC outside Windows: Host, Folder to put in the VM),
# app (this PC's notepad, which the VM image lacks: App) or guest (Command, run in the VM as it is: Windows' own
# programs are at the same place there, and text that is not a program on this PC is the VM's own command line).
# Whether the text is a file of this PC; false for text no path can be (quotes, wildcards: Test-Path throws on them).
function Test-HostFile([string]$path) {
    if (-not $path -or $path.IndexOfAny([IO.Path]::GetInvalidPathChars()) -ge 0 -or $path.IndexOfAny([char[]]'*?') -ge 0) { return $false }
    try { return [bool](Test-Path -LiteralPath $path -PathType Leaf -ErrorAction Stop) } catch { return $false }
}
function Get-ProgramRequest([string]$text, [string]$windir = $env:windir) {
    $t = $text.Trim()
    # A program of this PC: the whole text, or a full path up to an .exe/.com that exists here and its arguments after it
    # (the path may have spaces, so each such end is tried in turn).
    $path = $null; $arguments = ''
    $whole = $t.Trim('"').Trim()
    if ($whole -match '^[A-Za-z]:\\' -and (Test-HostFile $whole)) { $path = $whole }
    elseif ($t -match '^"([A-Za-z]:\\[^"]+)"\s*(.*)$' -and (Test-HostFile $Matches[1])) { $path = $Matches[1]; $arguments = $Matches[2].Trim() }
    elseif ($t -match '^[A-Za-z]:\\') {
        foreach ($m in [regex]::Matches($t, '\.(exe|com)(?=\s)', 'IgnoreCase')) {
            $candidate = $t.Substring(0, $m.Index + $m.Length)
            if (Test-HostFile $candidate) { $path = $candidate; $arguments = $t.Substring($candidate.Length).Trim(); break }
        }
    }
    if ($path) {
        $full = [IO.Path]::GetFullPath($path)
        $win = [IO.Path]::GetFullPath($windir).TrimEnd('\') + '\'
        if ($full.StartsWith($win, [StringComparison]::OrdinalIgnoreCase)) {
            if ((Split-Path $full -Leaf) -ieq 'notepad.exe') { return [pscustomobject]@{ Kind = 'app'; App = 'notepad'; Host = $full; Arguments = $arguments } }
            $command = $(if ($full -match '\s') { '"' + $full + '"' } else { $full })
            return [pscustomobject]@{ Kind = 'guest'; Command = $(if ($arguments) { "$command $arguments" } else { $command }) }
        }
        return [pscustomobject]@{ Kind = 'host'; Host = $full; Folder = (Split-Path $full -Parent); Arguments = $arguments }
    }
    # Notepad by its bare name: the VM image has none, so it is this PC's notepad (-App notepad) as well.
    if ($t -match '^"?notepad(\.exe)?"?(\s+(?<args>.*))?$') {
        return [pscustomobject]@{ Kind = 'app'; App = 'notepad'; Host = (Join-Path $windir 'System32\notepad.exe'); Arguments = ([string]$Matches.args).Trim() }
    }
    return [pscustomobject]@{ Kind = 'guest'; Command = $t }
}
# Whether a requested share already holds this folder (it, or a folder above it).
function Test-ShareCovers([string]$folder, $requests) {
    $want = $folder.TrimEnd('\') + '\'
    foreach ($request in @($requests)) {
        $have = try { [IO.Path]::GetFullPath([string]$request.Path).TrimEnd('\') + '\' } catch { continue }
        if ($want.StartsWith($have, [StringComparison]::OrdinalIgnoreCase)) { return $true }
    }
    return $false
}
# The VM path of a program on this PC, through the shared folders that arrived with a drive letter (the longest one
# that holds it). $null when none does (refused, failed, or no letter).
function Get-GuestProgramPath([string]$hostPath, $items) {
    $best = $null
    foreach ($item in @($items)) {
        if (-not $item -or -not $item.Drive) { continue }
        $folder = ([string]$item.Path).TrimEnd('\') + '\'
        if ($hostPath.StartsWith($folder, [StringComparison]::OrdinalIgnoreCase) -and (-not $best -or $folder.Length -gt $best.Folder.Length)) {
            $best = @{ Folder = $folder; Drive = ([string]$item.Drive).TrimEnd('\') }
        }
    }
    if (-not $best) { return $null }
    return $best.Drive + '\' + $hostPath.Substring($best.Folder.Length)
}
# The command line for a program at a VM path: quoted when it has spaces. Edge refuses to run as SYSTEM and relaunches
# itself de-elevated where no shell takes it, so it gets its switches and a profile inside the VM (I-152).
function Get-ProgramCommand([string]$guestPath, [string]$arguments = '') {
    $command = if ($guestPath -match '\s') { '"' + $guestPath + '"' } else { $guestPath }
    if ((Split-Path $guestPath -Leaf) -ieq 'msedge.exe') { $command += ' --allow-run-as-system --do-not-de-elevate --no-first-run --user-data-dir=C:\edge-profile' }
    if ($arguments) { $command += " $arguments" }
    return $command
}
# Request files a call that was ended from outside left behind (a closed console, a caller's time limit): what was
# typed into a VM can be in them. Looked for once per run of this script; only files named the way this script names
# its own, whose process is gone. Also the 'action-info-HHmmss.json' files a launcher before 2026-12-05 left behind,
# one per VM start: a fixed text of 14 bytes that no call uses for longer than some minutes. Such a file goes only
# when it holds exactly that text and is older than an hour (by UTC, so that a clock change does not make one old).
function Clear-StaleActionFiles {
    if ($script:actionFilesSwept) { return }
    $script:actionFilesSwept = $true
    try {
        foreach ($file in @(Get-ChildItem -LiteralPath $logDir -Filter 'action-*.json' -File -Force -ErrorAction SilentlyContinue)) {
            if ($file.Name -match '^action-info-\d{6}\.json$') {
                if ($file.Length -eq 14 -and $file.LastWriteTimeUtc -lt [DateTime]::UtcNow.AddHours(-1)) {
                    $fixed = try { [IO.File]::ReadAllText($file.FullName) -ceq '{"cmd":"info"}' } catch { $false }
                    if ($fixed) { Remove-Item -LiteralPath $file.FullName -Force -ErrorAction SilentlyContinue }
                }
                continue
            }
            if ($file.Name -notmatch '^action-(?:.+-(\d{1,9})-\d{6}|job-(\d{1,9}))\.json$') { continue }
            $owner = [int]$(if ($Matches[1]) { $Matches[1] } else { $Matches[2] })
            if ($owner -eq $PID -or (Get-Process -Id $owner -ErrorAction SilentlyContinue)) { continue }
            Remove-Item -LiteralPath $file.FullName -Force -ErrorAction SilentlyContinue
        }
    } catch { }
}
# -AllowRefusal: an answer the VM's agent gave is returned although it says no (dbictl then reports ok false with
# the agent's reply in result), so the caller can say what was refused in plain words.
function Control([string]$wid, [hashtable]$action, [string]$tag, [switch]$AllowRefusal) {
    Clear-StaleActionFiles
    # The file is this call's only: named after this process, and removed once dbictl has read it - what is typed
    # into a VM or put on its clipboard is in it (host-safety review 2026-12-03).
    $file = Join-Path $logDir ("action-{0}-{1}-{2:HHmmss}.json" -f $tag, $PID, (Get-Date))
    [IO.File]::WriteAllText($file, ($action | ConvertTo-Json -Compress), (New-Object Text.UTF8Encoding($false)))
    try { $r = Invoke-Dbictl @('workspace', 'control', '--root', $Root, '--id', $wid, '--action', $file) }
    finally { Remove-Item -LiteralPath $file -Force -ErrorAction SilentlyContinue }
    if ($AllowRefusal -and $r.Json -and -not $r.Json.ok -and $r.Json.result -and $r.Json.result.reply) { return $r.Json.result }
    if (-not $r.Json -or -not $r.Json.ok) { throw (L "control $tag 실패: $($r.Text.Trim())" "control $tag failed: $($r.Text.Trim())") }
    return $r.Json.result
}
# The whole-screen capture of a VM, waiting for a logged-on desktop that is on its way: { Capture; Waited }. Right
# after run that desktop is still coming (about a minute): the input desktop is then the logon screen and the agent
# refuses the capture (input_desktop_not_default). The wait is only for a VM a desktop is coming to (it holds, or
# asked for, this PC's one logged-on desktop: viewer_session); one more look 3 s later covers a run that only just
# returned. Capture is $null when there is no such screen - none is coming, or it did not come within 90 s. Any other
# failure is thrown.
function Read-VmScreen([string]$wid) {
    $waited = $false
    for ($attempt = 0; $attempt -lt 30; $attempt++) {
        $c = try { Control $wid @{ cmd = 'capture' } 'capture' } catch { [string]$_.Exception.Message }
        if ($c -isnot [string]) { return [pscustomobject]@{ Capture = $c; Waited = $waited } }
        if ($c -notmatch 'input_desktop_not_default') { throw $c }
        $record = Get-State $wid
        $coming = [bool]($record -and $record.viewer_session)
        if (-not $coming -and $attempt -ge 1) { break }
        if ($coming -and -not $waited) { $waited = $true; Say (L '바탕화면이 아직 준비 중입니다(로그온 중). 뜰 때까지 기다립니다(최대 90초).' 'The desktop is still being prepared (logging on). Waiting for it (up to 90 s).') }
        Start-Sleep -Seconds 3
    }
    return [pscustomobject]@{ Capture = $null; Waited = $waited }
}
# Text that came from inside a VM, made safe to print on this (elevated) console: control characters - an escape
# sequence can redraw the screen or reach the clipboard - and the characters that reorder text are dropped, and it is
# cut to $max characters (host-safety review 2026-11-17).
function Get-SafeText([string]$text, [int]$max = 80) {
    $clean = ([string]$text) -replace '[\x00-\x1f\x7f-\x9f\u061c\u200e\u200f\u202a-\u202e\u2066-\u2069]', ''
    if ($clean.Length -gt $max) { $clean = $clean.Substring(0, $max) + '...' }
    return $clean
}
# The size a PNG states in its header, or $null when the bytes are no PNG: read before a picture that came from inside
# a VM is decoded on this PC, so a few megabytes cannot ask for gigabytes of bitmap (host-safety review 2026-11-17).
function Get-PngSize([byte[]]$bytes) {
    if (-not $bytes -or $bytes.Length -lt 24) { return $null }
    $signature = 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A
    for ($i = 0; $i -lt 8; $i++) { if ($bytes[$i] -ne $signature[$i]) { return $null } }
    if ([Text.Encoding]::ASCII.GetString($bytes, 12, 4) -ne 'IHDR') { return $null }
    $width = ([long]$bytes[16] -shl 24) -bor ([long]$bytes[17] -shl 16) -bor ([long]$bytes[18] -shl 8) -bor [long]$bytes[19]
    $height = ([long]$bytes[20] -shl 24) -bor ([long]$bytes[21] -shl 16) -bor ([long]$bytes[22] -shl 8) -bor [long]$bytes[23]
    return [pscustomobject]@{ Width = $width; Height = $height }
}
# Human-readable size of the saved image. The requested screen size can differ, especially
# while the desktop is starting. Read only the PNG header, never decode or change the file.
function Get-CaptureSizeLabel([string]$path) {
    try {
        $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($path))
        try { $size = Get-PngSize ($reader.ReadBytes(24)) } finally { $reader.Dispose() }
        if ($size -and $size.Width -gt 0 -and $size.Height -gt 0) { return " ($($size.Width)x$($size.Height))" }
    } catch { } # A missing label must not turn a completed capture into a failure.
    return ''
}
# Whether a capture file is where dbictl puts this VM's frames: <root>\workspaces\<id>\<guid>.png.
function Test-FrameFile([string]$wid, [string]$frame) {
    if (-not $frame -or -not $wid) { return $false }
    $full = try { [IO.Path]::GetFullPath($frame) } catch { '' }
    if (-not $full) { return $false }
    $folder = [IO.Path]::GetFullPath((Join-Path $Root "workspaces\$wid")).TrimEnd('\') + '\'
    return [bool]($full.StartsWith($folder, [StringComparison]::OrdinalIgnoreCase) -and
                  [IO.Path]::GetFileName($full) -match '^[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}\.png$' -and (Test-Path -LiteralPath $full -PathType Leaf))
}
# The view of a VM that has no logged-on desktop, as one picture: its visible windows, each captured by itself (the
# agent's window capture) and drawn where it stands, the one in front last, on a dark canvas of the VM's screen size -
# what the VM window shows for such a VM. Writes $target and returns { Count; Titles (front first) }; $null when the
# VM shows no window or none could be captured. At most 12 windows and 7680x4320; what the VM sends is checked before
# it is used: positions must be numbers, a capture must be a PNG of at most that size in this VM's own folder, and
# titles are cleaned (Get-SafeText). The capture files of this call are removed again.
function Save-WindowsView([string]$wid, [string]$target) {
    $maxWidth = 7680; $maxHeight = 4320
    $list = Control $wid @{ cmd = 'windows' } 'screenshot-windows'
    $windows = @()
    foreach ($w in @($list.reply.windows)) {
        if (-not $w) { continue }
        $box = try { [pscustomobject]@{ Left = [int]$w.left; Top = [int]$w.top; Right = [int]$w.right; Bottom = [int]$w.bottom; Hwnd = [uint64]$w.hwnd; ProcessId = [uint32]$w.pid } } catch { $null }
        if (-not $box -or ($box.Right - $box.Left) -lt 16 -or ($box.Bottom - $box.Top) -lt 16 -or $box.Left -le -30000 -or $box.Top -le -30000) { continue }
        $name = Get-SafeText $(if ([string]$w.title) { [string]$w.title } else { [string]$w.class }) 60
        $windows += [pscustomobject]@{ Box = $box; Name = $name }
        if ($windows.Count -ge 12) { break }
    }
    if (-not $windows.Count) { return $null }
    $info = try { (Control $wid @{ cmd = 'info' } 'screenshot-info').reply } catch { $null }
    $width = [Math]::Max(640, [int](($windows | ForEach-Object { $_.Box.Right } | Measure-Object -Maximum).Maximum))
    $height = [Math]::Max(480, [int](($windows | ForEach-Object { $_.Box.Bottom } | Measure-Object -Maximum).Maximum))
    $screen = try { [pscustomobject]@{ Width = [int]$info.width; Height = [int]$info.height } } catch { $null }
    if ($screen -and $screen.Width -gt $width) { $width = $screen.Width }
    if ($screen -and $screen.Height -gt $height) { $height = $screen.Height }
    $width = [Math]::Min($width, $maxWidth); $height = [Math]::Min($height, $maxHeight)
    Add-Type -AssemblyName System.Drawing
    $canvas = New-Object System.Drawing.Bitmap $width, $height
    $graphics = [System.Drawing.Graphics]::FromImage($canvas)
    $drawn = @()
    try {
        $graphics.Clear([System.Drawing.Color]::FromArgb(45, 45, 48))
        # The list names the window in front first: drawn back to front.
        for ($i = $windows.Count - 1; $i -ge 0; $i--) {
            $w = $windows[$i]
            $shot = try { Control $wid @{ cmd = 'capture'; hwnd = $w.Box.Hwnd; pid = $w.Box.ProcessId } 'screenshot-window' } catch { $null }
            $frame = if ($shot) { [string]$shot.frame } else { '' }
            if (-not (Test-FrameFile $wid $frame)) { continue }
            try {
                if ((Get-Item -LiteralPath $frame).Length -gt 40MB) { continue }
                $bytes = [IO.File]::ReadAllBytes($frame)
                $size = Get-PngSize $bytes
                if (-not $size -or $size.Width -lt 1 -or $size.Height -lt 1 -or $size.Width -gt $maxWidth -or $size.Height -gt $maxHeight) { continue }
                $stream = New-Object System.IO.MemoryStream (, $bytes)
                try {
                    $image = [System.Drawing.Image]::FromStream($stream)
                    try {
                        if ($image.RawFormat.Guid -ne [System.Drawing.Imaging.ImageFormat]::Png.Guid) { continue }
                        $graphics.DrawImage($image, $w.Box.Left, $w.Box.Top, $image.Width, $image.Height)
                        $drawn += $w
                    } finally { $image.Dispose() }
                } finally { $stream.Dispose() }
            } catch { } finally { Remove-Item -LiteralPath $frame -Force -ErrorAction SilentlyContinue }
        }
        if (-not $drawn.Count) { return $null }
        $canvas.Save($target, [System.Drawing.Imaging.ImageFormat]::Png)
    } finally { $graphics.Dispose(); $canvas.Dispose() }
    $titles = @($drawn | ForEach-Object { $_.Name })
    [array]::Reverse($titles)
    return [pscustomobject]@{ Count = $drawn.Count; Titles = $titles }
}
# A Windows error number with its text, for a person ("2: The system cannot find the file specified").
function Get-Win32Text($code) {
    if ($null -eq $code -or "$code" -notmatch '^\d+$') { return (Get-SafeText "$code" 40) }
    $text = try { ([ComponentModel.Win32Exception][int]$code).Message } catch { '' }
    return $(if ($text) { "${code}: $text" } else { "$code" })
}
# Starts one program in the guest (agent run) and returns its outcome: started (Pid; Waited and ElapsedMs when it
# was read back), failed (Error, Win32), refused (Reply) or unknown (Reason). The agent answers within about 2 s; a
# large program (VS Code from a mounted folder) may still be starting then (pending), or the agent's wait itself
# failed (run_wait): both carry outcome_unknown, and the outcome is read back from the agent's info.runs by run_id,
# from the same agent process (agent_pid; run_id counts per agent process), until a deadline.
function Start-GuestProgram([string]$wid, [string]$exe, [int]$waitSeconds = 60, [int]$pollSeconds = 2) {
    # A program the VM could not start (not there, not a program) is the agent's answer, not a failed request (user PC
    # 2026-11-16: `exec <VM> nosuch.exe` printed the raw reply).
    $result = Control $wid @{ cmd = 'run'; exe = $exe } 'run' -AllowRefusal
    $reply = $result.reply
    if ($reply -and $reply.outcome_unknown) {
        Say (L "게스트에서 시작하는 중입니다(큰 프로그램은 몇 초 더 걸립니다): $exe" "Starting in the VM (a large program takes a few more seconds): $exe")
        $deadline = (Get-Date).AddSeconds($waitSeconds)
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Seconds $pollSeconds
            $info = try { (Control $wid @{ cmd = 'info' } 'run-outcome').reply } catch { $null }
            if (-not $info) { continue }
            if ($reply.agent_pid -and "$($info.pid)" -ne "$($reply.agent_pid)") { return [pscustomobject]@{ Outcome = 'unknown'; Reason = 'agent_restarted' } }
            $mine = @($info.runs | Where-Object { $_ -and "$($_.run_id)" -eq "$($reply.run_id)" }) | Select-Object -First 1
            if ($mine -and $mine.pending -eq $false) {
                if ($mine.error) { return [pscustomobject]@{ Outcome = 'failed'; Error = [string]$mine.error; Win32 = $mine.win32 } }
                return [pscustomobject]@{ Outcome = 'started'; Pid = $mine.pid; Waited = $true; ElapsedMs = $mine.elapsed_ms }
            }
        }
        return [pscustomobject]@{ Outcome = 'unknown'; Reason = "no_outcome_in_${waitSeconds}s" }
    }
    if (-not $result.acknowledged) {
        if ($reply -and $reply.error -eq 'create_process') { return [pscustomobject]@{ Outcome = 'failed'; Error = 'create_process'; Win32 = $reply.win32 } }
        return [pscustomobject]@{ Outcome = 'refused'; Reply = $reply }
    }
    return [pscustomobject]@{ Outcome = 'started'; Pid = $reply.pid; Waited = $false }
}

# ---- exec, cp and the input commands (2026-12-03): the agent's jobs (guest\WorkspaceAgent\guest_jobs.hpp) ----
# One control call of the job family; returns the agent's reply. The request goes in one file of this launcher
# process, removed by Remove-JobActionFile, so a command line or a path is not left in a file per call. A call that
# brought no reply from the agent (the agent is busy or moving to another session, the broker is busy) is $null.
$script:jobActionFile = $null
function Control-Job([string]$wid, [hashtable]$action) {
    Clear-StaleActionFiles
    if (-not $script:jobActionFile) { $script:jobActionFile = Join-Path $logDir ("action-job-{0}.json" -f $PID) }
    [IO.File]::WriteAllText($script:jobActionFile, ($action | ConvertTo-Json -Compress), (New-Object Text.UTF8Encoding($false)))
    $r = Invoke-Dbictl @('workspace', 'control', '--root', $Root, '--id', $wid, '--action', $script:jobActionFile)
    $script:jobCallText = [string]$r.Text
    if ($r.Json -and $r.Json.result -and $r.Json.result.reply -and $null -ne $r.Json.result.reply.ok) { return $r.Json.result.reply }
    # This root's broker is another version (the VM was started before an update): it does not know these requests.
    if ($r.Json -and $r.Json.error -and ([string]$r.Json.error.code -eq 'broker_version_mismatch' -or
        ([string]$r.Json.error.code -eq 'invalid_action' -and [string]$r.Json.error.message -match 'Unsupported guest action'))) {
        throw (L '이 VM은 다른 버전으로 켠 것이라 이 명령을 모릅니다. VM을 끄고 새로 켜세요.' 'This VM was started by another version and does not know this command. Stop it and run a new one.')
    }
    # Refused before it reached the agent (not running, not this root's VM, a request the broker does not take).
    if ($r.Json -and $r.Json.error -and [string]$r.Json.error.code -in 'workspace_not_running', 'workspace_not_owned', 'broker_unavailable', 'invalid_action', 'share_not_attached') {
        throw (L "VM에 요청하지 못했습니다($($r.Json.error.code)): $(Get-SafeText ([string]$r.Json.error.message) 200)" "The request did not reach the VM ($($r.Json.error.code)): $(Get-SafeText ([string]$r.Json.error.message) 200)")
    }
    return $null
}
function Remove-JobActionFile {
    if ($script:jobActionFile) { Remove-Item -LiteralPath $script:jobActionFile -Force -ErrorAction SilentlyContinue }
}
# The same call, tried again while no reply comes (up to about $seconds).
function Control-JobRetry([string]$wid, [hashtable]$action, [int]$seconds = 30) {
    $deadline = (Get-Date).AddSeconds($seconds)
    while ($true) {
        $reply = Control-Job $wid $action
        if ($reply) { return $reply }
        if ((Get-Date) -ge $deadline) { throw (L "VM이 $seconds 초 동안 답하지 않았습니다: $(Get-SafeText $script:jobCallText.Trim() 300)" "The VM gave no answer for $seconds s: $(Get-SafeText $script:jobCallText.Trim() 300)") }
        Start-Sleep -Milliseconds 700
    }
}
# What the agent said no with, in words.
function Get-JobRefusal($reply) {
    switch ([string]$reply.error) {
        'unknown_command' { return (L '이 VM의 에이전트는 이 명령을 모릅니다(이 명령이 생기기 전에 켠 VM). VM을 껐다 다시 켜세요.' "This VM's agent does not know this command (the VM was started before the command existed). Stop the VM and run a new one.") }
        'jobs_full' { return (L 'VM에서 도는 작업이 너무 많습니다(32개). 끝나기를 기다리거나 VM을 다시 켜세요.' 'Too many jobs run in the VM (32). Wait for some to end, or start a new VM.') }
        'job_not_found' { return (L 'VM이 그 작업을 모릅니다(에이전트가 다시 시작됐을 수 있습니다).' 'The VM does not know that job (its agent may have restarted).') }
        default { return (L "VM이 거부했습니다: $(Get-SafeText ($reply | ConvertTo-Json -Compress) 300)" "The VM refused: $(Get-SafeText ($reply | ConvertTo-Json -Compress) 300)") }
    }
}
# The encoding a program's output bytes are read with: oem (the system's console code page, which a program in the VM
# writes: the VM runs this PC's Windows), utf8, or a code page number.
function Get-OutputEncoding([string]$name) {
    $key = ([string]$name).Trim().ToLowerInvariant()
    if ($key -in 'utf8', 'utf-8', '65001') { return (New-Object Text.UTF8Encoding($false)) }
    if ($key -match '^\d{3,5}$') { return [Text.Encoding]::GetEncoding([int]$key) }
    if ($key -and $key -ne 'oem') { throw (L "출력 인코딩은 oem, utf8 또는 코드 페이지 번호입니다: $name" "The output encoding is oem, utf8 or a code page number: $name") }
    $oem = 0
    try { $oem = [int](Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Control\Nls\CodePage' -Name OEMCP -ErrorAction Stop).OEMCP } catch { $oem = 0 }
    if (-not $oem) { $oem = [Globalization.CultureInfo]::CurrentCulture.TextInfo.OEMCodePage }
    return [Text.Encoding]::GetEncoding($oem)
}
# A program's output for this (elevated) console: control characters other than tab are dropped - an escape sequence
# can redraw the screen or reach the clipboard - and so are the characters that reorder text. With -Json the text
# goes out as it is (a program reads it, as JSON).
function Get-CleanOutput([string]$text) {
    return ([string]$text) -replace '[\x00-\x08\x0b-\x1f\x7f-\x9f\u061c\u200e\u200f\u202a-\u202e\u2066-\u2069]', ''
}
# Runs a program in the VM and follows it (agent exec_start, job_status). Text mode: every finished line of its
# stdout is written to the output as it comes, its stderr to this process's stderr. -Collect: nothing is written;
# both come back in the outcome (up to 4 MB each, the rest counted as cut). The outcome is left in
# $script:execOutcome: Outcome exited (ExitCode), detached (a window program under `auto`; it runs on), failed (the
# VM could not start it: Win32), timeout (it was ended), unknown (Reason).
function Invoke-GuestExec([string]$wid, [string]$line, [string]$mode, [string]$dir, [int]$limitSeconds, [Text.Encoding]$encoding, [switch]$Collect) {
    $script:execOutcome = [pscustomobject]@{ Outcome = 'unknown'; Reason = 'not_started'; ExitCode = $null; Pid = $null; Win32 = $null; Stdout = ''; Stderr = ''; Cut = $false; Dropped = [uint64]0; Killed = $false }
    $outcome = $script:execOutcome
    # The token names this start: asking again after a reply that did not come gets the same job, not a second program.
    $start = @{ cmd = 'exec_start'; line = $line; wait_ms = 1000; token = [guid]::NewGuid().ToString() }
    if ($dir) { $start.cwd = $dir }
    $reply = Control-JobRetry $wid $start 20
    # A VM started before this command existed: its agent only knows the plain start (the caller falls back to it).
    if (-not $reply.ok -and [string]$reply.error -eq 'unknown_command') { $outcome.Outcome = 'old_agent'; return }
    if (-not $reply.ok) { throw (Get-JobRefusal $reply) }
    $jobId = [uint64]$reply.job_id
    $agentPid = "$($reply.agent_pid)"
    $streams = @{}
    foreach ($name in 'stdout', 'stderr') { $streams[$name] = @{ Next = [uint64]0; Decoder = $encoding.GetDecoder(); Pending = (New-Object Text.StringBuilder); All = (New-Object Text.StringBuilder) } }
    $keep = 4MB
    $began = Get-Date
    $settled = 0
    $finished = $false
    try {
        while ($true) {
            if ("$($reply.agent_pid)" -ne $agentPid) { $outcome.Outcome = 'unknown'; $outcome.Reason = 'agent_restarted'; $finished = $true; break }
            $state = [string]$reply.state
            if ($state -notin 'starting', 'running', 'exited', 'failed') { throw (L "VM이 모르는 상태를 답했습니다: $(Get-SafeText $state 40)" "The VM answered with a state this launcher does not know: $(Get-SafeText $state 40)") }
            if ($reply.pid) { $outcome.Pid = [uint32]$reply.pid }
            foreach ($name in 'stdout', 'stderr') {
                $s = $streams[$name]
                if ($null -eq $reply.$name) { continue }
                $from = [uint64]$reply."${name}_offset"
                $bytes = [Convert]::FromBase64String([string]$reply.$name)
                # Bytes the VM dropped before they were read (the program wrote faster than it was read).
                if ($from -gt $s.Next) { $outcome.Dropped += ($from - $s.Next) }
                $s.Next = [uint64]$reply."${name}_next"
                if (-not $bytes.Length) { continue }
                $chars = New-Object char[] ($encoding.GetMaxCharCount($bytes.Length))
                $count = $s.Decoder.GetChars($bytes, 0, $bytes.Length, $chars, 0, $false)
                $text = New-Object string ($chars, 0, $count)
                if ($Collect) {
                    if ($s.All.Length + $text.Length -le $keep) { $null = $s.All.Append($text) }
                    else { if ($s.All.Length -lt $keep) { $null = $s.All.Append($text.Substring(0, $keep - $s.All.Length)) }; $outcome.Cut = $true }
                    continue
                }
                $null = $s.Pending.Append($text)
                $whole = $s.Pending.ToString()
                $cut = $whole.LastIndexOf("`n")
                # A program that never ends a line: what has gathered is shown as it is once it passes 64 KB.
                if ($cut -lt 0 -and $whole.Length -gt 65536) { $cut = $whole.Length - 1 }
                if ($cut -lt 0) { continue }
                $null = $s.Pending.Clear().Append($whole.Substring($cut + 1))
                foreach ($one in ($whole.Substring(0, $cut) -split "`n")) {
                    $shown = Get-CleanOutput $one.TrimEnd("`r")
                    if ($name -eq 'stdout') { $shown } else { [Console]::Error.WriteLine($shown) }
                }
            }
            if ($state -eq 'failed') { $outcome.Outcome = 'failed'; $outcome.Win32 = $reply.win32; $finished = $true; break }
            if ($state -eq 'running' -and $mode -eq 'auto' -and $reply.gui -eq $true) {
                # A window program: it runs on, and the VM is told that nobody reads its output any more.
                $outcome.Outcome = 'detached'; $finished = $true
                try { $null = Control-Job $wid @{ cmd = 'job_release'; job_id = $jobId } } catch { }
                break
            }
            if ($state -eq 'exited') {
                $drained = ([uint64]$reply.stdout_total -eq $streams.stdout.Next) -and ([uint64]$reply.stderr_total -eq $streams.stderr.Next)
                # A program it started may still hold the pipes open: two more looks, then what is read is all.
                if ($drained -and (($reply.stdout_closed -and $reply.stderr_closed) -or $settled -ge 2)) {
                    $outcome.Outcome = 'exited'; $outcome.ExitCode = [uint32]$reply.exit_code; $outcome.Killed = [bool]$reply.killed; $finished = $true; break
                }
                if ($drained) { $settled++; Start-Sleep -Milliseconds 200 }
            }
            $elapsed = ((Get-Date) - $began).TotalSeconds
            if ($state -eq 'starting' -and $elapsed -ge 180) { $outcome.Outcome = 'unknown'; $outcome.Reason = 'no_start_in_180s'; $finished = $true; break }
            if ($limitSeconds -gt 0 -and $state -eq 'running' -and $elapsed -ge $limitSeconds) {
                $null = Control-JobRetry $wid @{ cmd = 'job_kill'; job_id = $jobId } 20
                $outcome.Outcome = 'timeout'; $finished = $true; break
            }
            $reply = Control-JobRetry $wid @{ cmd = 'job_status'; job_id = $jobId; stdout_offset = $streams.stdout.Next; stderr_offset = $streams.stderr.Next; wait_ms = 1000 } 45
            if (-not $reply.ok) { throw (Get-JobRefusal $reply) }
        }
    } finally {
        # Left by Ctrl+C or an error while the program still runs: it is ended, not left behind.
        if (-not $finished) { try { $null = Control-Job $wid @{ cmd = 'job_kill'; job_id = $jobId } } catch {} }
    }
    foreach ($name in 'stdout', 'stderr') {
        $s = $streams[$name]
        if ($Collect) { continue }
        $rest = $s.Pending.ToString()
        if ($rest) { $shown = Get-CleanOutput $rest.TrimEnd("`r"); if ($name -eq 'stdout') { $shown } else { [Console]::Error.WriteLine($shown) } }
    }
    if ($Collect) { $outcome.Stdout = $streams.stdout.All.ToString(); $outcome.Stderr = $streams.stderr.All.ToString() }
}
# A Windows exit code (0..4294967295) as the number `exit` takes: the same 32 bits.
function ConvertTo-ExitCode($code) {
    $value = [uint32]$code
    if ($value -le [int]::MaxValue) { return [int]$value }
    return [BitConverter]::ToInt32([BitConverter]::GetBytes($value), 0)
}
# The two folders a VM's cp passes through, under the launcher's files folder (Get-FileCopyFolder: this user, SYSTEM,
# Administrators; the VMs' worker accounts read): cp-in, shared read-only, holds what goes into the VM for the time
# of one copy; cp-out, shared writable, is where the VM puts what comes out. Each is shared with the VM once and
# stays so while the VM runs (a workspace keeps at most 256 share records, so a share per copy would run out).
# They go with the VM's other file copies when it has ended (Clear-FileCopies). Returns { Folder; ShareId }.
function Get-TransferShare([string]$wid, [bool]$writable) {
    $folder = Join-Path (Get-FileCopyFolder) ("{0}\{1}" -f $wid, $(if ($writable) { 'cp-out' } else { 'cp-in' }))
    # The VM's folder above it too: looked at before anything is made in it, and again once the folder is there.
    if (Test-LauncherPathLinked $folder) { throw (L "전송 폴더가 링크를 거칩니다(쓰지 않음): $folder" "The transfer folder goes through a link (not used): $folder") }
    if (-not (Test-Path -LiteralPath $folder)) {
        New-Item -ItemType Directory -Force -Path $folder | Out-Null
        if ($writable) {
            # Out of the VM: the VM's worker account writes here.
            $acl = Get-Acl -LiteralPath $folder
            $acl.AddAccessRule((New-Object Security.AccessControl.FileSystemAccessRule((New-Object Security.Principal.SecurityIdentifier('S-1-5-83-0')),
                'Modify', [Security.AccessControl.InheritanceFlags]'ContainerInherit, ObjectInherit', [Security.AccessControl.PropagationFlags]::None, 'Allow')))
            Set-Acl -LiteralPath $folder -AclObject $acl
        }
    }
    if (Test-LauncherPathLinked $folder) { throw (L "전송 폴더가 링크입니다(쓰지 않음): $folder" "The transfer folder is a link (not used): $folder") }
    $list = Invoke-Dbictl @('workspace', 'shares', '--root', $Root, '--id', $wid)
    if (-not $list.Json -or -not $list.Json.ok) { throw (L "VM의 공유 목록을 읽지 못했습니다: $(Get-SafeText $list.Text.Trim() 300)" "Could not read the VM's shares: $(Get-SafeText $list.Text.Trim() 300)") }
    $mine = @($list.Json.result.shares | Where-Object { $_ -and [string]$_.state -eq 'Attached' -and ([string]$_.host_path).TrimEnd('\') -ieq $folder -and [bool]$_.read_only -eq (-not $writable) }) | Select-Object -First 1
    if ($mine) { return [pscustomobject]@{ Folder = $folder; ShareId = [string]$mine.id } }
    $arguments = @('workspace', 'share', '--root', $Root, '--id', $wid, '--path', $folder, '--confirm-share')
    if ($writable) { $arguments += '--writable' }
    $r = Invoke-Dbictl $arguments
    if (-not $r.Json -or -not $r.Json.ok -or -not $r.Json.result.share_id) { throw (L "전송 폴더를 VM에 붙이지 못했습니다: $(Get-SafeText $r.Text.Trim() 300)" "Could not share the transfer folder with the VM: $(Get-SafeText $r.Text.Trim() 300)") }
    $shareId = [string]$r.Json.result.share_id
    $state = Wait-ShareState $wid $shareId 'Attached'
    if ($state -ne 'Attached') { throw (L "전송 폴더가 VM에 붙지 않았습니다(상태 $state)." "The transfer folder did not reach the VM (state $state).") }
    return [pscustomobject]@{ Folder = $folder; ShareId = $shareId }
}
# Whether a file or folder is, or holds, a link (any reparse point). Folders that are links are not entered.
function Test-TreeHasLink([string]$path) {
    $item = Get-Item -LiteralPath $path -Force
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { return $true }
    if (-not $item.PSIsContainer) { return $false }
    $pending = New-Object 'System.Collections.Generic.Stack[System.IO.DirectoryInfo]'
    $pending.Push([IO.DirectoryInfo]$item)
    while ($pending.Count) {
        foreach ($child in $pending.Pop().GetFileSystemInfos()) {
            if ($child.Attributes -band [IO.FileAttributes]::ReparsePoint) { return $true }
            if ($child -is [IO.DirectoryInfo]) { $pending.Push($child) }
        }
    }
    return $false
}
# Removes what one copy left in a transfer folder (or the folder a received item was moved to): only something under
# this launcher's files folder, never a link, and nothing in it is followed (a tree that holds a link is left and
# said). What lies in cp-out - the folder a VM can write to - is first taken out of it with one rename, so that what
# is checked for links is what is deleted (host-safety review 2026-12-03).
function Remove-TransferItem([string]$path) {
    if (-not $path -or -not (Test-Path -LiteralPath $path)) { return }
    $base = [IO.Path]::GetFullPath((Join-Path $logDir 'files')).TrimEnd('\') + '\'
    $full = [IO.Path]::GetFullPath($path)
    if (-not $full.StartsWith($base, [StringComparison]::OrdinalIgnoreCase) -or $full.Length -le $base.Length + 37) { return }
    # The folders above it are this launcher's own: with a link among them, what would be deleted lies somewhere else.
    if (Test-LauncherPathLinked (Split-Path $full -Parent)) { Say (L "전송 폴더가 링크를 거쳐 지우지 않았습니다: $full" "The transfer folder goes through a link, so nothing was deleted: $full"); return }
    try {
        $item = Get-Item -LiteralPath $full -Force
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { Say (L "전송 폴더에 링크가 남았습니다(지우지 않음): $full" "A link is left in the transfer folder (not deleted): $full"); return }
        $holder = Split-Path $full -Parent
        if ((Split-Path $holder -Leaf) -eq 'cp-out') {
            $aside = Join-Path (Split-Path $holder -Parent) ("trash-{0}" -f ([guid]::NewGuid().ToString('N').Substring(0, 8)))
            New-Item -ItemType Directory -Force -Path $aside | Out-Null
            $moved = Join-Path $aside 'item'
            try { if ($item.PSIsContainer) { [IO.Directory]::Move($full, $moved) } else { [IO.File]::Move($full, $moved) } }
            catch {
                [IO.Directory]::Delete($aside)
                Say (L "전송 폴더에 남은 것을 꺼내지 못했습니다(VM 안 프로그램이 열고 있을 수 있습니다): $full" "What is left in the transfer folder could not be taken out (a program in the VM may hold it open): $full")
                return
            }
            $full = $aside
            $item = Get-Item -LiteralPath $full -Force
        }
        # Copy-Item/robocopy retain the source's ReadOnly attribute. Only cp-in contains host-created
        # staging copies and is shared read-only with the guest. Clear that bit on those copies after
        # transfer, never on the original or on a guest-writable cp-out/received item.
        $incomingCopy = (Split-Path $holder -Leaf) -eq 'cp-in'
        if (-not $item.PSIsContainer) {
            if ($incomingCopy -and ($item.Attributes -band [IO.FileAttributes]::ReadOnly)) {
                $item.Attributes = $item.Attributes -band (-bnot [IO.FileAttributes]::ReadOnly)
            }
            [IO.File]::Delete($full); return
        }
        if (Test-TreeHasLink $full) { Say (L "전송 폴더에 링크가 있어 지우지 않았습니다: $full" "The transfer folder holds a link, so it was not deleted: $full"); return }
        if ($incomingCopy) {
            foreach ($copy in $item.GetFiles('*', [IO.SearchOption]::AllDirectories)) {
                if ($copy.Attributes -band [IO.FileAttributes]::ReadOnly) {
                    $copy.Attributes = $copy.Attributes -band (-bnot [IO.FileAttributes]::ReadOnly)
                }
            }
        }
        [IO.Directory]::Delete($full, $true)
    } catch { Say (L "전송 폴더를 비우지 못했습니다($full): $($_.Exception.Message)" "Could not clear the transfer folder (${full}): $($_.Exception.Message)") }
}
# Whether a file or folder that carries a reparse point is another name for some other place (a junction, a symbolic
# link: a "name surrogate"), read from its reparse tag. A folder a cloud provider keeps (OneDrive) carries a reparse
# point too, but is the place itself. .NET does not show the tag, so a small helper is compiled the first time one is
# met (Use-LauncherNative). When the tag cannot be read the answer is yes.
function Test-NameSurrogate([string]$path) {
    Use-LauncherNative
    $tag = [Wintainer.Launcher.Native]::ReparseTagOf($path)
    return ($tag -lt 0) -or (($tag -band 0x20000000) -ne 0)
}
# The helper for two things .NET does not show: an item's reparse tag, and what a drive letter stands for. Compiled
# the first time it is needed in a run.
function Use-LauncherNative {
    if ('Wintainer.Launcher.Native' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
namespace Wintainer.Launcher {
    public static class Native {
        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        struct Found {
            public uint attributes, createdLow, createdHigh, accessedLow, accessedHigh, writtenLow, writtenHigh, sizeHigh, sizeLow, reserved0, reserved1;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string name;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 14)] public string shortName;
        }
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern IntPtr FindFirstFileW(string name, out Found found);
        [DllImport("kernel32.dll")]
        static extern bool FindClose(IntPtr search);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern uint QueryDosDeviceW(string device, StringBuilder target, uint size);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern IntPtr CreateFileW(string name, uint access, uint share, IntPtr security, uint disposition, uint flags, IntPtr template);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern uint GetFinalPathNameByHandleW(IntPtr file, StringBuilder path, uint size, uint flags);
        [DllImport("kernel32.dll")]
        static extern bool CloseHandle(IntPtr handle);
        // Where a file or folder that is there really is, with every link on the way followed ("C:\real\place");
        // "" when it cannot be read. Opened for no access at all (0), shared with every other use.
        public static string FinalPathOf(string path) {
            IntPtr file = CreateFileW(path, 0, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero);
            if (file == new IntPtr(-1)) return "";
            try {
                StringBuilder target = new StringBuilder(2048);
                uint length = GetFinalPathNameByHandleW(file, target, (uint)target.Capacity, 0);
                if (length == 0 || length >= target.Capacity) return "";
                string found = target.ToString();
                if (found.StartsWith(@"\\?\UNC\", StringComparison.OrdinalIgnoreCase)) return @"\\" + found.Substring(8);
                return found.StartsWith(@"\\?\", StringComparison.Ordinal) ? found.Substring(4) : found;
            } finally { CloseHandle(file); }
        }
        // The reparse tag of the item, 0 when it has none, -1 when it cannot be read.
        public static long ReparseTagOf(string path) {
            Found found;
            IntPtr search = FindFirstFileW(path, out found);
            if (search == new IntPtr(-1)) return -1;
            FindClose(search);
            return (found.attributes & 0x400) != 0 ? (long)found.reserved0 : 0;
        }
        // What a drive letter ("C:") stands for: "\Device\HarddiskVolume3" for a volume, "\??\C:\folder" for a letter
        // made with subst; "" when it cannot be read.
        public static string DeviceOf(string drive) {
            StringBuilder target = new StringBuilder(1024);
            return QueryDosDeviceW(drive, target, (uint)target.Capacity) == 0 ? "" : target.ToString();
        }
    }
}
'@
}
# Whether what a drive letter stands for (DeviceOf) is a volume of this PC: not a folder (subst), not a network
# place, and not unknown.
function Test-VolumeDevice([string]$device) {
    # One name below \Device and nothing after it: a letter someone pointed at a folder of a volume
    # ("\Device\HarddiskVolume3\ProgramData") is another name for that folder too.
    return $device -match '^\\Device\\[^\\]+$' -and $device -notmatch '^\\Device\\(LanmanRedirector|Mup|WebDavRedirector|WinDfs)$'
}
# Why a drive letter cannot hold an end of a cp, or '' when it can. The rules of Get-CopyRefusal compare paths, and
# a letter that is another name for a folder (subst) or for a network place (which may be this PC's own disk again)
# would spell a protected folder in a way they do not see (host-safety review 2026-12-07).
function Get-DriveRefusal([string]$letter) {
    $drive = try { New-Object IO.DriveInfo($letter) } catch { $null }
    $volume = $false
    if ($drive -and $drive.DriveType -ne [IO.DriveType]::Network) {
        Use-LauncherNative
        $volume = Test-VolumeDevice ([Wintainer.Launcher.Native]::DeviceOf($letter + ':'))
    }
    if (-not $volume) { return (L '이 PC의 디스크에 있는 경로만 됩니다(네트워크 드라이브, subst 로 폴더에 붙인 드라이브 문자 제외)' 'only a path on a disk of this PC works (no network drive, no drive letter that subst gave to a folder)') }
    return ''
}
# Where a path of this PC really is, with every link on the way followed: the real place of its deepest part that
# is there, and the parts that are not there yet added as they are written. '' when it cannot be told.
function Get-RealPath([string]$path) {
    Use-LauncherNative
    $current = [IO.Path]::GetFullPath($path).TrimEnd('\')
    $rest = @()
    while ($true) {
        $real = [Wintainer.Launcher.Native]::FinalPathOf($(if ($current.Length -le 2) { $current + '\' } else { $current }))
        if ($real) { return ((@($real.TrimEnd('\')) + $rest) -join '\') }
        if ($current.Length -le 2) { return '' }
        $rest = @(Split-Path -Path $current -Leaf) + $rest
        $current = ([string](Split-Path -Path $current -Parent)).TrimEnd('\')
    }
}
# Whether something at this path is another name for some other place (a junction, a symbolic link). No when nothing
# is there; yes when it cannot be told.
function Test-LinkAt([string]$path) {
    $attributes = 0
    try { $attributes = [IO.File]::GetAttributes($path) }
    catch [IO.FileNotFoundException] { return $false }
    catch [IO.DirectoryNotFoundException] { return $false }
    catch { return $true }
    return [bool](($attributes -band [IO.FileAttributes]::ReparsePoint) -and (Test-NameSurrogate $path))
}
# The one spelling of a path of this PC for cp: full, without the trailing dots and spaces Windows drops, and every
# part that exists under its long name (an 8.3 name is another spelling of the same folder). Parts that do not exist
# yet stay as typed. The rules of Get-CopyRefusal are about where files really land, so they look at this spelling,
# and for a destination no part may be another name for some other place (a junction or a symbolic link). A part
# that is there but cannot be looked up (the folder above it cannot be listed) stops the copy: neither its real
# name nor its kind can be read, so the rules would look at a spelling that may not be the place.
function Get-HostPathForCopy([string]$path, [bool]$destination) {
    # No * or ?: the look-up below reads a part as a pattern, and would take what the pattern finds for the part.
    if ($path -match '[*?]') { throw (L "경로에 * 나 ? 는 쓰지 않습니다: $path" "A path takes no * or ?: $path") }
    $full = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($path))
    if ($full -notmatch '^[A-Za-z]:\\') { return $full }
    $at = $full.Substring(0, 3)
    foreach ($part in @($full.Substring(3).Split('\') | Where-Object { $_ })) {
        $found = @()
        try { if ([IO.Directory]::Exists($at)) { $found = @([IO.Directory]::GetFileSystemEntries($at, $part)) } } catch { $found = @() }
        if ($found.Count -ne 1) {
            $at = Join-Path $at $part
            $there = $true
            try { $null = [IO.File]::GetAttributes($at) }
            catch [IO.FileNotFoundException] { $there = $false }
            catch [IO.DirectoryNotFoundException] { $there = $false }
            catch { }
            if ($there) { throw (L "경로의 이 부분은 확인할 수 없어 쓰지 않습니다(위 폴더의 목록을 읽을 수 없음): $at" "This part of the path cannot be checked (the folder above it cannot be listed), so it is not used: $at") }
            continue
        }
        $at = [string]$found[0]
        if ($destination -and ([IO.File]::GetAttributes($at) -band [IO.FileAttributes]::ReparsePoint) -and (Test-NameSurrogate $at)) {
            throw (L "받을 자리가 링크(정션, 심볼릭 링크)를 거칩니다(쓰지 않음): $at" "The place to receive it goes through a link (junction or symbolic link), which is not used: $at")
        }
    }
    return $at
}
# Why a path of this PC cannot be one end of a cp, or '' when it can (host-safety review 2026-12-03). Either end is a
# full local path below a drive's root and does not touch this launcher's own folders: a source that holds them would
# be copied into itself. A destination is also never, never holds and never lies in Windows, ProgramData or the
# product's own folder.
function Get-CopyRefusal([string]$full, [bool]$destination) {
    if ($full -notmatch '^[A-Za-z]:\\') { return (L '이 PC의 전체 경로(예: C:\자료\in.csv)만 됩니다' 'only a full local path of this PC works (for example C:\data\in.csv)') }
    $trimmed = $full.TrimEnd('\')
    if ($trimmed.Length -le 2) { return (L '드라이브 루트는 쓰지 않습니다' 'a drive root is never used') }
    $drive = Get-DriveRefusal $full.Substring(0, 1)
    if ($drive) { return $drive }
    $protected = @($Root, $logDir)
    if ($destination) { $protected += @($env:windir, $env:ProgramData, (Split-Path $dbictl -Parent)) }
    # The path as it is written and where it really is (a source may lie behind a link).
    $places = @($trimmed)
    $real = Get-RealPath $full
    if ($real) { $places += $real.TrimEnd('\') }
    foreach ($one in $protected) {
        if (-not $one) { continue }
        # A protected folder in every spelling: as it is written, the one Get-HostPathForCopy gives the path that is
        # looked at (long names - a work folder may be configured under an 8.3 name), and where it really is (a
        # work folder or a product folder may be reached through a link).
        $spellings = @([IO.Path]::GetFullPath($one).TrimEnd('\'))
        try { $spellings += (Get-HostPathForCopy $one $false).TrimEnd('\') } catch { }
        $real = Get-RealPath $one
        if ($real) { $spellings += $real.TrimEnd('\') }
        foreach ($p in @($spellings | Select-Object -Unique)) {
            foreach ($place in @($places | Select-Object -Unique)) {
                if ([string]::Equals($place, $p, [StringComparison]::OrdinalIgnoreCase) -or $place.StartsWith($p + '\', [StringComparison]::OrdinalIgnoreCase) -or
                    $p.StartsWith($place + '\', [StringComparison]::OrdinalIgnoreCase)) {
                    return (L "보호된 폴더와 겹칩니다($p)" "it overlaps a protected folder ($p)")
                }
            }
        }
    }
    return ''
}
# Copies a file, or a folder with what is in it, that must hold no link: every folder and every file is looked at
# again right before it is used, and a link (any reparse point) stops the copy. A file that is already there is
# replaced. What arrives is a plain file: the hidden and system marks a VM may have set are not carried over.
# Where it lands is looked at the same way: a folder or a file that is already there and is another name for some
# other place (a junction, a symbolic link) is not written through - the folder asked for may hold such a link
# further down, where the checks of the path itself (Get-HostPathForCopy) do not reach. A link somebody makes
# between the look and the write is not caught by this.
function Copy-PlainTree([string]$from, [string]$to) {
    $linked = { param($where) throw (L "링크가 있어 복사를 멈췄습니다: $where" "A link stopped the copy: $where") }
    $landing = { param($where) if (Test-LinkAt $where) { throw (L "받을 자리에 링크가 있어 복사를 멈췄습니다: $where" "A link where the copy lands stopped the copy: $where") } }
    $top = Get-Item -LiteralPath $from -Force
    if ($top.Attributes -band [IO.FileAttributes]::ReparsePoint) { & $linked $from }
    $plain = { param($file) [IO.File]::SetAttributes($file, [IO.FileAttributes]::Normal) }
    if (-not $top.PSIsContainer) { & $landing $to; [IO.File]::Copy($from, $to, $true); & $plain $to; return }
    $pending = New-Object 'System.Collections.Generic.Stack[object]'
    $pending.Push([string[]]@($from, $to))
    while ($pending.Count) {
        $pair = $pending.Pop()
        $folder = New-Object IO.DirectoryInfo ([string]$pair[0])
        if ($folder.Attributes -band [IO.FileAttributes]::ReparsePoint) { & $linked $folder.FullName }
        & $landing ([string]$pair[1])
        $null = [IO.Directory]::CreateDirectory([string]$pair[1])
        foreach ($child in $folder.GetFileSystemInfos()) {
            if ($child.Attributes -band [IO.FileAttributes]::ReparsePoint) { & $linked $child.FullName }
            $target = Join-Path ([string]$pair[1]) $child.Name
            if ($child -is [IO.DirectoryInfo]) { $pending.Push([string[]]@($child.FullName, $target)) }
            else {
                # Looked at again right before it is read: listed as a plain file a moment ago, it must still be one.
                if ([IO.File]::GetAttributes($child.FullName) -band [IO.FileAttributes]::ReparsePoint) { & $linked $child.FullName }
                & $landing $target
                [IO.File]::Copy($child.FullName, $target, $true); & $plain $target
            }
        }
    }
}
# One cp at a time per VM (both transfer folders are shared by every copy of that VM): a lock file held for the call.
function Open-TransferLock([string]$wid, [int]$seconds = 120) {
    $file = Join-Path (Get-FileCopyFolder) "$wid\cp.lock"
    if (Test-LauncherPathLinked $file) { throw (L "전송 폴더가 링크를 거칩니다(쓰지 않음): $file" "The transfer folder goes through a link (not used): $file") }
    New-Item -ItemType Directory -Force -Path (Split-Path $file -Parent) | Out-Null
    $deadline = (Get-Date).AddSeconds($seconds)
    while ($true) {
        try { return [IO.File]::Open($file, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None) }
        catch [IO.IOException] {
            if ((Get-Date) -ge $deadline) { throw (L "이 VM의 다른 cp 가 끝나지 않았습니다($seconds 초 기다림)." "Another cp of this VM has not finished (waited $seconds s).") }
            Start-Sleep -Milliseconds 300
        }
    }
}
# A share of this VM by its id, waited for until it is in $want (Attached, Detached) or 30 s passed; its state.
function Wait-ShareState([string]$wid, [string]$shareId, [string]$want) {
    $state = ''
    for ($k = 0; $k -lt 100; $k++) {
        $list = Invoke-Dbictl @('workspace', 'shares', '--root', $Root, '--id', $wid)
        $row = if ($list.Json -and $list.Json.ok) { @($list.Json.result.shares | Where-Object { $_.id -eq $shareId }) | Select-Object -First 1 } else { $null }
        if ($row) { $state = [string]$row.state } elseif ($list.Json -and $list.Json.ok -and $want -eq 'Detached') { return 'Detached' }
        if ($state -eq $want -or ($state -and $state -notin 'Attaching', 'Detaching', 'Attached')) { return $state }
        Start-Sleep -Milliseconds 300
    }
    return $state
}
# One copy job in the VM, followed to its end; the agent's last answer.
function Invoke-GuestCopy([string]$wid, [string]$shareId, [string]$direction, [string]$leaf, [string]$guestPath) {
    $reply = Control-JobRetry $wid @{ cmd = 'copy_start'; share = $shareId; direction = $direction; name = $leaf; path = $guestPath; token = [guid]::NewGuid().ToString() } 20
    if (-not $reply.ok) { throw (Get-JobRefusal $reply) }
    $jobId = [uint64]$reply.job_id
    $finished = $false
    $told = Get-Date
    try {
        while ([string]$reply.state -in 'starting', 'running') {
            if (((Get-Date) - $told).TotalSeconds -ge 5) { $told = Get-Date; Say ((L '복사 중: 파일 {0}개, {1:N1} MB' 'Copying: {0} file(s), {1:N1} MB') -f [uint64]$reply.files, ([double]$reply.bytes / 1MB)) }
            $reply = Control-JobRetry $wid @{ cmd = 'job_status'; job_id = $jobId; wait_ms = 1000 } 45
            if (-not $reply.ok) { throw (Get-JobRefusal $reply) }
        }
        $finished = $true
    } finally {
        if (-not $finished) { try { $null = Control-Job $wid @{ cmd = 'job_kill'; job_id = $jobId } } catch {} }
    }
    return $reply
}
# cp: a file or folder of this PC into the VM (to_vm), or out of it (from_vm), through the VM's transfer folders.
# Returns { Files; Bytes; SkippedLinks; Target }.
function Copy-WithVm([string]$wid, [string]$direction, [string]$hostPath, [string]$guestPath) {
    $intoVm = $direction -eq 'to_vm'
    # One spelling first, then the rules: looked at as typed, "C:\ProgramData." or an 8.3 name passed them, and Windows
    # reads both as C:\ProgramData (host-safety review 2026-12-04).
    $hostFull = Get-HostPathForCopy $hostPath (-not $intoVm)
    $refusal = Get-CopyRefusal $hostFull (-not $intoVm)
    if ($refusal) { throw (L "이 경로는 cp 에 쓰지 않습니다($hostFull): $refusal" "This path is not used for cp (${hostFull}): $refusal") }
    if ($intoVm -and -not (Test-Path -LiteralPath $hostFull)) { throw (L "이 PC에 그 경로가 없습니다: $hostFull" "This PC has no such path: $hostFull") }
    # The path in the VM is taken as typed, part by part: "." and ".." are refused (the VM would resolve them, and what
    # is received is named after the last part; PowerShell's own Split-Path quietly resolves them, lab 2026-12-03).
    $guestParts = @((($guestPath -replace '/', '\').TrimEnd('\')) -split '\\')
    if (@($guestParts | Where-Object { $_ -match '^\.+$' }).Count) { throw (L "VM 안 경로에 . 이나 .. 은 쓰지 않습니다: $guestPath" "A path in the VM takes no . or .. part: $guestPath") }
    $target = $null
    if (-not $intoVm) {
        # Where it lands on this PC, decided before anything is asked of the VM: inside the named folder under the
        # name of what is copied, or as the named path itself. The name comes from the VM path as typed, so it must
        # be a real name: "." or ".." (or nothing) would put the copy somewhere else.
        $intoFolder = Test-Path -LiteralPath $hostFull -PathType Container
        if ($intoFolder) {
            $guestLeaf = [string]$guestParts[-1]
            if (-not $guestLeaf -or $guestLeaf -match '[\\/:*?"<>|\x00-\x1f]' -or $guestLeaf -match '^[. ]+$' -or $guestLeaf -match '[. ]$') {
                throw (L "VM 안 경로의 마지막 이름으로 받을 이름을 정할 수 없습니다(파일·폴더 이름으로 끝나야 합니다): $guestPath" "The last name of the VM path cannot name what is received (it must end in a file or folder name): $guestPath")
            }
            $target = [IO.Path]::GetFullPath((Join-Path $hostFull $guestLeaf))
            if (-not [string]::Equals((Split-Path $target -Parent).TrimEnd('\'), $hostFull.TrimEnd('\'), [StringComparison]::OrdinalIgnoreCase)) { throw (L "받을 자리가 정한 폴더 밖입니다: $target" "The place to receive it is outside the named folder: $target") }
        } else {
            $parent = Split-Path -Path $hostFull -Parent
            if (-not $parent -or -not (Test-Path -LiteralPath $parent -PathType Container)) { throw (L "받을 폴더가 이 PC에 없습니다: $parent" "The folder to copy into does not exist on this PC: $parent") }
            $target = $hostFull
        }
        $refusal = Get-CopyRefusal $target $true
        if ($refusal) { throw (L "이 경로는 cp 에 쓰지 않습니다($target): $refusal" "This path is not used for cp (${target}): $refusal") }
        # The same reading of "link" as for the folders on the way (Get-HostPathForCopy): a junction or a symbolic
        # link, not a file or folder a cloud provider keeps (OneDrive), which is the place itself.
        if (Test-LinkAt $target) { throw (L "받을 자리가 링크입니다(쓰지 않음): $target" "The place to receive it is a link (not used): $target") }
    }
    $lock = Open-TransferLock $wid
    $staged = $null
    $received = $null
    try {
        $share = Get-TransferShare $wid (-not $intoVm)
        if ($intoVm) {
            $leaf = Split-Path -Path $hostFull.TrimEnd('\') -Leaf
            $staged = Join-Path $share.Folder $leaf
            Remove-TransferItem $staged
            if (Test-Path -LiteralPath $hostFull -PathType Container) {
                # /XJ: junctions and symbolic links are left out (never followed).
                & (Join-Path $env:windir 'System32\robocopy.exe') $hostFull $staged /E /XJ /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
                if ($LASTEXITCODE -ge 8) { throw (L "폴더를 전송 폴더로 복사하지 못했습니다(robocopy $LASTEXITCODE): $hostFull" "Could not copy the folder into the transfer folder (robocopy $LASTEXITCODE): $hostFull") }
                $global:LASTEXITCODE = 0
            } else { Copy-Item -LiteralPath $hostFull -Destination $staged -ErrorAction Stop }
        } else {
            $leaf = 'item'
            $staged = Join-Path $share.Folder $leaf
            Remove-TransferItem $staged
            if (Test-Path -LiteralPath $staged) { throw (L "전송 폴더에 앞선 복사의 것이 남아 있어 받지 않았습니다: $staged" "Something of an earlier copy is left in the transfer folder, so nothing was received: $staged") }
        }
        $reply = Invoke-GuestCopy $wid $share.ShareId $direction $leaf $guestPath
        if ([string]$reply.state -ne 'done') {
            $where = if ($reply.failed_path) { Get-SafeText ([string]$reply.failed_path) 200 } else { '' }
            throw ((L "VM 안 복사가 끝나지 못했습니다({0}, Windows 오류 {1}){2}" "The copy in the VM did not finish ({0}, Windows error {1}){2}") -f (Get-SafeText ([string]$reply.state) 20), (Get-Win32Text $reply.win32), $(if ($where) { ": $where" } else { '' }))
        }
        $result = [pscustomobject]@{ Files = [uint64]$reply.files; Bytes = [uint64]$reply.bytes; SkippedLinks = [uint64]$reply.skipped_links; Target = [string]$reply.target }
        if ($intoVm) { return $result }
        # Out of the VM: what it left is first moved out of the shared folder (one rename; the VM then has no path to
        # the folders, though it can still write into a file it made a second name for - a hard link - which changes
        # what is copied and nothing else), then copied entry by entry to where it was asked for - a link anywhere
        # stops it - and the moved copy is removed.
        if (-not (Test-Path -LiteralPath $staged)) { throw (L 'VM이 복사했다고 했지만 전송 폴더에 아무것도 없습니다.' 'The VM reported a copy, but the transfer folder is empty.') }
        if ((Get-Item -LiteralPath $staged -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw (L 'VM이 남긴 것이 링크라 받지 않았습니다.' 'What the VM left is a link, so it was not received.') }
        $received = Join-Path (Split-Path $share.Folder -Parent) ("recv-{0}" -f ([guid]::NewGuid().ToString('N').Substring(0, 8)))
        New-Item -ItemType Directory -Force -Path $received | Out-Null
        $got = Join-Path $received 'item'
        try {
            if (Test-Path -LiteralPath $staged -PathType Container) { [IO.Directory]::Move($staged, $got) } else { [IO.File]::Move($staged, $got) }
        } catch { throw (L "VM이 남긴 것을 전송 폴더에서 꺼내지 못했습니다(VM 안 프로그램이 아직 열고 있을 수 있습니다): $($_.Exception.Message)" "Could not take what the VM left out of the transfer folder (a program in the VM may still hold it open): $($_.Exception.Message)") }
        $staged = $null
        if (Test-TreeHasLink $got) { throw (L 'VM이 남긴 것에 링크가 있어 받지 않았습니다.' 'What the VM left holds a link, so it was not received.') }
        if ((Test-Path -LiteralPath $got -PathType Leaf) -and (Test-Path -LiteralPath $target -PathType Container)) { throw (L "받을 자리에 같은 이름의 폴더가 있습니다: $target" "A folder of that name is in the way: $target") }
        if ((Test-Path -LiteralPath $got -PathType Container) -and (Test-Path -LiteralPath $target -PathType Leaf)) { throw (L "받을 자리에 같은 이름의 파일이 있습니다: $target" "A file of that name is in the way: $target") }
        Copy-PlainTree $got $target
        $result.Target = $target
        return $result
    } finally {
        if ($staged) { Remove-TransferItem $staged }
        if ($received) { Remove-TransferItem $received }
        $lock.Dispose()
    }
}
# A key or a chord as virtual-key codes: names (ctrl, shift, alt, win, enter, esc, tab, space, backspace, delete,
# insert, home, end, pageup, pagedown, up, down, left, right, apps, printscreen, f1-f24), one letter or digit, or a
# code 1-254, joined by '+'. The same words GuestControl reads (host\GuestControl\commands.hpp chord_keys).
function ConvertTo-KeyCodes([string]$chord) {
    $names = @{ ctrl = 0x11; control = 0x11; shift = 0x10; alt = 0x12; win = 0x5B; windows = 0x5B; enter = 0x0D; 'return' = 0x0D; esc = 0x1B; escape = 0x1B
                tab = 0x09; space = 0x20; backspace = 0x08; delete = 0x2E; del = 0x2E; insert = 0x2D; ins = 0x2D; home = 0x24; end = 0x23
                pageup = 0x21; pgup = 0x21; pagedown = 0x22; pgdn = 0x22; up = 0x26; down = 0x28; left = 0x25; right = 0x27; apps = 0x5D
                printscreen = 0x2C; prtsc = 0x2C }
    $codes = @()
    foreach ($part in ([string]$chord).Trim().ToLowerInvariant() -split '\+') {
        $code = 0
        if ($part -cmatch '^[a-z]$') { $code = [int][char]$part.ToUpperInvariant() }
        elseif ($part -match '^[0-9]$') { $code = [int][char]$part }
        elseif ($part -match '^f([1-9]|1[0-9]|2[0-4])$') { $code = 0x70 + [int]$Matches[1] - 1 }
        elseif ($names.ContainsKey($part)) { $code = $names[$part] }
        elseif ($part -match '^\d{2,3}$' -and [int]$part -ge 1 -and [int]$part -le 254) { $code = [int]$part }
        else { throw (L "모르는 키입니다: '$part' (예: enter, ctrl+s, alt+f4, win+r)" "Unknown key: '$part' (for example enter, ctrl+s, alt+f4, win+r)") }
        if ($codes -contains $code) { throw (L "같은 키가 두 번 있습니다: $chord" "A key is named twice: $chord") }
        $codes += $code
    }
    if (-not $codes.Count -or $codes.Count -gt 6) { throw (L "키는 1~6개입니다: $chord" "A chord is 1 to 6 keys: $chord") }
    return , [int[]]$codes
}
# -Window HWND or HWND:PID as the action's fields; the pid of a bare HWND is looked up among the VM's windows.
function Get-WindowTarget([string]$wid, [string]$text) {
    if (-not $text) { return @{} }
    if ($text -match '^(?<h>\d{1,20}):(?<p>\d{1,10})$') { return @{ hwnd = [uint64]$Matches.h; pid = [uint32]$Matches.p } }
    if ($text -notmatch '^\d{1,20}$') { throw (L "--window 는 창 번호(HWND) 또는 HWND:PID 입니다(windows 명령이 보여 줍니다): $text" "--window takes a window handle (HWND) or HWND:PID (the windows command lists them): $text") }
    $list = Control $wid @{ cmd = 'windows' } 'windows'
    $found = @($list.reply.windows | Where-Object { $_ -and "$($_.hwnd)" -eq $text }) | Select-Object -First 1
    if (-not $found) { throw (L "VM에 그 창이 없습니다: $text" "The VM has no such window: $text") }
    return @{ hwnd = [uint64]$found.hwnd; pid = [uint32]$found.pid }
}
# One input action and its result: said in a line, or as JSON with -Json. A refusal by the VM is an error.
function Send-Input([string]$wid, [hashtable]$action, [string]$tag, [string]$done) {
    $result = Control $wid $action $tag -AllowRefusal
    if (-not $result.acknowledged) {
        $why = if ($result.reply -and $result.reply.error) { Get-SafeText ([string]$result.reply.error) 80 } else { Get-SafeText ($result.reply | ConvertTo-Json -Compress) 200 }
        throw (L "VM이 받지 않았습니다($why)." "The VM did not take it ($why).")
    }
    if ($Json) { ConvertTo-AsciiJson ([ordered]@{ ok = $true; vm = $wid; action = $action.cmd; reply = $result.reply }) }
    else { Say $done }
}

# -Resolution / resolution (D-20261110-02): the VM's own virtual monitor at WxH. WintainerDisplay.exe (agent payload,
# %SystemRoot%\DBI\bin) installs the Wintainer Display driver in that VM once - signed there with a one-time certificate
# trusted only in that VM (I-169) - and sets the size; a size the monitor does not offer yet plugs it again with that
# size first. The agent's run reports only the start, so the result is the agent's own screen size reaching WxH.
# Returns $true when it did.
# The wait covers the tool's own limits: its lock (one run at a time), signing (120 s) and two monitor waits.
function Set-VmResolution([string]$wid, [string]$size, [int]$Seconds = 240) {
    Say (L "화면을 $size 로 맞춥니다(VM 안 가상 모니터, 처음이면 드라이버 설치 포함 약 10초)." "Setting the screen to $size (the VM's virtual monitor; about 10 s the first time, with the driver install).")
    $t0 = Get-Date
    $started = Start-GuestProgram $wid ('"C:\Windows\DBI\bin\WintainerDisplay.exe" set --size {0}' -f $size) 30
    if ($started.Outcome -eq 'failed') {
        Say (L "해상도 도구를 시작하지 못했습니다($($started.Error) $($started.Win32)). 이 Wintainer 묶음에는 해상도 기능(Wintainer Display)이 없을 수 있습니다." "Could not start the resolution tool ($($started.Error) $($started.Win32)). This Wintainer package may not have the resolution feature (Wintainer Display).")
        return $false
    }
    if ($started.Outcome -eq 'refused') { Say (L "VM 에이전트가 해상도 도구 실행을 거부했습니다: $($started.Reply | ConvertTo-Json -Compress)" "The VM agent refused to start the resolution tool: $($started.Reply | ConvertTo-Json -Compress)"); return $false }
    $deadline = $t0.AddSeconds($Seconds)
    $seen = $null
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 2
        $info = try { (Control $wid @{ cmd = 'info' } 'resolution').reply } catch { $null }
        if (-not $info) { continue }
        $seen = "$($info.width)x$($info.height)"
        if ($seen -eq $size) {
            Say ((L "화면 크기 {0} ({1:N0}초)." "Screen size {0} ({1:N0} s).") -f $size, ((Get-Date) - $t0).TotalSeconds)
            return $true
        }
    }
    Say (L "화면 크기를 $size 로 확인하지 못했습니다(지금 $(if ($seen) { $seen } else { '알 수 없음' })). VM 안 기록: C:\Windows\DBI\display\last-result.json" "Could not confirm the screen at $size (now $(if ($seen) { $seen } else { 'unknown' })). Record inside the VM: C:\Windows\DBI\display\last-result.json")
    return $false
}

# This PC's qualification (D-20261030-02). Shipped records cover the builds checked in the lab; any other
# PC or Windows build writes its own observation (profiles.local) and trial record (contracts.local) next to
# dbictl, which reads them itself, runs a self-test, and keeps the result (qualifications.local). The
# launcher refuses a local record that has not passed its self-test.
$exeDir = Split-Path $dbictl -Parent
$localProfiles = Join-Path $exeDir 'profiles.local'
$localContracts = Join-Path $exeDir 'contracts.local'
$localQualifications = Join-Path $exeDir 'qualifications.local'
function Get-OsId {
    $v = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
    $machine = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment').PROCESSOR_ARCHITECTURE
    $arch = switch ($machine) { 'AMD64' { 'x64' } 'ARM64' { 'arm64' } 'x86' { 'x86' } default { throw (L "알 수 없는 아키텍처: $machine" "Unknown architecture: $machine") } }
    return "windows-$($v.CurrentBuildNumber).$($v.UBR)-$arch"
}
function Get-FileSha256([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return $null }
    return (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Get-Plan {
    $r = Invoke-Dbictl @('image', 'plan')
    if (-not $r.Json -or $r.Json.kind -ne 'dbi.image-plan') { throw (L "호스트 점검(image plan)을 읽지 못했습니다: $($r.Text.Trim().Substring(0, [Math]::Min(300, $r.Text.Trim().Length)))" "Could not read the host check (image plan): $($r.Text.Trim().Substring(0, [Math]::Min(300, $r.Text.Trim().Length)))") }
    return $r.Json
}
# Whether the contract the plan applies lets this package run. A v4 scope (D-20261103-01) approves the build for
# any version of the package; a v3 scope pins exactly this agent payload and these automation inputs.
function Test-ScopeFits($plan) {
    $scope = $plan.contract.execution_scope
    if (-not ($plan.contract.applies -and $scope)) { return $false }
    if ($scope.version -eq 4) { return [bool]($scope.viewer_listener -eq $true) }
    return [bool]($scope.version -eq 3 -and
        $scope.automation_inputs_sha256 -eq $plan.automation_scope_viewer_sha256 -and $scope.payload_sha256 -eq $plan.payload_sha256)
}
$hardBlockers = 'administrator_required', 'required_feature_unavailable', 'servicing_reboot_pending', 'inspection_incomplete', 'hcs_query_failed', 'execution_identity_mismatch'
# What qualify fixes by observing this PC again (a new Windows build, a changed configuration).
$profileCodes = 'profile_stale', 'unsupported_host_profile', 'environment_drift', 'file_identity_mismatch', 'ambiguous_profile'
# Whether Windows servicing is installing something right now. Its worker (TiWorker, the Windows Modules
# Installer Worker) can raise CBS RebootPending for a few minutes, right after a boot or during an install, and
# clear it again by itself (lab I-112, I-126). Read-only: a process-name query.
function Test-ServicingActive {
    return [bool](@(Get-Process -Name 'TiWorker' -ErrorAction SilentlyContinue).Count)
}
# Why start cannot run on this PC, in the words a user acts on.
function Get-PlanAdvice($plan) {
    $codes = @($plan.blockers | ForEach-Object { $_.code })
    # Updates while workspaces run (P5-05): running VMs are left alone and end with the restart; nothing new is
    # started or prepared while Windows servicing waits for that restart, because the image inputs are changing.
    if ($codes -contains 'servicing_reboot_pending') {
        # While servicing still works the flag may be its own passing state: try again shortly before restarting.
        if (Test-ServicingActive) {
            return (L 'Windows가 지금 업데이트(또는 기능)를 설치하는 중이라 재부팅 대기 표시가 켜져 있습니다. 설치가 끝나면 저절로 풀리기도 하니 몇 분 뒤 다시 start 하세요. 그 뒤에도 같은 안내가 나오면 PC를 다시 시작한 뒤 start 하세요. 켜 둔 VM은 그대로 쓸 수 있습니다.' 'Windows is installing an update (or a feature) right now, so its restart-pending flag is on. It often clears by itself when the install ends: run again in a few minutes. If this message comes back, restart the PC and run again. VMs already running keep working.')
        }
        return (L 'Windows 업데이트(또는 기능 설치)가 재부팅을 기다리고 있습니다. 재부팅 전에는 새 VM을 켜거나 qualify 하지 않습니다. 켜 둔 VM은 재부팅 때까지 그대로 쓸 수 있고 재부팅하면 꺼집니다. PC를 다시 시작한 뒤 start 하세요.' 'A Windows update (or a feature install) is waiting for a restart. Until then no new VM starts and qualify does not run. VMs already running keep working until the restart, which stops them. Restart the PC, then run again.')
    }
    $hard = @($plan.blockers | Where-Object { $_.code -in $hardBlockers })
    if ($hard.Count) { return (L "이 PC에서 지금은 실행할 수 없습니다: " "Wintainer cannot run on this PC right now: ") + (($hard | ForEach-Object { "$($_.code)($($_.detail))" }) -join '; ') }
    if ($codes -contains 'profile_stale') { return (L 'Windows가 업데이트돼 이 빌드는 아직 검증되지 않았습니다. start -Trial 이 먼저 자동으로 다시 검증합니다(qualify -Trial 로 따로 해도 됩니다. 새 레이어가 생기고, 옛 레이어는 cleanup -Execute 로 지웁니다).' 'Windows was updated and this build is not checked yet. run (start -Trial) checks it again first by itself (qualify -Trial does it on its own too). A new layer is made; delete the old one with cleanup -Execute.') }
    if ($codes -contains 'environment_drift' -or $codes -contains 'file_identity_mismatch') {
        return (L 'Windows 구성(업데이트·기능·언어)이 검증한 때와 달라졌습니다. start -Trial 이 먼저 자동으로 다시 검증합니다(qualify -Trial 로 따로 해도 됩니다. 새 레이어가 생기고, 옛 레이어는 cleanup -Execute 로 지웁니다).' 'The Windows setup (updates, features, languages) changed since it was checked. run (start -Trial) checks it again first by itself (qualify -Trial does it on its own too). A new layer is made; delete the old one with cleanup -Execute.')
    }
    if (-not (Test-ScopeFits $plan)) { return (L '이 PC·빌드(또는 이 묶음)는 아직 검증되지 않았습니다. start -Trial 이 먼저 자동으로 검증합니다(qualify -Trial 로 따로 해도 됩니다).' 'This PC and build (or this package) are not checked yet. run (start -Trial) checks them first by itself (qualify -Trial does it on its own too).') }
    # A trial build (D-20261028-01) asked without the consent: the plan says the same start runs with it. The front
    # end gives the install consent (D-20261105-05), so this is a withdrawn consent or the core called directly.
    if (-not $Trial -and -not $plan.can_execute -and $plan.trial.eligible) {
        return (L "이 Windows 빌드에서 Wintainer는 아직 시험 단계라 동의가 필요한데, 동의 없이 실행됐습니다(wintainer config trial off 상태이거나 실행기를 직접 불렀습니다). 'wintainer config trial on' 으로 다시 켜거나 --trial 을 붙이세요(예전 쓰는 법: start -Trial)." "On this Windows build Wintainer is still a trial and needs the trial consent, but it ran without it (wintainer config trial off is set, or the launcher was called directly). Turn it back on with 'wintainer config trial on' or add --trial (old form: start -Trial).")
    }
    return (L "막힌 이유: $($codes -join ', ')" "Blocked by: $($codes -join ', ')")
}
# The undocumented Windows parts Wintainer relies on that the observation profile does not pin
# (knowledge/platform-dependencies.md): the CmService client, the viewer client, the OOBE monitor DLL the
# guest checks (the layer carries the host's copy, I-88) and the Store-serviced Windows Sandbox app, whose
# process names tell Wintainer that the user's own Sandbox runs. qualify records them; start says when they
# changed. Read-only.
function Get-PlatformSnapshot {
    $sys = Join-Path $env:windir 'System32'
    $files = [ordered]@{}
    foreach ($n in 'cmclient.dll', 'WindowsSandboxClient.exe', 'oobe\UserOOBE.dll') {
        $p = Join-Path $sys $n
        # One unreadable file never fails qualify (it runs after the previous record was set aside).
        $files[$n] = if (Test-Path -LiteralPath $p) {
            [ordered]@{ version = $(try { (Get-Item -LiteralPath $p).VersionInfo.FileVersion } catch { 'unreadable' })
                sha256 = $(try { Get-FileSha256 $p } catch { 'unreadable' }) }
        } else { $null }
    }
    $app = try {
        $pkg = @(Get-AppxPackage -AllUsers -Name 'MicrosoftWindows.WindowsSandbox' -ErrorAction Stop)
        if ($pkg.Count) { [string]$pkg[0].Version } else { 'absent' }
    } catch { 'unknown' }
    return [ordered]@{ files = $files; sandbox_app = $app }
}
# What changed since the recorded snapshot, one phrase per part; empty when nothing did or there is no record.
function Get-PlatformChanges($recorded) {
    if (-not $recorded -or -not $recorded.files) { return @() }
    $now = Get-PlatformSnapshot
    $changes = @()
    foreach ($n in @($now.files.Keys)) {
        $before = $recorded.files.$n
        $after = $now.files[$n]
        if ([string]$(if ($before) { $before.sha256 }) -eq [string]$(if ($after) { $after.sha256 })) { continue }
        $changes += "$n($(if ($before) { $before.version } else { (L '없음' 'none') }) -> $(if ($after) { $after.version } else { (L '없음' 'none') }))"
    }
    $was = [string]$recorded.sandbox_app
    if ($was -ne [string]$now.sandbox_app -and ('unknown' -notin @($was, [string]$now.sandbox_app))) {
        $changes += (L "Windows Sandbox 앱($was -> $($now.sandbox_app))" "Windows Sandbox app ($was -> $($now.sandbox_app))")
    }
    return $changes
}
# I-67: Windows' User OOBE Health Monitor restarts a guest about 120 s after the first sign-in when nothing
# completed it. The guest skips the completion when the monitor task was never registered (the image turns user
# OOBE off; oobe_monitor.hpp task_absent_user_oobe_off). Whether that still holds on this Windows build is seen
# here: the logged-on desktop is kept 210 s after the console attach (about 250 s after the first sign-in, which
# covers the monitor's 120 s timer and its 180 s one with the reset that follows, I-66/I-88), and the guest must
# stay the same boot (agent pid, rising uptime) with the monitor task explicitly not registered (D-20261102-03,
# native review 2026-11-02). Its 600 s timer is covered only by the task check. About 3.5 minutes.
# -Seconds: 720 on a Windows part the VM does not call analyzed (Get-DesktopHoldSeconds); that outlasts the 600 s timer.
function Test-DesktopHold([string]$wid, $first, [int]$Seconds = 210) {
    if (-not ($first -and $first.pid)) { $first = try { (Control $wid @{ cmd = 'info' } 'qualify-hold').reply } catch { $null } }
    $result = [ordered]@{ ok = $false; seconds = $Seconds; samples = 0; reason = $null
        pid = $(if ($first) { $first.pid } else { $null }); uptime_ms = @(); monitor_task = $null }
    if (-not ($first -and $first.pid)) { $result.reason = 'agent_unreachable'; return $result }
    $last = $first
    $holdStart = Get-Date
    $until = $holdStart.AddSeconds($Seconds)
    $duration = [TimeSpan]::FromSeconds($Seconds).ToString('mm\:ss')
    while ((Get-Date) -lt $until) {
        Start-Sleep -Seconds 30
        $now = try { (Control $wid @{ cmd = 'info' } 'qualify-hold').reply } catch { $null }
        $result.samples++
        if (-not ($now -and $now.pid)) { $result.reason = 'agent_unreachable'; return $result }
        $result.uptime_ms += $now.uptime_ms
        $earlier = $null -ne $now.uptime_ms -and $null -ne $last.uptime_ms -and [uint64]$now.uptime_ms -lt [uint64]$last.uptime_ms
        if ($now.pid -ne $first.pid -or $earlier) { $result.reason = 'guest_restarted'; return $result }
        $task = $now.viewer_preparation.monitor_task
        $result.monitor_task = $task
        if ($task -and ($task.file -eq $true -or $task.registry -eq $true)) { $result.reason = 'oobe_monitor_task_registered'; return $result }
        # Only an explicit "not there" counts; an unreadable answer is not a pass.
        if (-not ($task -and $task.file -is [bool] -and $task.registry -is [bool])) { $result.reason = 'oobe_monitor_task_unknown'; return $result }
        $last = $now
        # Report only the observation interval, never an ETA for the requested desktop.
        $elapsed = (Get-Date) - $holdStart
        $clock = if ($elapsed.TotalSeconds -ge $Seconds) { $duration } else { $elapsed.ToString('mm\:ss') }
        Say (L "검증용 VM의 바탕화면 확인 중 · $clock / $duration" "Checking the temporary VM's desktop · $clock / $duration")
    }
    $result.ok = $true
    return $result
}
# How long qualify holds the desktop. 210 s only where the VM says that its own check has an analyzed row for its
# build family and its oobe\UserOOBE.dll (viewer_preparation.monitor_analyzed is exactly 1). 720 s in every other
# case (D-20261129-01): the VM has no row (0: a Windows update changed the part, and the VM let the desktop come
# because no monitor task was there to complete), or its answer is missing or unreadable. Nothing has shown that
# such a DLL's monitor keeps the task name and the timers of the analyzed ones, so the hold itself outlasts the
# longest known timer instead of leaving that one to the task check: 600 s after the sign-in plus the reset that
# follows (about 25 s, I-66/I-88). The hold starts at the console attach, about 30 to 45 s after the sign-in, so
# 720 s ends about 750 s after it.
function Get-DesktopHoldSeconds($viewerPreparation) {
    if ($viewerPreparation -and "$($viewerPreparation.monitor_analyzed)" -eq '1') { return 210 }
    return 720
}
# What the local qualification found for the logged-on desktop on this build: $true (passed, hold included),
# $false (failed), or $null (not tested: skipped, an older record, or no local record). A shipped contract
# covers the exact build it was observed on, so without a local record the desktop is tried as before.
function Get-QualifiedDesktop {
    $q = try { Get-Content -LiteralPath (Join-Path $localQualifications "$(Get-OsId).json") -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
    if (-not $q) { return [pscustomobject]@{ Local = $false; Passed = $false; Ok = $null; DllMatched = $false } }
    $ok = if ($q.steps.desktop.ok -eq $true -and $q.steps.desktop.hold.ok -eq $true) { $true }
        elseif ($q.steps.desktop.ok -eq $false) { $false } else { $null }
    $skipped = [string]$q.steps.desktop.reason
    # The hold that passed was seen with one UserOOBE.dll (the record's platform snapshot). The VM's own check knows
    # more than one DLL per build family since I-189, so a PC that goes from one known DLL to another is no longer
    # stopped there: the desktop then counts as not checked, and a start that wants it qualifies again (the hold with
    # the DLL of now). A record without the snapshot, or a DLL that cannot be read, changes nothing.
    # DllMatched: the record names the DLL its hold passed with, and it is the file of now. Only then does a start
    # give the VM its word for a part without an analyzed row (Start-Desktop -AcceptUnverifiedPart, D-20261129-01):
    # a record without the snapshot, or a DLL that cannot be read, opens the desktop as before but gives no word.
    $dllMatched = $false
    if ($ok -eq $true) {
        $was = [string]$q.platform.files.'oobe\UserOOBE.dll'.sha256
        if ($was -and $was -ne 'unreadable') {
            $now = try { [string](Get-FileSha256 (Join-Path $env:windir 'System32\oobe\UserOOBE.dll')) } catch { '' }
            if ($now -and $now -ne $was) { $ok = $null; $skipped = 'windows_part_changed' }
            elseif ($now -and $now -eq $was) {
                # The word rests on what the record itself shows (native review 2026-11-29, 4th round):
                #  - the VM of that check hashed the same DLL as this PC's file (viewer_preparation.monitor_dll): the
                #    hold was seen with the DLL the VM runs, not only with the host's file;
                #  - a VM that said "no analyzed row" (monitor_analyzed 0) was held the long time (720 s or more).
                # A record whose VM called the part analyzed (1, or a record from before that answer existed: such a
                # VM refused every DLL without a row) passed the hold that DLL needs, 210 s. A later package without
                # that row - an older Wintainer put back - then gets the word for a DLL some Wintainer did analyze.
                $vp = $q.steps.desktop.viewer_preparation
                $guestDll = [string]$vp.monitor_dll
                $unanalyzedThen = [bool]("$($vp.monitor_analyzed)" -eq '0')
                $longHold = try { [int]$q.steps.desktop.hold.seconds -ge 720 } catch { $false }
                $dllMatched = [bool]($guestDll -and $guestDll -ieq $was -and (-not $unanalyzedThen -or $longHold))
            }
        }
    }
    # A desktop that failed with another agent payload than the one of now counts as not checked too: what the VM
    # checks before the logon (which Windows parts it knows) comes with the package, and the refusal hint says "a
    # newer Wintainer checks it again". Before, the failure stayed for good: on the user PC the replaced package kept
    # the app-window view until qualify was run by hand (2026-11-20, I-198). The record names the payload it tested;
    # the payload of now is the one of the image plan Get-QualifyNeed read. Without either, nothing changes. A change
    # on the host side alone (dbictl, this launcher) leaves the payload as it was and is not seen here.
    if ($ok -eq $false) {
        $tested = [string]$q.payload_sha256
        if ($tested -and $script:payloadNow -and $tested -ne $script:payloadNow) { $ok = $null; $skipped = 'wintainer_updated' }
    }
    return [pscustomobject]@{ Local = $true; Passed = [bool]($q.result -eq 'passed'); Ok = $ok; DllMatched = [bool]($ok -eq $true -and $dllMatched); Reason = [string]$q.steps.desktop.error; Skipped = $skipped
                              Hint = (Get-DesktopRefusalHint $q.steps.desktop) }
}
# Why a desktop that qualify saw fail will not come by itself, in a person's words; '' when the record does not say.
# Windows error 1306 from the VM's own check means a Windows part the desktop depends on (oobe\UserOOBE.dll, or the
# build family) is not one this Wintainer version has checked - a Windows update changed it (user PC 2026-11-12 to
# 11-17: five days of app-window VMs with nothing saying why, I-189). A newer Wintainer is the way out, not a retry.
# Since D-20261129-01 the VM refuses such a part only where its OOBE monitor task is registered; without the task
# the desktop comes and qualify holds it longer (Get-DesktopHoldSeconds).
function Get-DesktopRefusalHint($desktop) {
    if (-not $desktop -or $desktop.ok -ne $false) { return '' }
    if ([string]$desktop.logon.error -ne 'viewer_initialization_failed' -or "$($desktop.logon.win32)" -ne '1306') { return '' }
    # Which of the VM's checks said no (viewer_preparation.monitor_step): the build family, or the DLL. A refusal at
    # publish_pin (the DLL is known, but its completion was never observed on this build) is not a changed part.
    $step = [string]$desktop.viewer_preparation.monitor_step
    if ($step -eq 'build_pin') {
        return (L ' 이 Windows 빌드 계열은 이 Wintainer 판이 바탕화면 동작을 확인한 것이 아니어서, VM이 스스로 바탕화면 로그온을 거부합니다(안전 확인, 오류 1306). 다시 시도해도 같습니다: Wintainer를 새 판으로 바꾸면 다시 검증합니다.' ' This Windows build family is not one this Wintainer version has checked the desktop on, so the VM itself refuses the desktop logon (a safety check, error 1306). Trying again gives the same: a newer Wintainer checks it again.')
    }
    if ($step -eq 'dll_hash') {
        return (L ' Windows 업데이트로 바탕화면이 기대는 Windows 구성요소(oobe\UserOOBE.dll)가 이 Wintainer 판이 확인한 것과 달라져, VM이 스스로 바탕화면 로그온을 거부합니다(안전 확인, 오류 1306). 다시 시도해도 같습니다: Wintainer를 새 판으로 바꾸면 다시 검증합니다.' ' A Windows update changed a Windows part the desktop depends on (oobe\UserOOBE.dll) from what this Wintainer version has checked, so the VM itself refuses the desktop logon (a safety check, error 1306). Trying again gives the same: a newer Wintainer checks it again.')
    }
    return ''
}
# Whether start has to qualify first (D-20261103-01): no usable observation for this PC (a new Windows build, a
# changed configuration), no contract that lets this package run here, or a local contract whose self-test has
# not passed. Hard blockers (reboot pending, not elevated, ...) are not something qualify fixes; start reports
# them as before. Returns the reason, or $null.
# -Plan: an image plan the caller just read (prepare), so the host is not inspected twice in a row.
function Get-QualifyNeed([bool]$WantDesktop, $Plan = $null) {
    if (-not $Plan) { $Plan = Get-Plan }
    # The agent payload of this package, for Get-QualifiedDesktop (here and later in this run).
    $script:payloadNow = [string]$Plan.payload_sha256
    if (@($plan.blockers | Where-Object { $_.code -in $hardBlockers }).Count) { return $null }
    $codes = @($plan.blockers | Where-Object { $_.code -in $profileCodes } | ForEach-Object { $_.code })
    if ($codes.Count) { return ($codes -join ',') }
    if (-not (Test-ScopeFits $plan)) { return 'no_contract_for_this_package' }
    $osId = Get-OsId
    $contract = Join-Path $localContracts "$osId.json"
    if (Test-Path -LiteralPath $contract) {
        $q = try { Get-Content -LiteralPath (Join-Path $localQualifications "$osId.json") -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
        if (-not $q -or $q.result -ne 'passed' -or $q.contract_sha256 -ne (Get-FileSha256 $contract) -or
            $q.profile_sha256 -ne (Get-FileSha256 (Join-Path $localProfiles "$osId.json"))) { return 'self_test_not_passed' }
    }
    # A start that wants the logged-on desktop where this PC's passed qualification never tested it (skipped, or an
    # older record without the hold): qualify again, now with it - also under a shipped record. Not when the
    # desktop cannot be tested now (the user's Sandbox runs, another workspace holds it): start then just uses the
    # app-window view. A desktop that failed is not retried each start (one that failed with another agent payload
    # counts as not tested: Get-QualifiedDesktop), and neither is a failed qualification under a shipped record
    # (that record lets start run, as before).
    $qd = Get-QualifiedDesktop
    if ($WantDesktop -and $qd.Local -and $qd.Passed -and $null -eq $qd.Ok -and (Test-DesktopTestable)) { return 'desktop_not_verified' }
    return $null
}
# Whether a desktop test could run now: no user Sandbox process and no other workspace holding the desktop.
function Test-DesktopTestable {
    $sp = Get-SandboxPresence
    if ($sp.Running -or $sp.Hcs -ne 'ok') { return $false }
    $list = Invoke-Dbictl @('workspace', 'list', '--root', $Root)
    if ($list.Json -and $list.Json.ok -and @($list.Json.result.workspaces | Where-Object { $_.state -notin 'Stopped', 'Failed', 'NeedsReconcile' -and $_.viewer_session }).Count) { return $false }
    return $true
}
# A local trial record runs only after it passed its self-test; the qualification names the record's hash.
function Assert-Qualified {
    $osId = Get-OsId
    $contract = Join-Path $localContracts "$osId.json"
    if (-not (Test-Path -LiteralPath $contract)) { return }
    $q = try { Get-Content -LiteralPath (Join-Path $localQualifications "$osId.json") -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
    $profileNow = Get-FileSha256 (Join-Path $localProfiles "$osId.json")
    if (-not $q -or $q.result -ne 'passed' -or $q.contract_sha256 -ne (Get-FileSha256 $contract) -or $q.profile_sha256 -ne $profileNow) {
        throw (L "이 PC($osId)의 로컬 계약이 자체 시험을 통과한 기록이 없습니다(또는 계약이 바뀌었습니다). 먼저 qualify -Trial 을 실행하세요." "This PC's local contract ($osId) has no passed self-test (or the contract changed). Run qualify -Trial first.")
    }
    # Only a notice: the build checks above stop a start when Windows itself was updated. What changes without a
    # build change (the Store app, a repaired file) may still break the window or the desktop.
    $changed = @(try { Get-PlatformChanges $q.platform } catch { @() })
    if ($changed.Count) {
        Say ((L "qualify 뒤 Wintainer가 기대는 Windows 구성요소가 바뀌었습니다: {0}. 창이나 진짜 바탕화면이 안 되면 qualify -Trial 로 다시 검증하세요." "Windows parts Wintainer relies on changed after qualify: {0}. If the window or the logged-on desktop does not work, check again with qualify -Trial.") -f ($changed -join ', '))
    }
}
# Starts a workspace and waits until it runs and its agent answers.
# One start request and its wait until Running, a final state or the launcher's own limit.
function Request-Workspace {
    $arguments = @('workspace', 'start', '--root', $Root, '--memory-mb', "$MemoryMb", '--viewer', '--confirm-start')
    if ($Trial) { $arguments += '--trial-unverified-build' }
    if ($AllowExtraImage) { $arguments += '--allow-extra-image' }
    # A kept VM (the start command set these): a new one of that name, or the one of that name again.
    if ($script:keepAs) { $arguments += @('--keep-as', $script:keepAs) }
    if ($script:resumeKept) { $arguments += @('--resume', $script:resumeKept) }
    if ($Name) {
        $label = ($Name -replace '[\x00-\x1f]', ' ' -replace '"', "'").Trim()
        if ($label.Length -gt 64) { $label = $label.Substring(0, 64) }
        if ($label) { $arguments += @('--label', $label) }
    }
    if ($Network -eq 'proxy') {
        # The five-service table of proxy mode was observed on the lab build 26300.9711 only (I-131).
        if (-not $Trial) { throw (L '-Network proxy 는 아직 시험 기능입니다(실험실 26300.9711에서만 확인). -Trial 을 함께 주세요.' '--network proxy is still a trial feature (checked only on the lab build 26300.9711). Give --trial (-Trial) with it.') }
        $allowText = (Get-AllowList) -join ','
        $arguments += @('--network', 'proxy', '--allow', $allowText, '--confirm-network')
    }
    if ($KernelDebug) {
        if (-not $Trial) { throw (L '-KernelDebug 는 아직 시험 기능입니다(실험실에서만 확인). -Trial 을 함께 주세요.' '--kd (-KernelDebug) is still a trial feature (checked only in the lab). Give --trial (-Trial) with it.') }
        # The consent: CmService turns two host-wide timeouts to infinite while this VM exists (I-148).
        $arguments += @('--kernel-debug', '--confirm-kernel-debug')
    }
    $r = Invoke-Dbictl $arguments
    # One kernel debug VM per work folder; a debug VM a restart ended counts until it is cleaned up (the broker's
    # kernel_debug_busy says "stop it first", which cannot be done to a VM that is gone).
    if ($r.Json -and [string]$r.Json.error.code -eq 'kernel_debug_busy') {
        throw (L "커널 디버거로 켠 VM이 이미 있거나, 재시작으로 끝난 커널 디버거 VM의 정리가 남아 있습니다. 켜진 VM은 먼저 끄고($frontEnd ps), 끝난 VM은 '$frontEnd cleanup -Execute' 로 정리한 뒤 다시 실행하세요." "A kernel debug VM already runs, or one that a restart ended is not cleaned up yet. Stop the running one first ($frontEnd ps), clean up the ended one with '$frontEnd cleanup -Execute', then run again.")
    }
    # More memory than this PC has: start says so before it gets here (Get-MemoryRequestProblem); this is dbictl's own
    # refusal, for the case where the two counts differ by a megabyte or this launcher could not read the PC's memory.
    if ($r.Json -and [string]$r.Json.error.code -eq 'memory_exceeds_host') {
        throw (L "요청한 메모리($MemoryMb MB)가 이 PC의 메모리보다 큽니다. 더 작게 주세요(-m)." "The memory asked for ($MemoryMb MB) is more than this PC's memory. Ask for less (-m).")
    }
    if ($r.Json -and [string]$r.Json.error.code -like 'kept_*') {
        $keptName = if ($script:keepAs) { $script:keepAs } else { $script:resumeKept }
        throw $(switch ([string]$r.Json.error.code) {
            'kept_exists' { (L "'$keptName' 이름의 보관 VM이 이미 있습니다. 다시 켜려면 '$frontEnd start $keptName', 지우려면 '$frontEnd rm $keptName'." "A kept VM named '$keptName' already exists. Start it with '$frontEnd start $keptName', or delete it with '$frontEnd rm $keptName'.") }
            'kept_not_found' { (L "'$keptName' 이름의 보관 VM이 없습니다($frontEnd ps -a 로 확인하세요)." "There is no kept VM named '$keptName' (see $frontEnd ps -a).") }
            'kept_in_use' { (L "보관 VM '$keptName' 은(는) 이미 켜져 있습니다." "The kept VM '$keptName' already runs.") }
            'kept_needs_reconcile' { (L "보관 VM '$keptName' 은(는) 켜진 채 끊겼고 아직 정리되지 않았습니다. 그 VM이 아직 꺼지는 중일 수 있으니 잠시 뒤 다시 해 보세요. 계속되면 '$frontEnd cleanup' 으로 확인하세요(디스크는 그대로입니다)." "The kept VM '$keptName' was cut off while it ran and is not settled yet. Its VM may still be ending: try again in a minute. If this stays, see '$frontEnd cleanup' (its disk is untouched).") }
            'kept_lost' { (L "보관 VM '$keptName' 의 디스크가 Windows에 없습니다. '$frontEnd rm $keptName' 으로 기록을 지우세요." "Windows no longer has the disk of the kept VM '$keptName'. Delete its record with '$frontEnd rm $keptName'.") }
            'kept_limit' { (L "보관 VM이 너무 많습니다(64개). 안 쓰는 것을 '$frontEnd rm <이름>' 으로 지우세요." "Too many kept VMs (64). Delete one you do not use with '$frontEnd rm <NAME>'.") }
            default { (L "start 실패: $([string]$r.Json.error.message)" "start failed: $([string]$r.Json.error.message)") }
        })
    }
    if (-not $r.Json -or -not $r.Json.ok) { throw (L "start 실패: $($r.Text.Trim())" "start failed: $($r.Text.Trim())") }
    $wid = $r.Json.result.id
    # start holds the prepare lock until its workspace is registered (host-safety review 2026-11-13 F4): from here a
    # prepare's or stop's automatic delete sees it as active and leaves the layers alone.
    if ($script:startLock) { $script:startLock.Dispose(); $script:startLock = $null }
    [IO.File]::WriteAllText($idFile, $wid, (New-Object Text.UTF8Encoding($false)))
    Say ((L "작업 환경 ID {0}{1}" "VM ID {0}{1}") -f $wid, $(if ($Name) { (L " (이름 '$($Name.Trim())')" " (name '$($Name.Trim())')") } else { '' }))
    if ($KernelDebug) {
        # The debugger has to be there before the VM's kernel starts (lab 2026-11-17, I-190: a kd attached then connects
        # at boot and breaks in for as long as it stays; one attached after the boot, or again after it was closed,
        # never connects and only catches a crash - which is where the old message, shown after Running, led). So the
        # command comes now, and where a person sits at this console the kd window is opened for them. kd waits for
        # the pipe by itself (reconnect), so it may be there before the pipe is.
        $kdPipe = "\\.\pipe\dbi-kd-$wid"
        $kdArguments = "-k com:pipe,port=$kdPipe,resets=0,reconnect"
        Close-KernelDebugger
        $script:kdWindow = Open-KernelDebugger $kdArguments
        if ($script:kdWindow) { Say (L "커널 디버거(kd) 창을 열었습니다. 그 창을 닫지 말고 두세요: 끼어들기는 그 창에서 Ctrl+Break 입니다." "The kernel debugger (kd) window is open. Keep it open: break in with Ctrl+Break in that window.") }
        else { Say (L "커널 디버거: 지금 바로 관리자 창에서 실행해 두세요 → kd $kdArguments" "Kernel debugger: run this in an administrator window right now -> kd $kdArguments") }
        Say (L '  VM이 부팅하기 전에 붙은 kd만 연결됩니다. 부팅 뒤에 붙이거나 닫았다가 다시 붙인 kd는 연결되지 않고 VM의 크래시만 잡습니다. kd에서 VM을 멈춘 채 두면 exec 와 stop 이 몇 분씩 걸리니, 끝내기 전에 g 로 이어 주세요.' '  Only a kd attached before the VM boots connects. One attached after the boot, or again after it was closed, does not connect and only catches a crash of the VM. While kd holds the VM stopped, exec and stop take minutes: resume with g before you finish.')
    }
    $started = Get-Date
    $last = ''
    do {
        Start-Sleep -Seconds 10
        $s = Get-State $wid
        $state = if ($s) { $s.state } else { (L '(조회 실패)' '(no answer)') }
        # Preparing may be a wait for another work folder's image preparation (dbictl image_gate: one at a time per PC).
        $phase = if ($state -eq 'Preparing' -and $s -and [string]$s.image_gate -eq 'waiting') { (L ' (다른 작업 폴더의 이미지 준비가 끝나기를 기다리는 중, 최대 20분)' ' (waiting for another work folder''s image preparation, up to 20 minutes)') }
                 elseif ($state -eq 'Preparing') { (L ' (이미지 준비)' ' (preparing the image)') } elseif ($state -eq 'Starting') { (L ' (VM 켜는 중)' ' (starting the VM)') } else { '' }
        $line = (L "상태 $state$phase · 경과 {0:N0}초" "State $state$phase - {0:N0} s") -f ((Get-Date) - $started).TotalSeconds
        if ("$state$phase" -ne $last) { Say $line; $last = "$state$phase" } else { Write-Host -NoNewline '.' }
    } while ($state -notin 'Running', 'Stopped', 'Failed', 'NeedsReconcile' -and ((Get-Date) - $started).TotalMinutes -lt $TimeoutMinutes)
    Write-Host ''
    return [pscustomobject]@{ Id = $wid; State = $state; Record = $s }
}
function Get-ErrorCode($record) {
    if ($record.result.error.code) { return [string]$record.result.error.code }
    if ($record.error.code) { return [string]$record.error.code }
    return ''
}
# What to tell a person when a start ended without Running.
function Get-StartAdvice($w, [string]$code) {
    $message = [string]$w.Record.result.error.message
    $cleanupCommand = "$frontEnd cleanup -Execute$(if ($Trial) { ' -Trial' })"
    $keptName = if ($w.Record.kept -and $w.Record.kept.name) { [string]$w.Record.kept.name } else { '' }
    switch ($code) {
        # A kept VM starts only on the image it was made on, on the Windows build that image was prepared for
        # (workspace_native.cpp open_kept_image). Its disk is untouched by these refusals.
        'kept_image_other_build' { return (L "보관 VM '$keptName' 은(는) 다른 Windows 빌드에서 만든 것이라 지금 빌드($(Get-OsId))에서는 켤 수 없습니다(Windows 업데이트 뒤). 디스크는 그대로지만 다시 쓸 방법이 없으니 '$frontEnd rm $keptName' 으로 지우고 새로 만드세요." "The kept VM '$keptName' was made on another Windows build and cannot start on this one ($(Get-OsId)), as after a Windows update. Its disk is untouched, but there is no way to use it again: delete it with '$frontEnd rm $keptName' and make a new one.") }
        'kept_image_missing' { return (L "보관 VM '$keptName' 을 만든 이미지가 이 작업 폴더에 없습니다. 켤 수 없습니다(디스크는 그대로). '$frontEnd rm $keptName' 으로 지우고 새로 만드세요." "The image the kept VM '$keptName' was made on is not in this work folder, so it cannot start (its disk is untouched). Delete it with '$frontEnd rm $keptName' and make a new one.") }
        'kept_image_changed' { return (L "보관 VM '$keptName' 을 만든 이미지가 그때와 다릅니다(레이어가 바뀜). 켜지 않았습니다(디스크는 그대로). '$frontEnd rm $keptName' 으로 지우고 새로 만드세요." "The image the kept VM '$keptName' was made on is not what it was (its layer changed). It was not started (its disk is untouched). Delete it with '$frontEnd rm $keptName' and make a new one.") }
        'kept_storage_missing' { return (L "보관 VM '$keptName' 의 디스크가 Windows에 없습니다(Windows 업데이트나 재시작이 지웠을 수 있습니다). '$frontEnd rm $keptName' 으로 기록을 지우세요." "Windows no longer has the disk of the kept VM '$keptName' (a Windows update or a restart may have removed it). Delete its record with '$frontEnd rm $keptName'.") }
        'kept_storage_unusable' { return (L "보관 VM '$keptName' 의 디스크가 기록과 맞지 않아 켜지 않았습니다(디스크는 그대로). 자세히: '$frontEnd status $($w.Id)'" "The disk of the kept VM '$keptName' does not match its record, so it was not started (the disk is untouched). Details: '$frontEnd status $($w.Id)'") }
        'kept_record_incomplete' { return (L "보관 VM '$keptName' 의 기록이 온전하지 않아 켜지 않았습니다. 자세히: '$frontEnd status $($w.Id)'" "The record of the kept VM '$keptName' is incomplete, so it was not started. Details: '$frontEnd status $($w.Id)'") }
        'host_contract_unverified' { return (Get-PlanAdvice (Get-Plan)) }
        'image_needs_reconcile' {
            # A preparation that ended in a failure left its layer (2026-11-15): which step, and both ways out.
            $failedBuild = Get-FailedBuild
            if ($failedBuild) { return (Get-FailedBuildAdvice $w $failedBuild) }
            return (L "이미지 준비가 중간에 끊긴 흔적(서비스 자원)이 남아 있습니다. '$cleanupCommand'로 끊긴 이미지를 지운 뒤 다시 start 하세요." "An interrupted image preparation left service resources behind. Delete the interrupted image with '$cleanupCommand', then run again.")
        }
        'image_preparation_failed' { return (Get-FailedBuildAdvice $w) }
        'image_limit_reached' { return (Get-ImageLimitAdvice (Get-PcLayers)) }
        'layer_census_unavailable' {
            $why = if ($message -match '\(([a-z_]+)\)') { " ($($Matches[1]))" } else { '' }
            return (L "이 PC의 컨테이너 레이어를 세지 못해 새 이미지를 준비하지 않았습니다$why. 잠시 뒤 다시 run 하세요. 계속되면 'wintainer images' 로 상태를 확인하고, 그래도 준비하려면 --allow-extra-image 를 붙이세요." "This PC's container layers could not be counted$why, so no new image was prepared. Run again in a moment. If it keeps happening, see the state with 'wintainer images'; to prepare the image anyway, add --allow-extra-image.")
        }
        'preparation_timeout' {
            # The wait for another work folder's image preparation used up this start's time (dbictl image_gate).
            if ([string]$w.Record.image_gate -eq 'waiting') { return (L "다른 작업 폴더의 이미지 준비가 이 start 의 제한 시간 안에 끝나지 않아 기다리다 멈췄습니다. 그 준비가 끝난 뒤 다시 run 하세요(오래 멈춰 있다면 PC를 다시 시작한 뒤)." "Another work folder's image preparation did not end within this start's time limit, so the wait stopped. Run again once that preparation has ended (after a restart of the PC if it hangs).") }
            return (L "이미지 준비가 제한 시간(1시간)을 넘겼습니다. PC가 한가할 때 다시 start 하세요." "The image preparation went over its time limit (1 hour). Run again when the PC is less busy.")
        }
        'image_build_may_be_running' { return (L "이전 이미지 준비가 중간에 끊겼고, Windows가 아직 그 작업을 하고 있을 수 있습니다. PC를 다시 시작한 뒤 start 하세요." "An earlier image preparation was interrupted, and Windows may still be working on it. Restart the PC, then run again.") }
        'startup_timeout' { return (L "두 번 시도했지만 VM이 10분 안에 켜지지 않았습니다. 다른 작업을 줄이거나 메모리(-m, 예전 쓰는 법 -MemoryMb)를 낮춰 다시 start 하세요." "Tried twice, but the VM did not start within 10 minutes. Close other work or give less memory (-m, old form -MemoryMb), then run again.") }
    }
    if ($w.State -eq 'NeedsReconcile') {
        return (L "작업 환경 $($w.Id) 의 정리가 확인되지 않았습니다($code). 다른 작업 환경이 없을 때 '$frontEnd stop $($w.Id)' 뒤 다시 실행하면 남은 것을 다시 확인해 정리합니다." "The cleanup of VM $($w.Id) is not confirmed ($code). When no other VM runs, '$frontEnd stop $($w.Id)' and then a new run check what is left and clean it up.")
    }
    return (L "작업 환경이 $($w.State) 상태로 끝났습니다(오류 $code$(if ($message) { ": $message" })). 자세히: '$frontEnd status $($w.Id)'" "The VM ended in state $($w.State) (error $code$(if ($message) { ": $message" })). Details: '$frontEnd status $($w.Id)'")
}
# What a start's memory (-m, old form -MemoryMb) may be (2026-11-26): dbictl takes 512 MB to 128 GB and refuses more
# than this PC has, so both are said here first, in words, before any check or image work. Before, the front end took
# 1g..128g while dbictl stopped at 8 GB, and `run -m 16g` ended in a bare "out of range". More than what is free right
# now is only a note. A PC whose memory could not be read (0) is not refused on that ground (dbictl looks again).
# Returns { Refuse; Note } ('' = nothing to say).
function Get-MemoryRequestProblem([int64]$Mb, [int64]$TotalMb, [int64]$FreeMb) {
    # The two sizes of a message, in GB with one decimal; in MB when that would show the same number for both
    # (lab 2026-11-29: "the memory asked for (4 GB) is more than what is free now (4 GB)").
    $sizes = { param($a, $b) $x = '{0:0.#} GB' -f ($a / 1024); $y = '{0:0.#} GB' -f ($b / 1024); if ($x -eq $y) { "$a MB", "$b MB" } else { $x, $y } }
    $r = [pscustomobject]@{ Refuse = ''; Note = '' }
    if ($Mb -lt 512 -or $Mb -gt 131072) {
        $r.Refuse = (L "메모리는 512 MB에서 128 GB 사이로 주세요: $Mb MB" "Give the memory between 512 MB and 128 GB: $Mb MB")
    } elseif ($TotalMb -gt 0 -and $Mb -gt $TotalMb) {
        $s = & $sizes $Mb $TotalMb
        $r.Refuse = (L "요청한 메모리($($s[0]))가 이 PC의 메모리($($s[1]))보다 큽니다. 더 작게 주세요(-m)." "The memory asked for ($($s[0])) is more than this PC's memory ($($s[1])). Ask for less (-m).")
    } elseif ($FreeMb -gt 0 -and $Mb -gt $FreeMb) {
        $s = & $sizes $Mb $FreeMb
        $r.Note = (L "참고: 요청한 메모리($($s[0]))가 지금 남은 메모리($($s[1]))보다 큽니다. VM이 그만큼 쓰면 이 PC가 느려질 수 있습니다." "Note: the memory asked for ($($s[0])) is more than what is free now ($($s[1])). If the VM uses that much, this PC can get slow.")
    }
    return $r
}
# Whether this start prepares a layer (neither image key this package computes is ready here), and how many
# other ready images the folder already has. A contract no longer pins the layer inputs (scope v4), so a
# package whose bootstrap differs gets a layer of its own on the same build: say so before it happens.
function Get-LayerOutlook($plan = $null) {
    try {
        if (-not $plan) { $plan = Get-Plan }
        $keys = $plan.execution_image_keys
        # Ready means prepared and not retired (a retired key is prepared again, cleanup's rule).
        foreach ($k in @($keys.current, $keys.legacy)) {
            if ($k -and (Test-Path -LiteralPath (Join-Path $Root "images\$k\ready.json")) -and -not (Test-Path -LiteralPath (Join-Path $Root "images\$k\retirement.json"))) { return $null }
        }
        if (-not $keys.current) { return $null }
        $others = @(Get-ImageKeys | Where-Object { (Test-Path -LiteralPath (Join-Path $Root "images\$_\ready.json")) -and -not (Test-Path -LiteralPath (Join-Path $Root "images\$_\retirement.json")) -and
                                                   -not (Test-ImageLayerGone $_) })
        return [pscustomobject]@{ Key = [string]$keys.current; OtherReady = $others.Count }
    } catch { return $null }
}
# -KeepStaleDisks: qualify's self-test leaves dead workspaces' disks alone (host-safety C2, 2026-11-02).
function Start-Workspace([switch]$KeepStaleDisks) {
    # One host check serves the layer outlook and, once the VM runs, the image's origin (Save-ImageOrigin).
    $plan = try { Get-Plan } catch { $null }
    # A kept VM that starts again runs on the image it was made on: no layer is prepared for it.
    $outlook = if ($script:resumeKept) { $null } else { Get-LayerOutlook $plan }
    if ($outlook) {
        # Preparing a layer uses CmService as qualify does: not beside the user's Sandbox (host-safety review 2026-11-03).
        $null = Assert-SandboxClear
        Say ((L "이 묶음·Windows 빌드용 레이어가 이 작업 폴더에 없어 새로 준비합니다(이미지 {0}…, 수 분 걸림)." "This work folder has no layer for this package and Windows build yet, so one is prepared now (image {0}..., takes minutes).") -f $outlook.Key.Substring(0, 8))
        # How many layers of this build other work folders (or other programs) already hold (2026-11-15, I-181): said
        # before one more is made, and refused at the limit dbictl enforces too (layer_census.hpp).
        $pc = Get-PcLayers
        if ($pc) {
            $otherLayers = [int]$pc.this_build.other
            if ($otherLayers -ge [int]$pc.other_image_limit -and -not $AllowExtraImage) { throw (Get-ImageLimitAdvice $pc) }
            if ($otherLayers) { Say (L "참고: 이 PC에는 이 작업 폴더 것이 아닌 이 Windows 빌드용 레이어가 이미 ${otherLayers}개 있습니다(다른 작업 폴더의 Wintainer 이미지이거나 다른 프로그램 것). 그 작업 폴더를 쓰면 레이어를 새로 만들지 않습니다(목록: 'wintainer images')." "Note: this PC already holds $otherLayers layer(s) for this Windows build that are not this work folder's (another work folder's Wintainer images, or another program's). Using that work folder makes no new layer (list: 'wintainer images').") }
        }
        if ($outlook.OtherReady) {
            Say ((L "이 작업 폴더에 준비된 다른 레이어가 {0}개 있습니다(이 묶음의 부트스트랩이나 Windows 구성이 달라서). {1}" "This work folder already has {0} other prepared layer(s) (this package's bootstrap or the Windows setup differs). {1}") -f $outlook.OtherReady,
                $(if (Test-LayerPolicy) { (L '자동 정리가 켜져 있어 VM을 모두 끈 뒤 옛 레이어를 지웁니다.' 'The automatic cleanup is on: old layers are deleted once every VM is stopped.') }
                  else { (L "끝난 뒤 옛 레이어는 cleanup -Execute 로 지웁니다(자동으로: wintainer config autoclean on)." "Afterwards, delete old layers with cleanup -Execute (automatically: wintainer config autoclean on).") }))
        }
    }
    Say (L "작업 환경을 요청합니다(root $Root). 처음이면 이미지 준비에 수 분(느린 PC는 더) 걸립니다." "Asking for a VM (root $Root). The first time, preparing the image takes minutes (more on a slow PC).")
    $started = Get-Date
    # start hands its prepare lock over (the start command) and Request-Workspace lets it go once the VM is registered;
    # a second attempt takes it again first, so no prepare or automatic delete runs between the two (review F6).
    $heldStartLock = [bool]$script:startLock
    for ($attempt = 1; ; $attempt++) {
        if ($attempt -gt 1 -and $heldStartLock -and -not $script:startLock) {
            $script:startLock = Wait-PrepareLock -Hold
            # The first attempt's failure is seen within 10 s, time enough for a prepare to take the lock and delete the
            # image (the layer policy): said, since this attempt then prepares it again (second review F8).
            if (Get-LayerOutlook $plan) {
                # Preparing a layer uses CmService: not beside the user's Sandbox, as before the first attempt.
                $null = Assert-SandboxClear
                Say (L '그 사이 이 작업 폴더의 이미지가 치워져(자동 정리) 다시 준비합니다(수 분).' 'Meanwhile this work folder''s image was deleted (automatic cleanup), so it is prepared again (takes minutes).')
            }
        }
        $w = Request-Workspace
        if ($w.State -eq 'Running') { break }
        if ($w.State -notin 'Stopped', 'Failed', 'NeedsReconcile') {
            throw (L "$TimeoutMinutes 분 안에 Running이 되지 않았습니다(상태 $($w.State)). '$frontEnd status $($w.Id)'로 확인하세요." "The VM was not Running within $TimeoutMinutes minutes (state $($w.State)). Check it with '$frontEnd status $($w.Id)'.")
        }
        $code = Get-ErrorCode $w.Record
        # A VM that did not come up, or came up without its agent payload, and was cleaned up is tried once
        # more: the image is ready by then, so the second request goes straight to the VM start.
        if ($attempt -eq 1 -and $w.State -eq 'Failed' -and $w.Record.cleanup_confirmed -and
            $code -in 'startup_timeout', 'payload_attach_failed', 'guest_stopped') {
            Say (L "VM이 제대로 켜지지 않았습니다($code). 정리가 확인돼 한 번 더 시도합니다." "The VM did not start properly ($code). Its cleanup is confirmed, so it is tried once more.")
            # A new kept VM whose VM had come up before it failed has its disk by now (the broker kept it): the second
            # attempt starts that kept VM again instead of asking for a new one of the same name.
            if ($script:keepAs) {
                $made = Find-KeptVm $script:keepAs
                if ($made -and [string]$made.state -eq 'stopped') { $script:resumeKept = $script:keepAs; $script:keepAs = $null }
            }
            continue
        }
        Close-KernelDebugger
        throw (Get-StartAdvice $w $code)
    }
    $wid = $w.Id
    $running = ((Get-Date) - $started).TotalSeconds
    Say ((L "Running · 요청부터 {0:N1}초{1}" "Running - {0:N1} s after the request{1}") -f $running, $(if ($attempt -gt 1) { (L " ($attempt 번째 시도)" " (attempt $attempt)") } else { '' }))
    if ($plan) { try { Save-ImageOrigin $plan } catch {} }
    if ($w.Record.kernel_debug.kd) {
        if ($script:kdWindow -and -not $script:kdWindow.HasExited) {
            Say ((L "커널 디버거 pipe {0}. 열어 둔 kd 창에 'Kernel Debugger connection established' 가 보이면 연결된 것입니다. 그 창을 닫으면 이 VM에는 다시 붙일 수 없습니다." "Kernel debugger pipe {0}. The kd window is connected when it shows 'Kernel Debugger connection established'. Once that window is closed, no kd can be attached to this VM again.") -f $w.Record.kernel_debug.pipe)
        } else {
            Say ((L "커널 디버거 pipe {1}. 부팅 전에 kd를 붙여 두었다면 그 kd가 연결돼 있습니다. 지금 새로 붙이는 kd({0})는 연결되지 않고 이 VM의 크래시만 잡습니다." "Kernel debugger pipe {1}. A kd that was attached before the boot is connected. A kd attached now ({0}) does not connect and only catches a crash of this VM.") -f $w.Record.kernel_debug.kd, $w.Record.kernel_debug.pipe)
        }
    }
    $reply = Wait-Agent $wid
    $agent = ((Get-Date) - $started).TotalSeconds
    # The agent's manifest hash, shortened; an agent that does not report it (an older bootstrap) never fails the start.
    $manifest = [string]$reply.boot.manifest_sha256
    $manifestShort = if ($manifest.Length -gt 12) { $manifest.Substring(0, 12) } elseif ($manifest) { $manifest } else { '?' }
    Say ((L "AI 에이전트 준비 · 요청부터 {0:N1}초 (부트스트랩 {1}, 에이전트 {2})" "AI agent ready - {0:N1} s after the request (bootstrap {1}, agent {2})") -f $agent, $reply.boot.step, $manifestShort)
    # A failure here never fails the start: the VM already runs.
    if (-not $KeepStaleDisks) { try { Resolve-StaleDisks } catch { Say (L "끝난 작업 환경의 디스크 정리 중 오류(VM은 그대로 켜져 있습니다): $($_.Exception.Message)" "Error while cleaning up the disks of ended VMs (this VM keeps running): $($_.Exception.Message)") } }
    return [pscustomobject]@{ Id = $wid; RunningSeconds = [int]$running; AgentSeconds = [int]$agent; Reply = $reply; Attempts = $attempt }
}
# Stops a workspace, waits for its confirmed cleanup, and ends the broker when nothing else runs.
# -AcceptEnded: a workspace whose VM already ended by itself (Failed) counts as stopped once its cleanup is
# confirmed - qualify's desktop hold can end that way when the guest restarts (I-67, host HCS ends the VM).
function Stop-Workspace([string]$wid, [switch]$AcceptEnded) {
    $r = Invoke-Dbictl @('workspace', 'stop', '--root', $Root, '--id', $wid, '--confirm-stop')
    Say ((L "종료 요청: {0}" "Stop request: {0}") -f $r.Text.Trim().Substring(0, [Math]::Min(160, $r.Text.Trim().Length)))
    # No broker for this root (it ended with the last VM, or with a restart): nothing can be stopped or waited for
    # (dbictl starts no broker for a stop, and each status call would wait 10 s for one).
    if ($r.Json -and [string]$r.Json.error.code -eq 'broker_unavailable') {
        $script:lastStopState = $null
        Say (L '이 작업 폴더의 브로커가 없어 끄기를 기다리지 않습니다(이 작업 폴더의 VM은 하나도 켜져 있지 않습니다).' 'No broker runs for this work folder, so the stop is not waited for (none of its VMs runs).')
        return $false
    }
    $s = $null
    for ($i = 0; $i -lt 30; $i++) {
        Start-Sleep -Seconds 2
        $s = Get-State $wid
        if ($s -and $s.cleanup_confirmed -and ($s.state -eq 'Stopped' -or ($AcceptEnded -and $s.state -eq 'Failed'))) { break }
    }
    # The state this stop saw last, for callers that record it: the broker may be shut down right below.
    $script:lastStopState = $s
    Say ((L "상태 {0} · cleanup_confirmed={1}" "State {0} - cleanup_confirmed={1}") -f $s.state, $s.cleanup_confirmed)
    $sh = Invoke-Dbictl @('workspace', 'shutdown', '--root', $Root, '--confirm-stop')
    if ($sh.Json -and $sh.Json.ok) { Say (L '브로커 종료.' 'Broker shut down.') }
    elseif ($sh.Text -match 'workspaces_active') { Say (L '다른 작업 환경이 아직 켜져 있어 브로커는 유지합니다.' 'Other VMs still run, so the broker stays.') }
    else { Say ((L "브로커 종료 실패: {0}" "Could not shut the broker down: {0}") -f $sh.Text.Trim().Substring(0, [Math]::Min(160, $sh.Text.Trim().Length))) }
    return [bool]($s -and $s.cleanup_confirmed -and ($s.state -eq 'Stopped' -or ($AcceptEnded -and $s.state -eq 'Failed')))
}

# Wintainer's footprint on this PC (P3-06): the CmService layer of each prepared image (one per
# Windows build, D-20261028-04), the product root and the launcher folder next to it; the product
# creates nothing else on the host. Layers are deleted only through the product's `image-retire`
# (dry run, then --expect-layer; lab I-89, this PC I-90), never by path.
$layerStore = Join-Path $env:ProgramData 'Microsoft\Windows\Containers\Layers'
# Workspaces a restart or a broker crash ended (their VM is gone, their disk - the CmService storage -
# may remain): the broker's dry run says which it would settle and which disk that deletes. It deletes and settles
# nothing (the broker may complete a kept VM's workspace record with the ids its kept record has).
function Get-StaleWorkspaces {
    $r = Invoke-Dbictl @('workspace', 'reconcile', '--root', $Root, '--dry-run')
    if (-not ($r.Json -and $r.Json.ok)) { return $null }
    return , @($r.Json.result.records)
}
# Disks of workspaces a restart or a crashed broker ended, after one consent (D-20261101-01; user policy
# 2026-11-02: once agreed, start deletes them without asking). The answer lives in this root's launcher
# folder (cleanup -All removes it with the root). Deleting is only the product's confirmed reconcile with
# the dry run's exact disk list; the broker checks each again (image binding, VM gone, the record's own
# client-32 disk, no Windows Sandbox client running). Layers and folders are never deleted here.
$diskPolicyPath = Join-Path $logDir 'disk-policy.json'
function Get-DiskPolicy {
    if (-not (Test-Path -LiteralPath $diskPolicyPath)) { return $null }
    $p = try { Get-Content -LiteralPath $diskPolicyPath -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
    if (-not $p -or $p.kind -ne 'wintainer.disk-policy' -or $p.auto_delete -isnot [bool]) { return $null }
    return $p
}
# trial_builds: the consent also covers Windows builds where this delete has not been observed yet (they
# still need -Trial on each start, D-20261028-01). Given only when the person was told so, or with -Trial.
function Set-DiskPolicy([string]$mode, [string]$by, [bool]$trialBuilds = $false) {
    New-Item -ItemType Directory -Force -Path $logDir | Out-Null
    $on = $mode -eq 'on'
    $p = [ordered]@{ kind = 'wintainer.disk-policy'; auto_delete = $on; trial_builds = ($on -and $trialBuilds); decided_at = (Get-Date).ToString('o'); by = $by
        decision = 'D-20261101-01'; scope = 'disks (CmService client-32 storages) of workspaces a restart or a crashed broker ended; never layers or folders' }
    [IO.File]::WriteAllText($diskPolicyPath, ($p | ConvertTo-Json), (New-Object Text.UTF8Encoding($false)))
    if ($on) { Say ((L "앞으로 start 가 재부팅·비정상 종료로 끝난 작업 환경의 디스크를 묻지 않고 지웁니다{0}(끄려면 -AutoDelete off)." "From now on, run deletes the disks of VMs a restart or a crash ended without asking{0} (to turn it off: -AutoDelete off).") -f $(if ($p.trial_builds) { (L ' — 삭제가 아직 시험 단계인 빌드에서도 -Trial 로 start 할 때' ' - also on builds where this delete is still a trial, when run with -Trial') } else { '' })) }
    elseif ($by -ne 'safety') { Say (L '끝난 작업 환경의 디스크는 자동으로 지우지 않습니다. cleanup 이 보여 주고 -Execute 로 지웁니다(켜려면 -AutoDelete on).' 'Disks of ended VMs are not deleted by themselves. cleanup shows them and deletes them with -Execute (to turn it on: -AutoDelete on).') }
}
# The layers a Windows update leaves behind (2026-11-13, user: "고쳐"): each update gets its own layer of a few GB
# (D-20261028-04), and the old one stayed until a person ran cleanup -Execute. With the layer policy on
# (config autoclean on / -AutoClean on; off by default) prepare and the stop of the last VM delete the layers of other
# Windows builds and old images of this build, with cleanup's checks, only while no VM runs and only once the image in
# use is ready. Never that image, an interrupted one, a VM's disk or a folder. The answer lives next to the disk policy
# in this root's launcher folder (cleanup -All removes it); a safety stop during such a delete turns it off.
$layerPolicyPath = Join-Path $logDir 'layer-policy.json'
# What a policy turned on now covers, written into it (2026-11-15): the layers an update leaves behind, and yielding to
# a Windows cumulative update that this work folder's images keep from installing (Invoke-UpdateYield). A policy from
# before has no list and covers the leftovers only: nobody was told about the rest when it was turned on.
$layerPolicyCovers = 'update_leftovers', 'update_yield'
function Get-LayerPolicy {
    if (-not (Test-Path -LiteralPath $layerPolicyPath)) { return $null }
    $p = try { Get-Content -LiteralPath $layerPolicyPath -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
    if (-not $p -or $p.kind -ne 'wintainer.layer-policy' -or $p.auto_clean -isnot [bool]) { return $null }
    return $p
}
function Test-LayerPolicy { $p = Get-LayerPolicy; return [bool]($p -and $p.auto_clean) }
function Test-LayerPolicyCovers([string]$what) { $p = Get-LayerPolicy; return [bool]($p -and $p.auto_clean -and (@($p.covers | ForEach-Object { [string]$_ }) -contains $what)) }
# trial_builds (host-safety review F1): the delete may also run on Windows builds where Wintainer has not observed a layer
# delete yet (every build but the lab's, image_retire.cpp) - given with the trial consent of that same command, and said.
# Since 2026-12-03 that consent can also be the typed answer to Request-LayerPolicy's question, which names the trial
# and the build ($asked: what the question said, kept with the answer).
function Set-LayerPolicy([string]$mode, [string]$by, [bool]$trialBuilds = $false, $asked = $null) {
    New-Item -ItemType Directory -Force -Path $logDir | Out-Null
    $on = $mode -eq 'on'
    $p = [ordered]@{ kind = 'wintainer.layer-policy'; auto_clean = $on; trial_builds = ($on -and $trialBuilds); decided_at = (Get-Date).ToString('o'); by = $by
        covers = @(if ($on) { $layerPolicyCovers })
        scope = 'update_leftovers: layers of other Windows builds and old images of this build with a recorded update origin (cleanup states other_build and superseded), only while no VM runs and once the image in use is ready; never that image, interrupted or failed images, VM disks or folders. update_yield: while a Windows cumulative update is staged and the update agent logged within the last week that it gave up over more than one container layer, also the image in use (deleted last) - only while no VM runs, only when that leaves at most one layer on this PC, all or nothing, twice at most per update and only after a new failed install; never interrupted or failed images, old images without a recorded origin, VM disks or folders' }
    if ($asked) { $p.asked = $asked }
    [IO.File]::WriteAllText($layerPolicyPath, ($p | ConvertTo-Json), (New-Object Text.UTF8Encoding($false)))
    if ($on) {
        Say (L '앞으로 Windows 업데이트로 남는 옛 레이어(다른 빌드용, 같은 빌드의 옛 이미지)를 켜진 VM이 없을 때 묻지 않고 지웁니다: 모아 보기 창의 준비 확인, wintainer prepare, 마지막 VM의 stop 때(끄기: wintainer config autoclean off). 묶음을 바꿔서 남은 이미지와 이 기능 전에 만든 이미지는 지우지 않습니다(cleanup -Execute 로).' 'From now on, old layers a Windows update leaves (another build''s, or an old image of this build) are deleted without asking while no VM runs: by the overview''s check, wintainer prepare and the stop of the last VM (to turn it off: wintainer config autoclean off). Images left by a package change, or made before this feature, are not deleted (use cleanup -Execute).')
        Say (L '또한 Windows 누적 업데이트가 Wintainer 이미지 때문에 설치되지 못할 때는(Windows 업데이트 오류 0x8000ffff: 컨테이너 레이어가 둘 이상이면 설치를 포기합니다) 켜진 VM이 없을 때 지금 쓰는 이미지도 지웁니다. 그 뒤 첫 run 은 이미지를 다시 준비하느라 수 분이 걸립니다. 이 작업 폴더의 이미지만 치우면 되는 경우에만, 같은 업데이트에 두 번까지만 하고, 준비가 끊기거나 실패한 이미지·출처 기록 없는 옛 이미지가 있으면 하지 않습니다(그때는 wintainer yield -Execute).' 'Also: when a Windows cumulative update cannot install because of the Wintainer images (Windows Update error 0x8000ffff: it gives up over more than one container layer), the image in use is deleted too once no VM runs. The first run after that takes minutes to prepare the image again. This happens only when deleting this work folder''s images is enough, twice at most for one update, and not while the folder holds an interrupted or failed image or an old image without a recorded origin (then use wintainer yield -Execute).')
        if ($p.trial_builds) { Say (L '레이어 삭제를 Wintainer가 아직 관측하지 않은 Windows 빌드(이 PC 포함)에서도 지웁니다(시험 단계 동의).' 'This includes Windows builds where Wintainer has not observed a layer delete yet, this PC''s among them (the trial consent).') }
        else { Say (L '레이어 삭제를 관측한 Windows 빌드에서만 지웁니다. 시험 단계 빌드에서도 지우려면 --trial 과 함께 켜세요.' 'Only on Windows builds where a layer delete was observed. To include trial builds, turn it on with --trial.') }
    }
    elseif ($by -eq 'safety') { Say (L '자동 정리 중 예상과 다른 결과가 있어 옛 레이어 자동 정리를 껐습니다. wintainer cleanup 으로 상태를 확인하세요(다시 켜기: wintainer config autoclean on).' 'Something unexpected happened during an automatic delete, so the automatic layer cleanup is now off. Check the state with wintainer cleanup (to turn it back on: wintainer config autoclean on).') }
    else { Say (L '옛 레이어는 자동으로 지우지 않습니다. wintainer cleanup 이 보여 주고 -Execute 로 지웁니다(켜기: wintainer config autoclean on).' 'Old layers are not deleted by themselves. wintainer cleanup shows them and deletes them with -Execute (to turn it on: wintainer config autoclean on).') }
}
# Asked once, after a start, while nobody has decided the layer policy (there is no layer-policy.json), 2026-12-03:
# whether Wintainer may get out of a blocked Windows cumulative update's way by itself. Until 2026-12-03 the policy was
# only ever off unless a person found `config autoclean on`, and every PC with the Windows Sandbox feature gets its
# second layer with the first image, so the update block met everyone. Only where a person can answer (not -Json, not
# the overview's start, not redirected input). The answer is the consent Set-LayerPolicy records, for builds where the
# delete is still a trial too: the question says so. No answer: nothing is recorded and the next start asks again.
function Request-LayerPolicy {
    if ($Json -or (Test-Path -LiteralPath $layerPolicyPath) -or -not (Test-CanAsk)) { return }
    Write-Host ''
    Write-Host (L 'Windows 누적 업데이트는 이 PC에 컨테이너 레이어가 둘 이상이면 설치를 포기합니다(Windows 업데이트 오류 0x8000ffff). Wintainer 이미지는 Windows Sandbox 기본 레이어 옆의 둘째 레이어입니다.' 'A Windows cumulative update gives up while this PC holds more than one container layer (Windows Update error 0x8000ffff). The Wintainer image is a second layer beside the Windows Sandbox base layer.')
    Write-Host (L "'예': 업데이트가 그렇게 막혔을 때 켜진 VM이 없으면 Wintainer가 스스로 이미지를 치웁니다(업데이트·재부팅 뒤 첫 run 이 다시 준비합니다: 몇 분). Windows 업데이트로 남은 옛 레이어도 스스로 지웁니다. 앞으로는 지울 때 다시 묻지 않습니다." "'yes': when an update is blocked that way and no VM runs, Wintainer deletes its image by itself (the first run after the update and restart prepares it again: a few minutes). It also deletes the old layers a Windows update leaves. From then on it deletes without asking again.")
    Write-Host (L "주의: 이 Windows 빌드($(Get-OsId))에서 Wintainer의 레이어 삭제는 아직 시험 단계입니다(실험실 빌드에서만 확인). '예'는 이 빌드와 앞으로의 Windows 빌드에서도 지운다는 뜻입니다." "Note: on this Windows build ($(Get-OsId)) the layer delete of Wintainer is still a trial (checked only on lab builds). 'yes' means deleting on this build and on later Windows builds too.")
    Write-Host (L "'아니오': 지우지 않습니다. 업데이트가 막히면 알려 주고, 직접 wintainer yield -Execute 로 치웁니다. 나중에 바꾸기: wintainer config autoclean on|off" "'no': nothing is deleted. A blocked update is said, and you clear the way yourself with wintainer yield -Execute. To change it later: wintainer config autoclean on|off")
    $answer = try { (Read-Host (L 'Wintainer가 스스로 Windows 업데이트에 길을 내주게 할까요? (예/아니오)' "Let Wintainer get out of a Windows update's way by itself? (yes/no)")).Trim() } catch { '' }
    # What was asked goes into the record with the answer: the build named in the question and this wording's number.
    $asked = [ordered]@{ wording = 1; build = [string](Get-OsId) }
    if ($answer -in '예', 'yes') { Set-LayerPolicy 'on' 'prompt' $true $asked }
    elseif ($answer -in '아니오', '아니요', 'no') { Set-LayerPolicy 'off' 'prompt' $false $asked }
    else { Say (L '답이 없어 정하지 않았습니다. 다음 run 때 다시 묻습니다(직접 정하기: wintainer config autoclean on|off).' 'No answer, so nothing was decided. The next run asks again (decide it yourself: wintainer config autoclean on|off).') }
}
# Someone can answer a question: not under -NonInteractive (Wintainer.exe's 새 VM) and not with redirected input.
function Test-CanAsk {
    if (-not [Environment]::UserInteractive) { return $false }
    if (@([Environment]::GetCommandLineArgs() | Where-Object { $_ -match '^-noni' }).Count) { return $false }
    try { return -not [Console]::IsInputRedirected } catch { return $false }
}
# CmService snapshots and storages, read around an automatic delete (host-safety C4). Throws when unreadable.
function Get-ServiceEntries {
    $base = 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Containers\CmService'
    foreach ($c in 'Snapshots', 'PersistedStorages') {
        foreach ($k in @(Get-ChildItem -LiteralPath "$base\$c" -ErrorAction Stop)) {
            $v = Get-ItemProperty -LiteralPath $k.PSPath -ErrorAction Stop
            [pscustomobject]@{ collection = $c; id = $k.PSChildName.ToLowerInvariant(); parent = ([string]$v.ParentId).ToLowerInvariant(); client = [string]$v.ClientId }
        }
    }
}
# kd.exe on this PC for run --kd, or '': the Windows SDK's Debugging Tools, then the WinDbg app, under the real
# Program Files folders (the known folders, not the environment's variables), and only a file Microsoft signed. The
# launcher runs elevated, so it starts nothing that a person, a variable or another program merely pointed it to
# (host-safety review 2026-11-17: no path override). WINTAINER_KD=off: never.
function Find-KernelDebugger {
    if ([string]$env:WINTAINER_KD -eq 'off') { return '' }
    $candidates = @()
    foreach ($folder in 'ProgramFilesX86', 'ProgramFiles') {
        $base = [Environment]::GetFolderPath($folder)
        if ($base) { $candidates += (Join-Path $base 'Windows Kits\10\Debuggers\x64\kd.exe') }
    }
    $programs = [Environment]::GetFolderPath('ProgramFiles')
    if ($programs) {
        $candidates += @(try { Get-ChildItem -LiteralPath (Join-Path $programs 'WindowsApps') -Directory -Filter 'Microsoft.WinDbg_*' -ErrorAction Stop | Sort-Object Name -Descending |
                               ForEach-Object { Join-Path $_.FullName 'amd64\kd.exe' } } catch { })
    }
    foreach ($path in $candidates) { if (Test-MicrosoftSigned $path) { return [string]$path } }
    return ''
}
# Whether a file is there and carries a valid Authenticode signature of Microsoft Corporation.
function Test-MicrosoftSigned([string]$path) {
    if (-not $path -or -not (Test-Path -LiteralPath $path -PathType Leaf)) { return $false }
    $signature = try { Get-AuthenticodeSignature -LiteralPath $path -ErrorAction Stop } catch { $null }
    return [bool]($signature -and "$($signature.Status)" -eq 'Valid' -and $signature.SignerCertificate -and
                  [string]$signature.SignerCertificate.Subject -match '(^|,\s*)O=Microsoft Corporation(,|$)')
}
# Opens the kd window for a person at this console (run --kd) and returns its process, or $null: not wanted
# (-NoKdWindow, WINTAINER_KD=off), nobody to see it (the overview, a script, a redirected shell), no kd.exe that
# Microsoft signed, or it did not start.
function Open-KernelDebugger([string]$arguments) {
    if ($NoKdWindow -or -not (Test-CanAsk)) { return $null }
    $exe = Find-KernelDebugger
    if (-not $exe) { return $null }
    try { return (Start-Process -FilePath $exe -ArgumentList $arguments -PassThru) } catch { return $null }
}
# The kd window this run opened is closed again when its VM did not start (or is asked for once more under a new
# ID), so no window stays behind waiting for a pipe that will never be there.
function Close-KernelDebugger {
    $window = $script:kdWindow
    $script:kdWindow = $null
    if (-not $window) { return }
    try {
        if (-not $window.HasExited) {
            $window.Kill()
            Say (L '켜지지 않은 VM을 기다리던 kd 창은 닫았습니다.' 'Closed the kd window that waited for the VM that did not start.')
        }
    } catch { }
}
# Ended VMs that were started with the kernel debugger, by id (from the record files).
function Get-StaleKernelDebug($stale) {
    foreach ($w in @($stale | Where-Object { $_ -and $_.id })) {
        $r = Get-WorkspaceRecord ([string]$w.id)
        if ($r -and $r.kernel_debug) { [string]$w.id }
    }
}
# Whether one of the two host-wide container timeouts CmService sets for a kernel debug VM is at "no limit" (I-148).
function Test-KernelDebugTimeouts {
    $a = Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Virtualization\Containers\UtilityVm' -Name BridgeServerConnectTimeout -ErrorAction SilentlyContinue
    $b = Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Services\hns\State' -Name GnsRpcCallTimeout -ErrorAction SilentlyContinue
    return [bool](($a -and (Test-NoLimitValue $a.BridgeServerConnectTimeout)) -or ($b -and (Test-NoLimitValue $b.GnsRpcCallTimeout)))
}
# Whether a registry number reads as "no limit" (0xFFFFFFFF), whichever number type it arrives as (an Int32 -1 as
# well); $false for anything else, never an error (it is read inside the start's cleanup).
function Test-NoLimitValue($value) {
    if ($null -eq $value) { return $false }
    try { return [bool]((([long]$value) -band 0xFFFFFFFFL) -eq 0xFFFFFFFFL) } catch { return $false }
}
# What to say about ended VMs that were started with the kernel debugger ($debugIds), or '': such a VM keeps two
# host-wide container timeouts at "no limit" until its debug configuration is turned off, which only the cleanup
# of its DISK does (a record whose disk is already gone is closed without it, I-148). $stale: the dry run's rows;
# $reconciled: a cleanup just ran; $timeoutsSet: what the registry says now (Test-KernelDebugTimeouts).
function Get-KernelDebugLeftNote([string[]]$debugIds, $stale, [bool]$reconciled, [bool]$timeoutsSet, [string]$launcher) {
    $debugIds = @($debugIds | Where-Object { $_ })
    if (-not $debugIds.Count) { return '' }
    $names = (@($debugIds | ForEach-Object { $_.Substring(0, [Math]::Min(8, $_.Length)) }) -join ', ')
    $values = L "이 PC의 컨테이너 대기 시간 두 값(BridgeServerConnectTimeout, GnsRpcCallTimeout)" "two container timeouts of this PC (BridgeServerConnectTimeout, GnsRpcCallTimeout)"
    $other = L "커널 디버거 VM을 한 번 켰다 끄면(run --kd 뒤 stop) Windows가 두 값을 지웁니다. 레지스트리를 직접 고치지는 마세요." "Starting a kernel debug VM once and stopping it (run --kd, then stop) makes Windows remove both values. Do not edit the registry by hand."
    if ($reconciled) {
        if (-not $timeoutsSet) { return (L "커널 디버거로 켰던 VM($names)을 정리했고, 그 VM이 남긴 $values 도 풀렸습니다." "The VM(s) started with the kernel debugger ($names) are cleaned up, and the $values they left are restored.") }
        return (L "주의: 커널 디버거로 켰던 VM($names)을 정리했지만 $values 이 아직 '제한 없음'입니다. $other" "Note: the VM(s) started with the kernel debugger ($names) are cleaned up, but the $values still read 'no limit'. $other")
    }
    if (-not $timeoutsSet) { return '' }
    $withDisk = @($stale | Where-Object { $_ -and $_.outcome.would_delete_storage -and ([string]$_.id) -in $debugIds })
    if ($withDisk.Count) {
        return (L "주의: 끝난 작업 환경 $names 은(는) 커널 디버거로 켠 VM입니다. 정리하기 전에는 $values 이 '제한 없음'으로 남습니다. '$launcher cleanup -Execute' 가 디버그 설정을 끄고 그 디스크를 지웁니다. 레지스트리를 직접 고치지는 마세요." "Note: the ended VM(s) $names were started with the kernel debugger. Until they are cleaned up, the $values stay at 'no limit'. '$launcher cleanup -Execute' turns the debug configuration off and deletes that disk. Do not edit the registry by hand.")
    }
    return (L "주의: 커널 디버거로 켰던 VM($names)이 남긴 $values 이 '제한 없음'으로 남아 있습니다. 그 VM의 디스크는 이미 없거나 지금 정리할 수 없어 정리로는 풀리지 않습니다. $other" "Note: the $values that the VM(s) started with the kernel debugger ($names) left still read 'no limit'. Their disk is already gone or cannot be cleaned up now, so a cleanup does not restore them. $other")
}
# The disks a restart or a crash left (Resolve-StaleDisksCore), then one line about kernel debug VMs among them: what
# this run did or left (user PC 2026-11-16: one kept the host timeouts at "no limit" for a day with nothing said).
function Resolve-StaleDisks {
    $script:staleSeen = @()
    $script:staleReconciled = $false
    try { Resolve-StaleDisksCore }
    finally {
        $debugIds = @(try { Get-StaleKernelDebug $script:staleSeen } catch { })
        if ($debugIds.Count) {
            $note = try { Get-KernelDebugLeftNote $debugIds $script:staleSeen $script:staleReconciled (Test-KernelDebugTimeouts) $frontEnd } catch { '' }
            if ($note) { Say $note }
        }
    }
}
function Resolve-StaleDisksCore {
    $launcher = $frontEnd
    # Assigned first: the function returns its records as one array object, and a pipeline straight from the
    # call would pass that array as a single item (two records became one id "a b"; L1 2026-11-02).
    $stale = Get-StaleWorkspaces
    $stale = @($stale | Where-Object { $_ })
    $script:staleSeen = $stale
    $settleable = @($stale | Where-Object { $_.outcome.would_settle })
    $blocked = @($stale | Where-Object { -not $_.outcome.would_settle })
    if ($blocked.Count) {
        $reasons = @($blocked | ForEach-Object { if ($_.outcome.reason) { [string]$_.outcome.reason } else { [string]$_.outcome.error.code } } | Sort-Object -Unique)
        Say (L "정리할 수 없는 끝난 작업 환경이 $($blocked.Count)개 있습니다($($reasons -join ', ')). '$launcher cleanup' 으로 확인하세요." "$($blocked.Count) ended VM(s) cannot be cleaned up ($($reasons -join ', ')). See '$launcher cleanup'.")
    }
    if (-not $settleable.Count) { return }
    $disks = @($settleable | Where-Object { $_.outcome.would_delete_storage } | ForEach-Object { [string]$_.outcome.would_delete_storage } | Sort-Object)
    # Disks whose delete Wintainer has not observed on this build (the broker reports it per record).
    $unverified = @($settleable | Where-Object { $_.outcome.would_delete_storage -and -not $_.outcome.delete_observed_on_this_build })
    $policy = Get-DiskPolicy
    $by = 'policy'
    # Only records whose disks are already gone (lab 2026-11-02: the restart that applied an update removed
    # them): nothing can be deleted - the broker deletes only disks the dry run listed - so no question is asked.
    if (-not $disks.Count) { $by = 'nothing_to_delete' }
    elseif (-not $policy) {
        if (-not (Test-CanAsk)) {
            Say (L "재부팅·비정상 종료로 끝난 작업 환경 $($settleable.Count)개(디스크 $($disks.Count)개)가 남아 있습니다. '$launcher cleanup' 으로 보고 -Execute 로 지우거나, -AutoDelete on 으로 앞으로 start 가 자동으로 지우게 하세요." "$($settleable.Count) VM(s) a restart or a crash ended are left ($($disks.Count) disk(s)). See them with '$launcher cleanup' and delete them with -Execute, or let every run delete them with -AutoDelete on.")
            return
        }
        Write-Host (L "재부팅·비정상 종료로 끝난 작업 환경의 디스크가 $($disks.Count)개 남아 있습니다. 그 VM은 다시 켤 수 없고, 지우면 안의 파일이 사라집니다." "$($disks.Count) disk(s) of VMs a restart or a crash ended are left. Those VMs cannot be started again; deleting a disk deletes the files in it.")
        if ($unverified.Count) {
            Write-Host (L "이 Windows 빌드($(Get-OsId))에서 Wintainer의 디스크 삭제는 아직 시험 단계입니다(실험실 빌드에서만 확인). '예'는 이런 빌드에서도 -Trial 로 start 할 때 지운다는 뜻입니다." "On this Windows build ($(Get-OsId)) the disk delete of Wintainer is still a trial (checked only on lab builds). 'yes' also means deleting them on such builds when run with -Trial.")
        }
        $yes = L '예' 'yes'
        $no = L '아니오' 'no'
        $answer = try { (Read-Host (L '지금 지우고, 앞으로도 start 때 묻지 않고 지울까요? (예/아니오)' 'Delete them now, and from now on at every run without asking? (yes/no)')).Trim() } catch { '' }
        if ($answer -eq $yes) { Set-DiskPolicy 'on' 'prompt' ($unverified.Count -gt 0); $by = 'prompt' }
        elseif ($answer -eq $no) { Set-DiskPolicy 'off' 'prompt'; return }
        else { Say (L '답이 없어 지우지 않았습니다. 다음 start 때 다시 묻습니다.' 'No answer, so nothing was deleted. The next run asks again.'); return }
        $policy = Get-DiskPolicy
    }
    if ($disks.Count -and -not $policy.auto_delete) {
        Say (L "재부팅·비정상 종료로 끝난 작업 환경의 디스크가 $($disks.Count)개 남아 있습니다(자동 삭제 꺼짐). '$launcher cleanup' 으로 보고 -Execute 로 지울 수 있습니다." "$($disks.Count) disk(s) of VMs a restart or a crash ended are left (automatic delete is off). See them with '$launcher cleanup' and delete them with -Execute.")
        return
    }
    if ($disks.Count -and $unverified.Count -and -not ($policy.trial_builds -and $Trial)) {
        Say (L "이 빌드에서 디스크 삭제는 아직 시험 단계라 자동으로 지우지 않았습니다(동의 범위 밖). '$launcher cleanup -Execute -Trial' 로 지우거나, -Trial 과 함께 -AutoDelete on 으로 동의하세요." "On this build the disk delete is still a trial, so nothing was deleted automatically (outside the consent). Delete with '$launcher cleanup -Execute -Trial', or consent with -AutoDelete on together with -Trial.")
        return
    }
    $recordPath = Join-Path $logDir ("cleanup-auto-{0:yyyyMMdd-HHmmss}.json" -f (Get-Date))
    $record = [ordered]@{ kind = 'wintainer.cleanup-auto'; phase = 'intent'; at = (Get-Date).ToString('o'); os = (Get-OsId); root = $Root; by = $by
        policy = $policy; disks = $disks; settle = @($settleable | ForEach-Object { [string]$_.id }); dry_run = $stale }
    $write = { [IO.File]::WriteAllText($recordPath, ($record | ConvertTo-Json -Depth 10), (New-Object Text.UTF8Encoding($false))) }
    # The same rule as every delete (Assert-NoUserSandbox), but deferring instead of failing the start.
    $sandbox = Get-SandboxPresence
    if ($sandbox.Running -or $sandbox.PlatformBusy -or $sandbox.Hcs -ne 'ok') {
        $record.phase = 'deferred'
        $record.deferred = if ($sandbox.Running) { 'windows_sandbox_running' } elseif ($sandbox.PlatformBusy) { 'sandbox_platform_busy' } else { 'sandbox_presence_unknown' }
        $record.sandbox = [ordered]@{ hcs = $sandbox.Hcs; detail = $sandbox.Detail }
        & $write
        Say (L "Windows Sandbox가 실행 중이거나 확인되지 않아($($record.deferred)) 끝난 작업 환경의 디스크 정리를 다음 start 로 미룹니다. 기록: $recordPath" "Windows Sandbox runs or could not be checked ($($record.deferred)), so the disk cleanup of ended VMs waits for the next run. Record: $recordPath")
        return
    }
    # Assigned inside try: a try/if used as a value unrolls a one-element array (Windows PowerShell 5.1).
    $before = $null
    try { $before = @(Get-ServiceEntries) } catch {}
    if ($null -eq $before) {
        $record.phase = 'deferred'; $record.deferred = 'service_state_unreadable'
        & $write
        Say (L "CmService 상태를 읽지 못해 끝난 작업 환경의 디스크 정리를 다음 start 로 미룹니다. 기록: $recordPath" "Could not read the CmService state, so the disk cleanup of ended VMs waits for the next run. Record: $recordPath")
        return
    }
    $record.service_before_count = $before.Count
    & $write  # the intent is on disk before anything is deleted
    $arguments = @('workspace', 'reconcile', '--root', $Root, '--confirm-delete-storage', '--expect-storages', $(if ($disks.Count) { $disks -join ',' } else { 'none' }))
    if ($Trial) { $arguments += '--trial-unverified-build' }
    $rc = Invoke-Dbictl $arguments
    $script:staleReconciled = $true
    $record.response = if ($rc.Json) { $rc.Json } else { $rc.Text }
    $rows = @(if ($rc.Json -and $rc.Json.ok) { $rc.Json.result.records })
    # What vanished from CmService: each deleted disk, and its parent when that is a client-31 storage
    # nothing else used (L0 2026-11-02: the orphaned pre-restart base 806c7c20 went with its last disk).
    $after = $null
    try { $after = @(Get-ServiceEntries) } catch {}
    $deletedDisks = @($rows | Where-Object { $_.settled -and $_.outcome.storage -eq 'deleted' } | ForEach-Object { ([string]$_.storage_id).ToLowerInvariant() })
    $allowed = @($deletedDisks) + @($before | Where-Object { $_.id -in $deletedDisks } | ForEach-Object {
        $parent = $_.parent; $before | Where-Object { $_.id -eq $parent -and $_.client -eq '31' } | ForEach-Object id })
    $record.phase = 'outcome'
    $unexpected = @()
    if ($null -eq $after) { $record.service_after = 'unreadable' }
    else {
        $afterIds = @($after | ForEach-Object id)
        $gone = @($before | Where-Object { $_.id -notin $afterIds })
        $unexpected = @($gone | Where-Object { $_.id -notin $allowed })
        $record.service_after_count = $after.Count
        $record.gone = $gone
        $record.unexpected_gone = $unexpected
    }
    & $write
    if ($unexpected.Count) {
        $gone = ($unexpected | ForEach-Object { "$($_.collection)/$($_.id)" }) -join ', '
        if ($by -eq 'nothing_to_delete') {
            # Nothing was asked to be deleted, so what vanished was the platform's own cleanup (e.g. a closed
            # Windows Sandbox's disk); the user's policy, which may not exist, is left as it is.
            Say (L "참고: 정리하는 동안 CmService 항목 $($unexpected.Count)개가 사라졌습니다($gone). Wintainer는 아무것도 지우지 않았습니다. 기록: $recordPath" "Note: $($unexpected.Count) CmService entries vanished during the cleanup ($gone). Wintainer deleted nothing. Record: $recordPath")
        } else {
            Set-DiskPolicy 'off' 'safety'
            Say (L "경고: 지우려 하지 않은 CmService 항목 $($unexpected.Count)개도 사라졌습니다($gone). 자동 삭제를 껐습니다. 기록: $recordPath" "Warning: $($unexpected.Count) CmService entries that were not meant to be deleted vanished too ($gone). Automatic delete is now off. Record: $recordPath")
        }
    }
    if (-not $rows.Count) { Say (L "끝난 작업 환경을 정리하지 못했습니다: $($rc.Text.Trim().Substring(0, [Math]::Min(200, $rc.Text.Trim().Length))) 기록: $recordPath" "Could not clean up the ended VMs: $($rc.Text.Trim().Substring(0, [Math]::Min(200, $rc.Text.Trim().Length))) Record: $recordPath"); return }
    $done = @($rows | Where-Object { $_.settled })
    if ($done.Count) { Say (L "재부팅·비정상 종료로 끝난 작업 환경 $($done.Count)개를 정리했습니다(디스크 $($deletedDisks.Count)개 삭제). 기록: $recordPath" "Cleaned up $($done.Count) VM(s) a restart or a crash ended ($($deletedDisks.Count) disk(s) deleted). Record: $recordPath") }
    foreach ($row in @($rows | Where-Object { -not $_.settled })) {
        $reason = if ($row.outcome.reason) { [string]$row.outcome.reason } else { [string]$row.outcome.error.code }
        $why = switch ($reason) {
            'storage_delete_unverified' { L '이 빌드에서 디스크 삭제는 시험 단계라 -Trial 이 있어야 지웁니다' 'on this build the disk delete is a trial and needs -Trial' }
            'windows_sandbox_running' { L 'Windows Sandbox가 실행 중이라 다음 start 로 미룹니다' 'Windows Sandbox runs; it waits for the next run' }
            'sandbox_platform_busy' { L 'Windows Sandbox 플랫폼(CmService)이 템플릿을 준비하는 중이라 다음 start 로 미룹니다' 'the Windows Sandbox platform (CmService) is preparing a template; it waits for the next run' }
            'sandbox_presence_unknown' { L 'VM 목록(HCS)으로 사용자 Sandbox가 없는지 확인하지 못해 다음 start 로 미룹니다' "the VM list (HCS) could not show that the user's Sandbox is absent; it waits for the next run" }
            default { $reason }
        }
        Say (L "  작업 환경 $(([string]$row.id).Substring(0, 8))… 은 정리하지 못했습니다($why)." "  VM $(([string]$row.id).Substring(0, 8))... was not cleaned up ($why).")
    }
}
function Get-Workspaces {
    $r = Invoke-Dbictl @('workspace', 'list', '--root', $Root)
    if ($r.Json -and $r.Json.ok) { return , @($r.Json.result.workspaces) }
    if ($r.Json -and $r.Json.error.code -eq 'broker_unavailable') { return $null }
    throw (L "작업 환경 목록을 읽지 못했습니다: $($r.Text.Trim())" "Could not read the VM list: $($r.Text.Trim())")
}
function Get-ImageKeys {
    $dir = Join-Path $Root 'images'
    if (-not (Test-Path -LiteralPath $dir)) { return @() }
    return @(Get-ChildItem -LiteralPath $dir -Directory | Where-Object { $_.Name -cmatch '^[0-9a-f]{64}$' } | ForEach-Object Name)
}
# Throws when the store cannot be listed: an empty listing would silently disable the checks after each delete.
function Get-LayerFolders { return @(Get-ChildItem -LiteralPath $layerStore -Directory -ErrorAction Stop | ForEach-Object Name) }
# The user's Windows Sandbox shares CmService with the deletes (precondition of the L0 deletes, I-90).
# Whether the user's own Windows Sandbox runs (rule 3), from dbictl's read-only `sandbox status`: the Sandbox
# app's process names and its VM in the compute-system list (HCS Owner WindowsSandbox), so a Store update that
# renames the processes is still caught; and whether CmService is preparing a template (PlatformBusy).
#   Running  - a Sandbox process (the System32 client included, which the Wintainer viewer also starts) or its VM
#   Session  - the user's Sandbox itself: its VM, or its app/VM-memory process (not the client alone)
#   Hcs      - ok | unavailable (dbictl could not list compute systems) | unknown (dbictl gave no answer)
# Without dbictl's answer only the process names decide.
function Get-SandboxPresence {
    $names = 'WindowsSandboxRemoteSession', 'vmmemWindowsSandbox', 'WindowsSandboxClient'
    $r = Invoke-Dbictl @('sandbox', 'status')
    if ($r.Json -and $r.Json.kind -eq 'dbi.sandbox-status') {
        $processes = @($r.Json.processes | ForEach-Object { [string]$_ })
        $vms = @($r.Json.systems | Where-Object { $_.kind -eq 'user_sandbox' })
        $busy = @($r.Json.systems | Where-Object { $_.kind -eq 'platform_busy' })
        $short = { param($id) ([string]$id).Substring(0, [Math]::Min(8, ([string]$id).Length)) }
        # A clone counted by its template rather than its owner names what it is, so a VM that is not the user's
        # Sandbox can be recognised (and closed) by whoever runs it.
        $detail = @($processes) + @($vms | ForEach-Object {
                if ($_.basis -eq 'template_clone') { L "템플릿 복제 VM $(& $short $_.id)(owner $(if ($_.owner) { $_.owner } else { '없음' }), 템플릿 owner $(if ($_.template_owner) { $_.template_owner } else { '?' }), $($_.state))" "template clone VM $(& $short $_.id)(owner $(if ($_.owner) { $_.owner } else { 'none' }), template owner $(if ($_.template_owner) { $_.template_owner } else { '?' }), $($_.state))" }
                else { "Sandbox VM $(& $short $_.id)($($_.state))" } }) +
            @($busy | ForEach-Object { "CmService VM $(& $short $_.id)($($_.state))" })
        return [pscustomobject]@{ Running = [bool]$r.Json.running; PlatformBusy = [bool]$r.Json.platform_busy; Hcs = [string]$r.Json.hcs.status
            Session = [bool]($vms.Count -or @($processes | Where-Object { $_ -ne 'WindowsSandboxClient.exe' }).Count)
            Detail = ($detail -join ', '); Raw = $r.Json }
    }
    $p = @(Get-Process -Name $names -ErrorAction SilentlyContinue | ForEach-Object { [string]$_.Name } | Sort-Object -Unique)
    return [pscustomobject]@{ Running = [bool]$p.Count; PlatformBusy = $false; Hcs = 'unknown'
        Session = [bool]@($p | Where-Object { $_ -ne 'WindowsSandboxClient' }).Count; Detail = ($p -join ', ')
        Raw = [ordered]@{ fallback = 'process_names'; processes = $p; dbictl = $r.Text.Trim().Substring(0, [Math]::Min(300, $r.Text.Trim().Length)) } }
}
# Before what uses the platform beside the user's Sandbox (a delete, a qualification, a new layer): the user's
# Sandbox is not running, CmService is not preparing a template, and the compute systems could be listed to
# show both (it waits rather than guesses; host-safety review 2026-11-03). Returns what it saw, for the record.
function Assert-SandboxClear {
    $s = Get-SandboxPresence
    # Only the System32 client: Wintainer's own viewer/desktop window, or the user's Sandbox window. Still a wait
    # (as before), but said as what it is.
    if ($s.Running -and -not $s.Session) { throw (L "Windows Sandbox 클라이언트 창이 열려 있습니다($($s.Detail)). Wintainer 창(바탕화면)이나 Windows Sandbox 창을 닫은 뒤 다시 실행하세요." "A Windows Sandbox client window is open ($($s.Detail)). Close the Wintainer window (desktop) or the Windows Sandbox window, then run this again.") }
    if ($s.Running) { throw (L "사용자 Windows Sandbox가 실행 중입니다($($s.Detail)). 닫은 뒤 다시 실행하세요(이 작업은 Sandbox와 같은 서비스를 씁니다)." "The user's Windows Sandbox is running ($($s.Detail)). Close it, then run this again (this uses the same service as the Sandbox).") }
    if ($s.PlatformBusy) { throw (L "Windows Sandbox 플랫폼(CmService)이 템플릿을 준비하는 중입니다($($s.Detail)). 몇 분 뒤 다시 실행하세요. 계속되면 PC를 다시 시작한 뒤 실행하세요." "The Windows Sandbox platform (CmService) is preparing a template ($($s.Detail)). Run this again in a few minutes. If it goes on, restart the PC first.") }
    if ($s.Hcs -ne 'ok') {
        throw (L "사용자 Windows Sandbox가 없는지 VM 목록(HCS)으로 확인하지 못했습니다(HCS $($s.Hcs)). 잠시 뒤 다시 실행하세요. 가상화(컨테이너·Hyper-V) 기능을 끈 PC라면 기능을 다시 켠 뒤 실행하세요." "The VM list (HCS) could not show that no Windows Sandbox of the user runs (HCS $($s.Hcs)). Run this again shortly. If the PC has the virtualization features (Containers, Hyper-V) turned off, turn them back on first.")
    }
    return $s
}
function Assert-NoUserSandbox { $null = Assert-SandboxClear }
# One row per image: its layer, the Windows build it was prepared on, and what cleanup does with it.
# $inUse: the image the next start of this package would use (from image plan). Of several images for
# this build, that one is current and the others are superseded (e.g. one made under the location-dependent
# key before 2026-10-30). When it is not known, every image for this build counts as current.
function Get-Images([string]$build, [string]$inUse) {
    foreach ($key in (Get-ImageKeys)) {
        $p = Invoke-Dbictl @('workspace', 'image-cleanup-plan', '--root', $Root, '--image-key', $key)
        $plan = if ($p.Json -and $p.Json.ok) { $p.Json.result } else { $null }
        $row = if ($plan) { @($plan.records)[0] } else { $null }
        $layer = if ($row -and $row.layer_id) { [string]$row.layer_id } else { '' }
        $built = if ($row -and $row.host_build) { [string]$row.host_build } else { '' }
        # A retirement is done only when the product verified the absence (outcome deleted); an
        # interrupted one can leave the folder gone and service entries behind (I-89).
        $retired = ''
        if ($plan -and $plan.cache.retirement_marker_present) {
            $retired = try { [string](Get-Content -LiteralPath (Join-Path $Root "images\$key\retirement.json") -Raw -Encoding UTF8 | ConvertFrom-Json).outcome } catch { 'unreadable' }
            if (-not $retired) { $retired = 'intent' }
        }
        $present = [bool]($layer -and (Test-Path -LiteralPath (Join-Path $layerStore $layer)))
        $state = if (-not $plan -or -not $layer -or -not $built) { 'unknown' }
            elseif ($retired -eq 'deleted' -and -not $present) { 'retired' }
            elseif ($retired) { 'retire_pending' }
            elseif (-not $present) { 'layer_missing' }
            elseif (-not $plan.cache.index_present) { 'incomplete' }
            elseif ($built -eq $build -and (-not $inUse -or $key -eq $inUse)) { 'current' }
            elseif ($built -eq $build) { 'superseded' }
            else { 'other_build' }
        [pscustomobject]@{ Key = $key; Layer = $layer; Build = $built; State = $state; Marker = $retired
            Error = if ($plan) { '' } else { $p.Text.Trim() } }
    }
}
# The image the next start would use (from image plan): the location-independent key when prepared and not retired,
# else the legacy one; '' when neither is ready (a new build or setup before qualify prepared its layer).
function Get-InUseImage($plan) {
    $keys = $plan.execution_image_keys
    foreach ($k in @($keys.current, $keys.legacy)) {
        $dir = Join-Path $Root "images\$k"
        if ($k -and (Test-Path -LiteralPath (Join-Path $dir 'ready.json')) -and -not (Test-Path -LiteralPath (Join-Path $dir 'retirement.json'))) { return [string]$k }
    }
    return ''
}
# Prepared images other than the one in use (ready, not retired): what an update leaves behind, read from the work
# folder only (no broker, no service). None while the image in use is not known: nothing counts as old before the new
# one is ready. cleanup checks each again (build, layer, service state) before any delete.
function Get-OldImageKeys([string]$inUse) {
    if (-not $inUse) { return @() }
    return @(Get-ImageKeys | Where-Object { $_ -ne $inUse -and (Test-Path -LiteralPath (Join-Path $Root "images\$_\ready.json")) -and
                                           -not (Test-Path -LiteralPath (Join-Path $Root "images\$_\retirement.json")) -and
                                           -not (Test-ImageLayerGone $_) })
}
# Whether an image record's layer folder is gone while the layer store itself is there: a record only, with nothing
# left to delete (turning the Windows Sandbox feature off and on removes every layer; user PC 2026-11-13 and lab
# 2026-11-15, where prepare then kept saying "1 old layer is left"). Files only. $false when the record names no
# layer or the store cannot be seen: such an image still counts as old, and cleanup checks it properly.
function Test-ImageLayerGone([string]$key) {
    # The record the image's index names (ready.json record_id, as dbictl reads it); without that, the only record file
    # there is. Several records and no index: not judged.
    $dir = Join-Path $Root "images\$key"
    $recordId = try { [string](Get-Content -LiteralPath (Join-Path $dir 'ready.json') -Raw -Encoding UTF8 | ConvertFrom-Json).record_id } catch { '' }
    $file = @()
    if ($recordId -match '^[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}$') { $file = @(Get-Item -LiteralPath (Join-Path $dir "$recordId.imagerecord.json") -ErrorAction SilentlyContinue) }
    else {
        $all = @(Get-ChildItem -LiteralPath $dir -Filter '*.imagerecord.json' -File -ErrorAction SilentlyContinue)
        if ($all.Count -eq 1) { $file = $all }
    }
    if (-not $file.Count) { return $false }
    $layer = try { [string](Get-Content -LiteralPath $file[0].FullName -Raw -Encoding UTF8 | ConvertFrom-Json).layer_id } catch { '' }
    if ($layer -notmatch '^[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}$') { return $false }
    if (-not (Test-Path -LiteralPath $layerStore -PathType Container)) { return $false }
    return -not (Test-Path -LiteralPath (Join-Path $layerStore $layer))
}
# Where each image came from (2026-11-13, host-safety review F3): the host image key (Windows build, packages,
# languages, profile) and the automation inputs it was prepared for, recorded the first time a VM runs on it. The
# layer policy deletes an old image of this build only when its host key differs from now (a Windows update or setup
# change left it), never one a different package left (two packages on one root would delete each other's layers).
# An image recorded before this file existed has no origin and is left to a person.
$imageOriginsPath = Join-Path $logDir 'image-origins.json'
function Get-ImageOrigins {
    if (-not (Test-Path -LiteralPath $imageOriginsPath)) { return @{} }
    $o = try { Get-Content -LiteralPath $imageOriginsPath -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
    $map = @{}
    if ($o -and $o.kind -eq 'wintainer.image-origins' -and $o.images) { foreach ($p in $o.images.PSObject.Properties) { $map[$p.Name] = $p.Value } }
    return $map
}
function Save-ImageOrigin($plan) {
    $key = Get-InUseImage $plan
    if (-not $key -or -not $plan.image_key) { return }
    $map = Get-ImageOrigins
    if ($map.ContainsKey($key)) { return }
    $map[$key] = [ordered]@{ host_image_key = [string]$plan.image_key; host_fingerprint = [string]$plan.host_fingerprint
        automation_inputs_sha256 = [string]$plan.automation_scope_viewer_sha256; recorded_at = (Get-Date).ToString('o') }
    $images = [ordered]@{}
    foreach ($k in @($map.Keys | Sort-Object)) { $images[$k] = $map[$k] }
    New-Item -ItemType Directory -Force -Path $logDir | Out-Null
    [IO.File]::WriteAllText($imageOriginsPath, ([ordered]@{ kind = 'wintainer.image-origins'; images = $images } | ConvertTo-Json -Depth 5), (New-Object Text.UTF8Encoding($false)))
}
# An old image of this build that a Windows update or setup change left: its recorded host key differs from now's.
function Test-UpdateLeftover([string]$key, $plan, $origins) {
    $o = $origins[$key]
    return [bool]($o -and $o.host_image_key -and $plan.image_key -and [string]$o.host_image_key -ne [string]$plan.image_key)
}
# This PC's container base layers by owner, from dbictl's read-only census (image layers; layer_census.hpp): the
# counts for this Windows build {total, sandbox_base, this_root, other}, other_builds, the limit a new image is checked
# against and one row per layer {id, build, state, first_boot_actions, role}. $null when it cannot be read. It reads
# the registry and files only and starts no servicing (user PC 2026-11-15: no TiWorker 6 s after it).
function Get-PcLayers {
    $r = Invoke-Dbictl @('image', 'layers', '--root', $Root)
    if ($r.Json -and $r.Json.kind -eq 'dbi.layer-census') { return $r.Json }
    return $null
}
# What to tell a person when one more image would go beside too many layers of other work folders (2026-11-15, I-181:
# a new work folder per run made 15 layers for one Windows build). dbictl refuses the same (image_limit_reached).
function Get-ImageLimitAdvice($pc) {
    $other = if ($pc) { [int]$pc.this_build.other } else { 0 }
    $ids = if ($pc) { (@($pc.layers | Where-Object { $_.role -eq 'other' -and $_.current_build } | Select-Object -First 4 | ForEach-Object { ([string]$_.id).Substring(0, 8) }) -join ', ') + $(if ($other -gt 4) { ', …' } else { '' }) } else { '' }
    return (L "이 PC에는 이 Windows 빌드용 레이어가 이 작업 폴더 것 말고 이미 ${other}개 있습니다($ids): 다른 작업 폴더의 Wintainer 이미지이거나 다른 프로그램의 레이어입니다. 레이어마다 메모리 약 1GB를 계속 쓰고 Windows 누적 업데이트 설치를 막으므로 더 만들지 않습니다. 그 이미지를 만든 작업 폴더를 그대로 쓰거나, 그 폴더의 실행기로 cleanup 해서 지운 뒤 다시 하세요(목록: 'wintainer images'. 레이어 폴더나 레지스트리를 직접 지우지는 마세요). 그래도 하나 더 만들려면 --allow-extra-image 를 붙이세요." "This PC already holds $other layer(s) for this Windows build besides this work folder's ($ids): another work folder's Wintainer images, or another program's layers. Each keeps about 1 GB of memory and keeps Windows cumulative updates from installing, so no more is made. Use the work folder that prepared them, or delete them with that folder's launcher (cleanup), then run again (list: 'wintainer images'; never delete layer folders or registry keys by hand). To prepare one more anyway, add --allow-extra-image.")
}
# Before a check (qualify) whose VM would prepare an image here: the same limit start has, as a wait instead of a
# failed check (review 2026-11-15 F8: prepare would record a failed self-test and back off for hours). That VM
# prepares a layer when none of this Windows build is this work folder's; when the plan still waits for this PC's
# profile or contract and so names no image yet (the same build with a changed setup, third review F6); or when the
# image the plan names is not ready here - a changed package, or only an interrupted image (second review F6). The
# plan is read only on a PC that is at the limit. The advice, or $null.
function Get-ImageLimitHold($plan = $null) {
    if ($AllowExtraImage) { return $null }
    $pc = Get-PcLayers
    if (-not $pc -or [int]$pc.this_build.other -lt [int]$pc.other_image_limit) { return $null }
    if (-not [int]$pc.this_build.this_root) { return (Get-ImageLimitAdvice $pc) }
    if (-not $plan) { $plan = try { Get-Plan } catch { $null } }
    $unsettled = [bool]($plan -and @($plan.blockers | Where-Object { $_.code -in $profileCodes }).Count)
    if ($unsettled -or (Get-LayerOutlook $plan)) { return (Get-ImageLimitAdvice $pc) }
    return $null
}
# The newest image record of this work folder that ended in a failure and was neither published nor retired: its
# key, the step that failed, that step's result code, its layer and file. $null when there is none. Files only.
function Get-FailedBuild {
    $found = $null
    foreach ($key in (Get-ImageKeys)) {
        $dir = Join-Path $Root "images\$key"
        if ((Test-Path -LiteralPath (Join-Path $dir 'ready.json')) -or (Test-Path -LiteralPath (Join-Path $dir 'retirement.json'))) { continue }
        foreach ($file in @(Get-ChildItem -LiteralPath $dir -Filter '*.imagerecord.json' -File -ErrorAction SilentlyContinue)) {
            $r = try { Get-Content -LiteralPath $file.FullName -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
            if (-not $r -or [string]$r.outcome -notlike 'failed*') { continue }
            $step = ([string]$r.outcome) -replace '^failed_at_', ''
            $entry = @($r.log | Where-Object { $_ -and [string]$_.step -eq $step } | Select-Object -Last 1)
            $row = [pscustomobject]@{ Key = $key; Step = $step; Result = $(if ($entry.Count) { [string]$entry[0].result } else { '' })
                Layer = [string]$r.layer_id; FinishedAt = [string]$r.finished_at; File = $file.FullName }
            if (-not $found -or [string]::CompareOrdinal($row.FinishedAt, $found.FinishedAt) -gt 0) { $found = $row }
        }
    }
    return $found
}
# What to tell a person when the image preparation ended in a failure (2026-11-15; user PC 2026-11-14: the adjustments
# step, 0x800705b4 after exactly 60 s): which step, what the code means, and the ways out. The layer it made stays and
# refuses every later start. cleanup -Execute deletes it once no servicing worker holds it; Windows also removes a
# layer that was not saved yet when the PC restarts, after which run prepares the image again by itself.
function Get-FailedBuildAdvice($w, $failed = $null) {
    if (-not $failed) { $failed = Get-FailedBuild }
    $step = if ($failed) { [string]$failed.Step } else { '' }
    $result = if ($failed) { [string]$failed.Result } else { '' }
    if (-not $step -and $w -and [string]$w.Record.result.error.message -match '\(step ([a-z_]+)(?:, result ([^)]+))?\)') { $step = $Matches[1]; $result = [string]$Matches[2] }
    $stepText = switch ($step) {
        'install_packages' { L 'Windows 패키지 설치' 'installing the Windows packages' }
        'adjust_layer' { L 'Windows 보정(레지스트리 조정)' 'the Windows adjustments' }
        'persist_layer' { L '레이어 저장' 'saving the layer' }
        'wait_for_platform_ready' { L '플랫폼 준비 대기(Windows가 이미지를 한 번 부팅해 마무리하는 단계)' 'waiting for the platform (Windows boots the image once to finish it)' }
        'host_inputs_changed' { L '준비하는 동안 Windows 구성이 바뀜(업데이트 설치)' 'the Windows setup changing during the preparation (an update was installed)' }
        '' { L '알 수 없는 단계' 'an unknown step' }
        default { $step }
    }
    $codeText = switch ($result.ToLowerInvariant()) {
        '0x800705b4' { L ': Windows가 그 작업을 제한 시간(60초) 안에 끝내지 못했습니다' ': Windows did not finish it within its time limit (60 s)' }
        '0x80070070' { L ': 디스크 공간이 부족합니다' ': the disk is full' }
        '0x8007000e' { L ': 메모리가 부족합니다' ': not enough memory' }
        default { '' }
    }
    $cleanupCommand = "wintainer cleanup -Execute$(if ($Trial) { ' -Trial' })"
    $recordText = if ($failed) { (L " 기록: $($failed.File)" " Record: $($failed.File)") } else { '' }
    return (L "이미지 준비가 '$stepText' 단계에서 실패했습니다$(if ($result) { "($result)" })$codeText. 그때 만들다 만 레이어가 남아 다음 준비를 막습니다. PC가 한가할 때 '$cleanupCommand' 를 실행하세요: 지울 목록(그 이미지, 그리고 있다면 옛 이미지와 끝난 VM의 디스크)을 보여 주고 확인을 받은 뒤 지웁니다. 그 뒤 다시 run 하세요. 지워지지 않으면 PC를 다시 시작한 뒤 다시 run 하세요(저장 전이던 레이어는 Windows가 재시작 때 치웁니다).$recordText" "The image preparation failed at '$stepText'$(if ($result) { " ($result)" })$codeText. The layer it had started stays and keeps the next preparation from running. When the PC is less busy, run '$cleanupCommand': it lists what it would delete (that image and, if there are any, old images and ended VMs' disks) and deletes after your confirmation. Then run again. If it cannot be deleted, restart the PC and run again (Windows removes a layer that was not saved yet at a restart).$recordText")
}

# ---- A Windows cumulative update that container layers keep from installing (2026-11-15, I-180) ----
# After it has staged the packages, Windows Update's cumulative-update installer services the container base images,
# and gives up when it finds more than one layer: "Unsupported layer", "Only one layer is supported", 0x8000FFFF (user
# PC 2026-11-12..13, five times; the update installed once no layer was left - with the Sandbox feature off, so that
# it passes with the Sandbox base alone is expected, not yet observed on this build). A Wintainer image sits next to
# the Windows Sandbox base, so it is such a second layer; after the update it is of no use anyway (a new build gets a
# new image). Three read-only signs tell it: the update agent's log, the staged package in CBS, and the layer census.
$updateAgentLogs = @((Join-Path $env:windir 'Logs\MoSetup\UpdateAgent.Old.log'), (Join-Path $env:windir 'Logs\MoSetup\UpdateAgent.log'))
# The end of a log as text (the whole file up to $bytes), opened so that its writer can still write, rename and delete
# it: this is read while the update agent may be at work (review F9). '' when it cannot be read.
function Read-LogTail([string]$path, [int]$bytes = 16MB) {
    $stream = $null
    try {
        $stream = New-Object IO.FileStream($path, [IO.FileMode]::Open, [IO.FileAccess]::Read, ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
        if ($stream.Length -gt $bytes) { $null = $stream.Seek(-$bytes, [IO.SeekOrigin]::End) }
        $reader = New-Object IO.StreamReader($stream, [Text.Encoding]::UTF8, $true)
        return $reader.ReadToEnd()
    } catch { return '' }
    finally { if ($stream) { $stream.Dispose() } }
}
# The last container-servicing outcome the update agent logged: Outcome 'layers' (it gave up over more than one
# layer), 'ok' (it passed) or 'none'; At, and Failures (how many times in a row it gave up). A log that is missing or
# cannot be read counts as none.
function Get-UpdateAgentOutcome([string[]]$paths = $updateAgentLogs) {
    $pattern = [regex]'(?m)^\uFEFF?(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d),[^\r\n]*?(Only one layer is supported|Container Servicing successful)'
    $events = @()
    foreach ($p in @($paths)) {
        if (-not $p -or -not (Test-Path -LiteralPath $p -PathType Leaf)) { continue }
        foreach ($hit in $pattern.Matches((Read-LogTail $p))) {
            $at = [datetime]::MinValue
            if ([datetime]::TryParseExact($hit.Groups[1].Value, 'yyyy-MM-dd HH:mm:ss', [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::None, [ref]$at)) {
                $events += [pscustomobject]@{ At = $at; Failed = ($hit.Groups[2].Value -eq 'Only one layer is supported') }
            }
        }
    }
    if (-not $events.Count) { return [pscustomobject]@{ Outcome = 'none'; At = $null; Failures = 0 } }
    $events = @($events | Sort-Object At)
    $failures = 0
    for ($i = $events.Count - 1; $i -ge 0 -and $events[$i].Failed; $i--) { $failures++ }
    return [pscustomobject]@{ Outcome = $(if ($events[-1].Failed) { 'layers' } else { 'ok' }); At = $events[-1].At; Failures = $failures }
}
# The cumulative update Windows has staged but not installed: the newest Package_for_RollupFix in CBS whose state is
# Staged (0x40) and whose version is above every one installed or waiting for a restart (0x60 and up); its version
# ("26100.9974.1.23"), or $null. (User PC 2026-11-13: that package stayed Staged through five failed installs.) Staged
# does not mean idle: an install attempt keeps it Staged while it runs (Get-UpdateActivityHold looks at that).
function Get-StagedCumulativeUpdate {
    $packages = $null
    try {
        $packages = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Registry64).OpenSubKey('SOFTWARE\Microsoft\Windows\CurrentVersion\Component Based Servicing\Packages')
        if (-not $packages) { return $null }
        $staged = $null; $installed = $null
        # The key has thousands of packages; -like on the whole list first keeps this a few milliseconds (run asks every time).
        foreach ($name in @($packages.GetSubKeyNames() -like 'Package_for_RollupFix~*')) {
            if ($name -notmatch '^Package_for_RollupFix~[^~]+~[^~]+~~(\d+\.\d+\.\d+\.\d+)$') { continue }
            $version = [version]$Matches[1]
            $key = $packages.OpenSubKey($name)
            if (-not $key) { continue }
            $state = $key.GetValue('CurrentState')
            $key.Close()
            if ($null -eq $state) { continue }
            if ([int]$state -ge 0x60 -and (-not $installed -or $version -gt $installed)) { $installed = $version }
            if ([int]$state -eq 0x40 -and (-not $staged -or $version -gt $staged)) { $staged = $version }
        }
        if ($staged -and (-not $installed -or $staged -gt $installed)) { return $staged.ToString() }
        return $null
    } catch { return $null }
    finally { if ($packages) { $packages.Close() } }
}
# Whether container layers keep a Windows cumulative update from installing, or $null when no such update waits.
#   blocked   - the update agent's log ends with that failure and two or more layers are here: the next install
#               fails the same way
#   suspected - no such log line (rotated, unreadable), but an update is staged and two or more layers are here
#   cleared   - that failure was logged and an update is still staged, but at most one layer is left: the next
#               install is expected to pass
# Total, Sandbox, Mine and Others count this PC's layers of every build (the update agent looks at all of them);
# Known is $false when the census could not be read (the counts are then 0).
function Get-UpdateBlock {
    $target = Get-StagedCumulativeUpdate
    if (-not $target) { return $null }
    $seen = Get-UpdateAgentOutcome
    $pc = Get-PcLayers
    # @() around the whole if: an if that yields a one-element array hands back the element, and a census with one
    # layer left is exactly the case that must read as one.
    $rows = @(if ($pc) { $pc.layers })
    $total = if ($pc) { $rows.Count } else { -1 }
    $mine = @($rows | Where-Object { $_.role -eq 'this_root' }).Count
    $sandbox = @($rows | Where-Object { $_.role -eq 'sandbox_base' }).Count
    $state = if ($seen.Outcome -eq 'layers') { if ($total -lt 0 -or $total -ge 2) { 'blocked' } else { 'cleared' } }
             elseif ($total -ge 2) { 'suspected' } else { '' }
    if (-not $state) { return $null }
    return [pscustomobject]@{ State = $state; Target = $target; FailedAt = $(if ($seen.Outcome -eq 'layers') { $seen.At } else { $null }); Failures = [int]$seen.Failures
        Total = [Math]::Max(0, $total); Mine = $mine; Sandbox = $sandbox; Others = [Math]::Max(0, $total - $mine - $sandbox); Known = [bool]$pc }
}
# What the update block is, in one line a person can act on.
function Get-UpdateBlockLine($block) {
    $n = [int]$block.Total; $s = [int]$block.Sandbox; $m = [int]$block.Mine; $o = [int]$block.Others
    $counts = if ($block.Known) { (L "지금 ${n}개: Windows Sandbox 기본 $s, 이 작업 폴더의 Wintainer 이미지 $m, 그 밖 $o" "$n now: Windows Sandbox base $s, this work folder's Wintainer images $m, others $o") }
              else { (L '개수는 확인하지 못했습니다' 'their number could not be read') }
    $failed = if ($block.FailedAt) { (L (", 마지막 실패 {0:MM-dd HH:mm}" -f $block.FailedAt) (", last failure {0:MM-dd HH:mm}" -f $block.FailedAt)) } else { '' }
    switch ([string]$block.State) {
        'blocked' { return (L "Windows 누적 업데이트($($block.Target))가 설치되지 못하고 있습니다. Windows 업데이트는 컨테이너 레이어가 둘 이상이면 설치를 포기합니다(오류 0x8000ffff$failed). 이 PC의 레이어는 $counts." "A Windows cumulative update ($($block.Target)) cannot install. Windows Update gives up when it finds more than one container layer (error 0x8000ffff$failed). Layers on this PC: $counts.") }
        'suspected' { return (L "Windows 누적 업데이트($($block.Target))가 설치를 기다리고 있습니다. Windows 업데이트는 컨테이너 레이어가 둘 이상이면 설치를 포기하는데(오류 0x8000ffff), 이 PC의 레이어는 $counts." "A Windows cumulative update ($($block.Target)) waits to install. Windows Update gives up when it finds more than one container layer (error 0x8000ffff). Layers on this PC: $counts.") }
        default { return (L "Windows 누적 업데이트($($block.Target))가 설치를 기다리고 있습니다. 레이어가 하나 이하라($counts) 다음 설치 시도는 통과할 것으로 보입니다(이 Windows 빌드에서는 아직 확인 전). 바로 시도하려면 설정 → Windows 업데이트 → 다시 시도. 설치·재부팅 뒤 Wintainer가 새 이미지를 준비합니다." "A Windows cumulative update ($($block.Target)) waits to install. At most one layer is left ($counts), so the next install attempt is expected to pass (not yet confirmed on this Windows build). To try now: Settings > Windows Update > Retry. After the install and restart Wintainer prepares a new image.") }
    }
}
# What the layer policy already did about a waiting update (review 2026-11-15 F1): the update it yielded to, how often
# and when. It yields again for the same update only after a new failure in the update agent's log, and twice at most;
# after that a person looks. Next to the policy in this root's launcher folder (cleanup -All removes it).
$updateYieldPath = Join-Path $logDir 'update-yield.json'
function Get-UpdateYieldRecord {
    # No file: no yield yet. A file that cannot be read or is not such a record (a write that was cut short, a file
    # another program holds) is not that: it reads as unreadable, which holds the policy (second review F3).
    if (-not (Test-Path -LiteralPath $updateYieldPath)) { return $null }
    $r = try { Get-Content -LiteralPath $updateYieldPath -Raw -Encoding UTF8 -ErrorAction Stop | ConvertFrom-Json } catch { $null }
    $whole = $false
    try { $whole = [bool]($r -and $r.kind -eq 'wintainer.update-yield' -and [string]$r.target -and [int]$r.count -ge 1) } catch { $whole = $false }
    if ($whole) { return $r }
    return [pscustomobject]@{ unreadable = $true }
}
# When the policy last yielded, as local time, or $null. (PowerShell 7 hands the text back as a date already.)
function Get-UpdateYieldTime($record) {
    if (-not $record -or $null -eq $record.last_at) { return $null }
    if ($record.last_at -is [datetime]) { return ([datetime]$record.last_at).ToLocalTime() }
    try { return [datetime]::Parse([string]$record.last_at, [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::RoundtripKind).ToLocalTime() } catch { return $null }
}
# One more yield to $target, written before its first delete (Invoke-Cleanup): through a temporary file and a rename,
# so the record is whole or absent. Throws when it cannot be written, or when the record that is there cannot be
# read: the caller then deletes nothing and turns the policy off, so a yield never repeats unseen. -Touch moves only
# the time of the yield on record to now (the end of its deletes) and writes nothing for another update.
function Save-UpdateYieldRecord([string]$target, [switch]$Touch) {
    if (-not $target) { throw (L '양보할 업데이트가 정해지지 않았습니다.' 'No update is named to yield to.') }
    $previous = Get-UpdateYieldRecord
    if ($previous -and $previous.unreadable) { throw (L "지난번에 치운 기록을 읽지 못했습니다($updateYieldPath)." "The record of earlier yields cannot be read ($updateYieldPath).") }
    $same = [bool]($previous -and [string]$previous.target -eq $target)
    if ($Touch -and -not $same) { return }
    $count = if ($same) { [int]$previous.count + $(if ($Touch) { 0 } else { 1 }) } else { 1 }
    $json = [ordered]@{ kind = 'wintainer.update-yield'; target = $target; count = $count; last_at = (Get-Date).ToString('o') } | ConvertTo-Json
    $temp = "$updateYieldPath.tmp"
    [IO.File]::WriteAllText($temp, $json, (New-Object Text.UTF8Encoding($false)))
    try {
        if (Test-Path -LiteralPath $updateYieldPath) { [IO.File]::Replace($temp, $updateYieldPath, [NullString]::Value) }
        else { [IO.File]::Move($temp, $updateYieldPath) }
    } catch {
        Remove-Item -LiteralPath $temp -Force -ErrorAction SilentlyContinue
        throw
    }
}
# What says Windows may be at an update right now, beyond a busy TiWorker (review F3): the update agent wrote to its
# log within the last $Minutes, or a servicing worker that acts on layers runs (cmimageworker, containerworker). One
# install attempt takes about two minutes and its container step works on the layers. The log's time is the later of
# the file's and its last line's: a log that is held open may keep its old file time until it is closed (second review
# F1; whether it does during an install is still to be observed in the lab). A reason, or $null.
function Get-UpdateActivityHold([int]$Minutes = 10) {
    $now = Get-Date
    foreach ($p in @($updateAgentLogs)) {
        $item = try { Get-Item -LiteralPath $p -ErrorAction Stop } catch { $null }
        if (-not $item) { continue }
        $at = $item.LastWriteTime
        $stamps = [regex]::Matches((Read-LogTail $p 64KB), '(?m)^\uFEFF?(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d),')
        if ($stamps.Count) {
            $written = [datetime]::MinValue
            if ([datetime]::TryParseExact($stamps[$stamps.Count - 1].Groups[1].Value, 'yyyy-MM-dd HH:mm:ss', [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::None, [ref]$written) -and $written -gt $at) { $at = $written }
        }
        if (($now - $at).TotalMinutes -lt $Minutes) {
            return (L ("Windows 업데이트 엔진이 {0:HH:mm}에 기록을 남겼습니다(지금 설치를 시도하는 중일 수 있습니다)." -f $at) ("The Windows update agent wrote its log at {0:HH:mm} (it may be trying an install right now)." -f $at))
        }
    }
    $workers = @(Get-Process -Name 'cmimageworker', 'containerworker' -ErrorAction SilentlyContinue | ForEach-Object { [string]$_.Name } | Sort-Object -Unique)
    if ($workers.Count) { return (L "Windows 서비싱 작업($($workers -join ', '))이 레이어를 다루는 중입니다." "A Windows servicing worker ($($workers -join ', ')) is working on a layer.") }
    return $null
}
# Why the layer policy does not yield to this blocked update until something changes, or $null (review F1; second
# review F3): deleting this work folder's images would not leave at most one layer; the failed install on record is
# more than a week old (Windows Update is paused or gave that update up - prepare's wait has the same limit); the
# record of earlier yields cannot be read; it already yielded to this update twice, or no new failure was logged
# since it last did.
function Get-UpdateYieldBar($block) {
    $rest = [int]$block.Total - [int]$block.Mine
    if ($rest -gt 1) { return (L "이 작업 폴더의 이미지를 치워도 레이어가 ${rest}개 남아 그 업데이트는 계속 막힙니다." "Deleting this work folder's images would still leave $rest layers, so that update would stay blocked.") }
    if (-not $block.FailedAt -or ((Get-Date) - $block.FailedAt).TotalDays -ge 7) { return (L '설치 실패 기록이 일주일보다 오래됐습니다(Windows 업데이트가 일시 중지됐거나 그 업데이트를 더 시도하지 않습니다).' 'The failed install on record is more than a week old (Windows Update is paused, or no longer tries that update).') }
    $done = Get-UpdateYieldRecord
    if ($done -and $done.unreadable) { return (L "지난번에 치운 기록을 읽지 못했습니다($updateYieldPath)." "The record of earlier yields cannot be read ($updateYieldPath).") }
    if ($done -and [string]$done.target -eq [string]$block.Target) {
        if ([int]$done.count -ge 2) { return (L '이 업데이트를 위해 이미 두 번 치웠는데도 설치되지 않았습니다(Windows 업데이트 기록을 확인하세요).' 'The images were already deleted twice for this update and it still did not install (see the Windows Update history).') }
        $last = Get-UpdateYieldTime $done
        if (-not $last -or $block.FailedAt -le $last) { return (L '지난번에 치운 뒤로 새 설치 실패 기록이 없습니다(Windows 업데이트가 아직 다시 시도하지 않았거나 일시 중지됐습니다).' 'No new failed install was logged since the images were last deleted (Windows Update has not tried again yet, or is paused).') }
    }
    return $null
}
# What makes it wait for a later check, or $null. These pass by themselves: the PC started less than 15 minutes ago or
# runs on battery; Windows may be at an update right now.
function Get-UpdateYieldWait {
    $early = Get-BackgroundHold
    if ($early) { return $early }
    return (Get-UpdateActivityHold)
}
# Either of the two, the lasting reason first.
function Get-UpdateYieldHold($block) {
    $bar = Get-UpdateYieldBar $block
    if ($bar) { return $bar }
    return (Get-UpdateYieldWait)
}
# What a person can do about it: this work folder's images (yield, or the layer policy), and the layers that are not
# this work folder's. $hold: why the policy, though it covers this, does not act now.
function Get-UpdateBlockAdvice($block, [string]$hold = '') {
    $parts = @()
    # The layers left once this work folder's images are gone.
    $rest = [int]$block.Total - [int]$block.Mine
    $manual = L "'wintainer yield -Execute' 는 이 작업 폴더의 Wintainer 이미지를 목록으로 보여 주고 확인을 받은 뒤 치웁니다(업데이트·재부팅 뒤 다시 준비합니다)." "'wintainer yield -Execute' lists this work folder's Wintainer images and deletes them after your confirmation (they are prepared again after the update and restart)."
    if ([int]$block.Mine) {
        if ($rest -gt 1) {
            # Deleting this work folder's images would cost the image in use and leave the update blocked (second review
            # F5): no yield is advised, the other layers come first.
            $parts += (L "이 작업 폴더의 이미지만 치워서는 풀리지 않습니다: 치워도 레이어가 ${rest}개 남습니다. 다른 레이어가 하나 이하로 줄기 전에 yield 를 하면 지금 쓰는 이미지만 잃습니다." "Deleting this work folder's images alone does not help: $rest layers would still be left. A yield before the other layers are down to one only costs the image in use.")
        } elseif (Test-LayerPolicyCovers 'update_yield') {
            if ($hold) { $parts += (L "자동 정리가 켜져 있지만 지금은 스스로 치우지 않습니다: $hold" "The automatic cleanup is on, but nothing is deleted by itself now: $hold"); $parts += $manual }
            elseif ($block.State -eq 'blocked') { $parts += (L '자동 정리가 켜져 있어, 켜진 VM이 없을 때 이 작업 폴더의 Wintainer 이미지를 스스로 치웁니다(업데이트·재부팅 뒤 다시 준비).' 'The automatic cleanup is on: once no VM runs, this work folder''s Wintainer images are deleted by themselves (and prepared again after the update and restart).') }
            else { $parts += (L '설치 실패 기록이 아직 없어 스스로 치우지는 않습니다.' 'No failed install is on record yet, so nothing is deleted by itself.'); $parts += $manual }
        } else {
            $parts += $manual
            $parts += $(if (Test-LayerPolicy) { (L "자동 정리가 켜져 있지만 이 일은 그 뒤에 생긴 기능입니다. 'wintainer config autoclean on' 을 한 번 더 실행하면 앞으로 스스로 합니다." "The automatic cleanup is on, but this was added after you turned it on. Run 'wintainer config autoclean on' once more and it is done by itself from then on.") }
                        else { (L "'wintainer config autoclean on' 이면 앞으로 스스로 합니다." "With 'wintainer config autoclean on' it is done by itself from then on.") })
        }
    }
    # The layers that are not this work folder's matter only while they keep the update blocked.
    if ([int]$block.Others -and $rest -gt 1) {
        $parts += (L "이 작업 폴더 것이 아닌 레이어 $([int]$block.Others)개는 여기서 지울 수 없습니다. 다른 작업 폴더의 Wintainer 이미지라면 그 폴더의 실행기로 'wintainer yield -Execute' 를 실행하세요(목록: 'wintainer images'). 레이어 폴더나 레지스트리를 직접 지우지는 마세요." "The $([int]$block.Others) layer(s) that are not this work folder's cannot be deleted from here. If they are another work folder's Wintainer images, run 'wintainer yield -Execute' with that folder's launcher (list: 'wintainer images'). Never delete layer folders or registry keys by hand.")
    }
    # More than one layer of the Sandbox base's kind: none of them is Wintainer's to delete (third review b).
    if ([int]$block.Sandbox -gt 1) { $parts += (L "Windows Sandbox 기본 레이어가 $([int]$block.Sandbox)개 있습니다(보통은 하나입니다). Wintainer가 지울 수 있는 레이어가 아닙니다." "There are $([int]$block.Sandbox) Windows Sandbox base layers (normally one). They are not Wintainer's to delete.") }
    $parts += (L 'Windows Sandbox 기능과 그 기본 레이어는 그대로 두세요.' 'Leave the Windows Sandbox feature and its base layer as they are.')
    return ($parts -join ' ')
}
# Said by run before it starts a VM while such an update waits.
function Get-UpdateStartNotice($block) {
    $line = Get-UpdateBlockLine $block
    if ($block.State -eq 'cleared') { return ($line + ' ' + (L '지금 VM을 켜면 Wintainer가 이미지를 다시 만들어 그 업데이트가 또 막힙니다. 먼저 Windows 업데이트를 설치하고 재부팅한 뒤 켜는 것을 권합니다.' 'Starting a VM now makes Wintainer prepare its image again, which keeps that update out once more. Better install the Windows update and restart first.')) }
    # Ours alone are in the way: stopping the VMs lets them go. Said only then, and with the reason the policy, though
    # it covers this, will not do it by itself - the notice promises nothing that is not kept (second review F5).
    $oursAlone = [int]$block.Mine -and ([int]$block.Total - [int]$block.Mine) -le 1
    $vmLine = if ($oursAlone) { (L 'VM이 켜져 있는 동안은 이미지를 치울 수 없어 그 업데이트가 계속 실패합니다. VM을 다 쓴 뒤 끄세요.' 'While a VM runs the images cannot be deleted, so that update keeps failing. Stop the VMs when you are done.') } else { '' }
    $bar = if ($oursAlone -and $block.State -eq 'blocked' -and (Test-LayerPolicyCovers 'update_yield')) { [string](Get-UpdateYieldBar $block) } else { '' }
    return (@($line, $vmLine, (Get-UpdateBlockAdvice $block $bar)) | Where-Object { $_ }) -join ' '
}
# What prepare and the stop of the last VM do about such an update. The layer policy deletes this work folder's
# images (Invoke-Cleanup -Auto -Yield: cleanup's checks, all or nothing, the image in use last) only when all of this
# holds: the policy covers it (update_yield), the failure is in the update agent's log (blocked), an image of this
# work folder exists, and neither Get-UpdateYieldBar nor Get-UpdateYieldWait names a reason against it. Otherwise the
# person is told what to do. The caller holds the prepare lock and has checked that servicing is idle. Returns the
# line to show. $script:autoCleanNotice: whether the overview should show it - something was deleted or stopped, or a
# person has something to do; not for a wait that passes by itself (second review F9). $script:updateYielded: images
# were deleted; $script:updateYieldFailed: a delete stopped.
function Invoke-UpdateYield($block) {
    $script:autoCleanNotice = $false
    $script:updateYielded = $false
    $script:updateYieldFailed = $false
    $line = Get-UpdateBlockLine $block
    if ($block.State -eq 'cleared') { return $line }
    $mine = [int]$block.Mine
    $ready = (Test-LayerPolicyCovers 'update_yield') -and $block.State -eq 'blocked' -and $mine
    $bar = if ($ready) { [string](Get-UpdateYieldBar $block) } else { '' }
    $wait = if ($ready -and -not $bar) { [string](Get-UpdateYieldWait) } else { '' }
    $manual = L "직접 하려면 'wintainer yield -Execute'(목록을 보여 주고 확인을 받습니다)." "To do it yourself: 'wintainer yield -Execute' (it lists and asks first)."
    if (-not $ready -or $bar -or $wait) {
        $script:autoCleanNotice = -not $wait
        return ($line + ' ' + (Get-UpdateBlockAdvice $block $(if ($bar) { $bar } else { $wait }))).Trim()
    }
    # What is deleted is listed by the cleanup itself, after it has looked at the VMs: nothing is announced before.
    # The cleanup records the yield under the update named here, before its first delete.
    $script:autoCleanResult = $null
    $script:updateYieldTarget = [string]$block.Target
    $failure = ''
    try { Invoke-Cleanup -Auto -Yield } catch { $failure = $_.Exception.Message } finally { $script:updateYieldTarget = '' }
    $r = $script:autoCleanResult
    $n = if ($r) { @($r.deleted).Count } else { 0 }
    if ($n) { $script:updateYielded = $true }
    if ($failure) {
        $script:autoCleanNotice = $true
        $script:updateYieldFailed = $true
        return (L "Windows 업데이트를 위한 이미지 정리가 멈췄습니다: $failure" "Deleting the images for the Windows update stopped: $failure")
    }
    if (-not $r) { return $line }
    switch ([string]$r.reason) {
        'vm_running' { return ($line + ' ' + (L '켜진 VM이 있어 Wintainer 이미지는 VM을 모두 끈 뒤 치웁니다.' 'VMs are running, so the Wintainer images are deleted once every VM is stopped.')) }
        'sandbox' { return ($line + ' ' + (L '사용자 Windows Sandbox가 실행 중이라 Wintainer 이미지는 다음 확인 때 치웁니다.' 'The user''s Windows Sandbox runs, so the Wintainer images are deleted at a later check.')) }
        'state_unreadable' { return ($line + ' ' + (L '이 PC의 상태(이미지 계획이나 레이어 목록)를 읽지 못해 이번에는 스스로 치우지 않았습니다. 다음 확인 때 다시 봅니다.' 'The state of this PC (the image plan or the layer list) could not be read, so nothing was deleted by itself this time. It is looked at again at the next check.')) }
        'not_covered' { $script:autoCleanNotice = $true; return ($line + ' ' + (Get-UpdateBlockAdvice $block)).Trim() }
        'kept_vms' {
            # A kept VM's disk hangs on this work folder's image: the image cannot go while the kept VM exists, and
            # deleting a kept VM is a person's decision (what is in it is lost).
            $script:autoCleanNotice = $true
            return ($line + ' ' + (L "보관 VM($(@($r.kept) -join ', '))이 이 작업 폴더의 이미지에 묶여 있어 스스로 치우지 않았습니다. 업데이트가 설치되려면 보관 VM을 지워야 합니다('$frontEnd rm <이름>': 그 VM 안의 파일과 설치한 프로그램이 사라집니다). 그 뒤 '$frontEnd yield -Execute'." "Nothing was deleted by itself: the kept VM(s) $(@($r.kept) -join ', ') are bound to this work folder's image. For the update to install, the kept VMs have to be deleted ('$frontEnd rm <NAME>': the files and programs in that VM are lost), then '$frontEnd yield -Execute'."))
        }
        'not_all_deletable' {
            $script:autoCleanNotice = $true
            # A layer of ours that cannot be deleted here at all: a yield by hand would not help either.
            $unlisted = [int]$r.unlisted -and -not $r.trial_needed
            $why = if ($r.trial_needed -and [string]$r.trial_reason -eq 'command') { (L "이 Windows 빌드에서 레이어 삭제는 아직 시험 단계인데 시험 단계 동의가 꺼져 있습니다('wintainer config trial on' 으로 켜면 포함됩니다)." "On this Windows build deleting a layer is still a trial, and the trial consent is off (turn it on with 'wintainer config trial on' to include it).") }
                   elseif ($r.trial_needed) { (L "이 Windows 빌드에서 레이어 삭제는 아직 시험 단계인데 자동 정리를 --trial 없이 켰습니다('wintainer config autoclean on --trial' 로 다시 켜면 포함됩니다)." "On this Windows build deleting a layer is still a trial, and the automatic cleanup was turned on without --trial (turn it on again with 'wintainer config autoclean on --trial' to include it).") }
                   elseif ($unlisted) { (L "이 작업 폴더의 기록에 있는 레이어 $([int]$r.unlisted)개가 지울 수 있는 목록에 없어(폴더 없이 등록만 남은 레이어 등), 나머지만 치워서는 업데이트가 계속 막힙니다. 'wintainer cleanup' 으로 상태를 확인하세요." "$([int]$r.unlisted) layer(s) in this work folder's records are not among those that can be deleted (for example a layer whose folder is gone while its registration is left), so deleting the rest would leave the update blocked. See the state with 'wintainer cleanup'.") }
                   elseif ([int]$r.left) { (L "이 작업 폴더에 스스로 지우지 않는 이미지 $([int]$r.left)개(준비가 끊기거나 실패한 이미지, 출처 기록 없는 옛 이미지, 삭제 확인이 남은 이미지)가 있어, 나머지만 치워서는 업데이트가 계속 막힙니다." "This work folder holds $([int]$r.left) image(s) that are never deleted by themselves (interrupted or failed, old without a recorded origin, or with a delete still to be confirmed), so deleting the rest would leave the update blocked.") }
                   else { (L "레이어 $([int]$r.deferred)개를 지금은 지울 수 없습니다(끝난 VM의 디스크가 남았거나 서비스가 거부)." "$([int]$r.deferred) layer(s) cannot be deleted now (an ended VM's disk is left, or the service refuses).") }
            return ($line + ' ' + (L "스스로 치우지 않았습니다: $why" "Nothing was deleted by itself: $why") + $(if ($unlisted) { '' } else { ' ' + $manual }))
        }
    }
    # Shown when something went; layers left because Windows got busy are a wait.
    $script:autoCleanNotice = [bool]$n
    $parts = @()
    if ($n) { $parts += (L "Windows 업데이트가 설치될 수 있게 Wintainer 이미지 ${n}개를 치웠습니다(기록: $($r.record))." "Deleted $n Wintainer image(s) so that the Windows update can install (record: $($r.record)).") }
    if ([int]$r.deferred) { $parts += (L "레이어 $([int]$r.deferred)개는 치우는 도중 Windows가 업데이트를 다루기 시작했거나 서비스 상태를 읽지 못해 남겼습니다. 다음 확인 때 다시 봅니다." "$([int]$r.deferred) layer(s) were left because Windows started working on an update meanwhile, or the service state could not be read. They are looked at again at the next check.") }
    $after = try { Get-UpdateBlock } catch { $null }
    if ($after) { $parts += (Get-UpdateBlockLine $after); if ($after.State -ne 'cleared') { $parts += (Get-UpdateBlockAdvice $after) } }
    if (-not $parts.Count) { return $line }
    return ($parts -join ' ')
}
# Deletes a folder Wintainer made: only the expected entries (directories matching $dirs, files matching
# $files) and no links anywhere (Windows PowerShell's recursive delete follows junctions). The folder
# is renamed first, which fails while anything inside is open, so a half-deleted folder never stays
# under its own name.
function Remove-OwnedFolder([string]$path, [string]$dirs, [string]$files) {
    if (-not (Test-Path -LiteralPath $path)) { return }
    $full = [IO.Path]::GetFullPath($path).TrimEnd('\')
    if ($full.Length -le 3) { throw (L "드라이브 루트는 지우지 않습니다: $full" "A drive root is never deleted: $full") }
    if ((Get-Item -LiteralPath $full -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw (L "링크 폴더는 지우지 않습니다: $full" "A linked folder is never deleted: $full") }
    $odd = @(Get-ChildItem -LiteralPath $full -Force | Where-Object {
        if ($_.PSIsContainer) { -not $dirs -or $_.Name -notmatch $dirs } else { $_.Name -notmatch $files } })
    if ($odd.Count) { throw (L "Wintainer가 만들지 않은 항목이 있어 지우지 않습니다($full): $(($odd | Select-Object -First 5).Name -join ', ')" "Not deleted: $full holds items Wintainer did not make: $(($odd | Select-Object -First 5).Name -join ', ')") }
    $links = @(Get-ChildItem -LiteralPath $full -Recurse -Force -Attributes ReparsePoint)
    if ($links.Count) { throw (L "폴더 안에 링크가 있어 지우지 않습니다: $($links[0].FullName)" "Not deleted: the folder holds a link: $($links[0].FullName)") }
    $moved = '{0}.removing-{1:yyyyMMddHHmmss}' -f $full, (Get-Date)
    for ($i = 1; ; $i++) {
        try { [IO.Directory]::Move($full, $moved); break }
        catch { if ($i -ge 10) { throw (L "폴더가 사용 중이라 지우지 않았습니다($full): $($_.Exception.Message)" "Not deleted, the folder is in use (${full}): $($_.Exception.Message)") }; Start-Sleep -Seconds 1 }
    }
    Get-ChildItem -LiteralPath $moved -Recurse -Force -File | Where-Object IsReadOnly | ForEach-Object { $_.IsReadOnly = $false }
    try { [IO.Directory]::Delete($moved, $true) }
    catch { throw (L "이름을 바꾼 폴더를 다 지우지 못했습니다. 직접 지우세요: $moved ($($_.Exception.Message))" "Could not delete all of the renamed folder. Delete it yourself: $moved ($($_.Exception.Message))") }
}

# The one-time answer on dead workspaces' disks (Resolve-StaleDisks); setting it deletes nothing by itself.
if ($AutoDelete) { Set-DiskPolicy $AutoDelete 'option' ([bool]$Trial) }
# The layer policy (config autoclean on|off); setting it deletes nothing by itself.
if ($AutoClean) { Set-LayerPolicy $AutoClean 'option' ([bool]$Trial) }
# The ranges the two ways accept, refused here before anything starts: the virtual monitor 640x480..7680x4320 with an
# even width (src/guest/WintainerDisplay/display_modes.hpp), the RDP takeover 640x480..3840x2160 (workspace_viewer.hpp).
if ($Resolution) {
    $parts = $Resolution -split 'x'
    $maxW, $maxH = if ($ResolutionVia -eq 'rdp') { 3840, 2160 } else { 7680, 4320 }
    if ([int]$parts[0] -lt 640 -or [int]$parts[0] -gt $maxW -or [int]$parts[1] -lt 480 -or [int]$parts[1] -gt $maxH -or
        ($ResolutionVia -ne 'rdp' -and [int]$parts[0] % 2 -ne 0)) {
        throw (L "-Resolution 은 640x480 에서 ${maxW}x${maxH} 사이여야 합니다(가로는 짝수, 예: 1920x1080)." "--resolution (-Resolution) must be between 640x480 and ${maxW}x${maxH} (even width, for example 1920x1080).")
    }
    if ($Command -notin 'start', 'desktop', 'resolution') { throw (L "-Resolution 은 start(run), desktop, resolution 에서만 씁니다." "--resolution (-Resolution) is for run (start), desktop and resolution only.") }
    if ($Command -eq 'resolution' -and $ResolutionVia -eq 'rdp') { throw (L "resolution 명령은 VM 안 가상 모니터로만 바꿉니다(-ResolutionVia rdp 는 start/desktop 에서)." "The resolution command uses the VM's virtual monitor only (-ResolutionVia rdp is for start/desktop).") }
}
if ($Command -eq 'resolution' -and -not $Resolution) { throw (L "resolution 에는 -Resolution WxH 가 필요합니다(예: wintainer resolution <VM> 1920x1080)." "resolution needs -Resolution WxH (for example wintainer resolution <VM> 1920x1080).") }
if ($WaitDesktop -and $Command -ne 'start') { throw (L "--wait-desktop (-WaitDesktop) 은 run(start) 에서만 씁니다." "--wait-desktop (-WaitDesktop) is for run (start) only.") }
if ($WaitDesktop -and ($NoDesktop -or $Program)) { throw (L "--wait-desktop 은 바탕화면을 만들지 않는 시작(--no-desktop, --program)과 함께 쓸 수 없습니다." "--wait-desktop does not go with a start that makes no desktop (--no-desktop, --program).") }

# qualify (D-20261030-02) as a function: the qualify command runs it, and since D-20261103-01 start runs it
# itself, under the same -Trial consent, when this PC, Windows build or package is not qualified yet.
# One at a time per work folder: the hub can start a second start while the first one still qualifies.
# The lock qualify, prepare (both its steps) and the layer policy's delete hold; $null while another process holds it.
function Open-QualifyLock {
    try { return [IO.File]::Open((Join-Path $logDir 'qualify-lock'), [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None) }
    catch { return $null }
}
function Invoke-Qualify([switch]$FromStart, [bool]$WantDesktop = $true) {
    $lock = Open-QualifyLock
    if (-not $lock -and $FromStart) {
        # A prepare (the overview's background check, 2026-11-13) took the lock after start looked: start waits for it
        # and looks again, as it would have had it come first.
        Wait-PrepareLock
        if (-not (Get-QualifyNeed -WantDesktop $WantDesktop)) { return }
        $lock = Open-QualifyLock
    }
    if (-not $lock) { throw (L '다른 자격 검증(qualify)이 이 작업 폴더에서 진행 중입니다. 끝난 뒤 다시 하세요.' 'Another qualify runs in this work folder. Try again when it is done.') }
    try {
        # With -Trial it prepares this build's image: refused first when that could only end at the image limit.
        if ($Trial) { $limitHold = Get-ImageLimitHold; if ($limitHold) { throw $limitHold } }
        Invoke-QualifyCore -FromStart:$FromStart
    } finally { $lock.Dispose() }
}
# start waits here while a prepare or a qualify holds the lock (the overview runs prepare by itself after a Windows
# update), so it neither qualifies twice nor starts a VM beside a layer delete. Up to its own time limit.
# -Hold: returns the lock, open, for the caller to release.
function Wait-PrepareLock([int]$Minutes = $TimeoutMinutes, [switch]$Hold) {
    $deadline = (Get-Date).AddMinutes($Minutes)
    $said = $false
    for (;;) {
        $lock = Open-QualifyLock
        if ($lock) {
            if ($Hold) { return $lock }
            $lock.Dispose()
            return
        }
        if (-not $said) {
            Say (L 'Windows 업데이트 반영(이 PC 재검증 또는 옛 레이어 정리)이 진행 중이라 끝날 때까지 기다립니다(보통 5~15분).' 'Applying a Windows update (checking this PC again, or deleting old layers) is in progress, so this waits until it ends (usually 5 to 15 minutes).')
            $said = $true
        }
        if ((Get-Date) -ge $deadline) { throw (L "$Minutes 분을 기다려도 다른 준비·검증(prepare, qualify)이 끝나지 않았습니다. 모아 보기 창의 상태나 실행기 기록($logDir)을 확인하세요." "Another preparation or check (prepare, qualify) did not end within $Minutes minutes. See the overview's status line or the launcher records ($logDir).") }
        Start-Sleep -Seconds 5
    }
}
# The self-test's VM is the product's own. It is never the kept VM that the start which brought the check here
# asked for, and it does not carry that kept VM's name (lab 2026-12-10: the check's VM took --keep-as, so the kept
# VM existed - stopped, on the check's disk - before the start it was meant for, and that start was refused; with
# --resume the check would have run on the person's disk). A plain start's name goes to the check's VM as before.
# What the start asked for is back when this returns.
function Start-SelfTestWorkspace {
    $askedKeep = $script:keepAs; $askedResume = $script:resumeKept
    $script:keepAs = $null; $script:resumeKept = $null
    try {
        if ($askedKeep -or $askedResume) { $Name = '' }
        return (Start-Workspace -KeepStaleDisks)
    } finally { $script:keepAs = $askedKeep; $script:resumeKept = $askedResume }
}
# -NoDesktop is the person's choice for this run, also when start qualifies: no hidden logon then (host-safety
# review 2026-11-03). A later start that does want the desktop finds it unverified and qualifies again.
function Invoke-QualifyCore([switch]$FromStart) {
    $skipDesktop = [bool]$NoDesktop
    # The self-test VM is never a kernel debug VM, also when run --kd is what started this check: a debug VM boots
    # slower, would get the kd window and changes host-wide timeouts while it exists (review 2026-11-17). Local to
    # this function and what it calls; the start that follows still sees the person's -KernelDebug.
    $KernelDebug = $false
    # D-20261030-02: makes this PC and Windows build usable. Observes it, writes a local trial record for
    # this package, runs one self-test and keeps the result. Without -Trial it only says what it would do.
    # Not beside the user's Sandbox, nor while CmService prepares a template (the Sandbox starting after an
    # update), nor when the compute systems cannot be listed. Checked again right before the self-test starts.
    $sandbox = Assert-SandboxClear
    $osId = Get-OsId
    Say (L "이 PC를 점검합니다($osId)." "Checking this PC ($osId).")
    $plan = Get-Plan
    if (@($plan.blockers | Where-Object { $_.code -in $hardBlockers }).Count) { throw (Get-PlanAdvice $plan) }
    $needProfile = @($plan.blockers | Where-Object { $_.code -in $profileCodes }).Count -gt 0
    $needContract = -not (Test-ScopeFits $plan)
    Write-Host ((L "  관측 프로파일: {0} ({1}, {2})" "  Observation profile: {0} ({1}, {2})") -f $plan.profile.id, $plan.profile.status, $(if ($plan.profile.source) { $plan.profile.source } else { '-' }))
    Write-Host ((L "  실행 계약: {0} ({1}, 이 묶음과 맞음 {2})" "  Run contract: {0} ({1}, fits this package: {2})") -f $plan.contract.id, $(if ($plan.contract.source) { $plan.contract.source } else { (L '없음' 'none') }), (-not $needContract))
    if ($plan.profile.shadowed_shipped -or $plan.contract.shadowed_shipped) {
        Write-Host (L "  이 PC의 로컬 기록이 이 묶음의 배포 기록을 가리고 있습니다. 배포 기록을 쓰려면 $localProfiles 와 $localContracts 의 이 빌드 파일을 치우세요." "  This PC's local records hide the records shipped in this package. To use the shipped ones, move this build's files out of $localProfiles and $localContracts.")
    }
    $todo = @()
    if ($needProfile) { $todo += (L "이 PC 관측 프로파일 작성($localProfiles)" "write this PC's observation profile ($localProfiles)") }
    if ($needContract) { $todo += (L "이 PC·빌드용 로컬 시험 계약 작성($localContracts, 묶음 버전과 무관)" "write a local trial contract for this PC and build ($localContracts, any package version)") }
    $todo += (L '자체 시험(켜기·AI 연결·앱 캡처' 'self-test (start, AI connection, app capture') + $(if (-not $skipDesktop) { (L '·바탕화면 확인(3분 30초 또는 12분)' ', desktop check (3 min 30 s or 12 min)') } else { '' }) + (L '·끄기)' ', stop)')
    Say ((L '할 일: ' 'To do: ') + ($todo -join ' -> '))
    if (-not $Trial) { Say (L '검증되지 않은 빌드의 시험(trial) 실행이라 -Trial 이 있어야 진행합니다: qualify -Trial' 'This is a trial run on an unchecked build, so it goes on only with -Trial: qualify -Trial'); return }
    if ($FromStart -and $needProfile) {
        # A Windows update may still be settling (servicing after the restart, I-113, I-120): an observation taken
        # mid-way would become a profile and a layer of its own. Two reads a minute apart must agree first.
        Say (L '새 Windows 구성을 관측하기 전에 1분 동안 구성이 그대로인지 봅니다(업데이트가 마무리 중인지 확인).' 'Before observing the new Windows setup, checking for a minute that it stays the same (an update may still be finishing).')
        Start-Sleep -Seconds 60
        $again = Get-Plan
        if ($again.host_fingerprint -ne $plan.host_fingerprint -or @($again.blockers | Where-Object { $_.code -in $hardBlockers }).Count) {
            throw (L 'Windows 구성이 아직 바뀌는 중입니다(업데이트 마무리 중으로 보입니다). 몇 분 뒤 다시 start -Trial 하세요.' 'The Windows setup is still changing (an update seems to be finishing). Run again in a few minutes.')
        }
    }
    $stamp = '{0:yyyyMMdd-HHmmss}' -f (Get-Date)
    # The previous result stops counting before anything changes, and stays as history.
    $previous = Join-Path $localQualifications "$osId.json"
    if (Test-Path -LiteralPath $previous) { Rename-Item -LiteralPath $previous -NewName "$osId.replaced-$stamp.old" }
    if ($needProfile) {
        New-Item -ItemType Directory -Force -Path $localProfiles | Out-Null
        $old = Join-Path $localProfiles "$osId.json"
        if (Test-Path -LiteralPath $old) { Rename-Item -LiteralPath $old -NewName "$osId.replaced-$stamp.old" }
        $mismatched = @($plan.file_checks | Where-Object { -not $_.matches } | ForEach-Object { "$($_.group)/$($_.name)" })
        if ($mismatched.Count) { Write-Host (L "  배포 프로파일과 다른 파일: $($mismatched -join ', ')" "  Files that differ from the shipped profile: $($mismatched -join ', ')") }
        if (@($plan.blockers | Where-Object code -eq 'environment_drift').Count) { Write-Host (L '  배포 프로파일과 다른 환경: 설치된 패키지·언어·UI 언어 중 일부' '  Setup that differs from the shipped profile: some installed packages, languages or UI languages') }
        $refresh = @('profile', 'refresh', '--profiles', $localProfiles)
        # Same build as a shipped profile: keep its recipe and servicing stack, as the lab used.
        $shipped = try { Get-Content -LiteralPath (Join-Path $exeDir "profiles\$osId.json") -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
        if ($shipped) { $refresh += @('--recipe', $shipped.recipe.component, '--servicing-stack', $shipped.servicing_stack.component) }
        $r = Invoke-Dbictl $refresh
        if ($shipped -and $r.Json -and $r.Json.error.code -eq 'component_not_found') {
            Write-Host (L '  배포 프로파일의 레시피·servicing stack이 이 PC에 없어 이 PC의 선택 규칙을 씁니다.' "  This PC lacks the shipped profile's recipe or servicing stack, so this PC's own selection rule is used.")
            $r = Invoke-Dbictl @('profile', 'refresh', '--profiles', $localProfiles)
        }
        if (-not $r.Json -or $r.Json.status -ne 'created') { throw (L "이 PC 관측(profile refresh)에 실패했습니다: $($r.Text.Trim().Substring(0, [Math]::Min(300, $r.Text.Trim().Length)))" "Observing this PC (profile refresh) failed: $($r.Text.Trim().Substring(0, [Math]::Min(300, $r.Text.Trim().Length)))") }
        Say (L "관측 프로파일을 만들었습니다: $($r.Json.path)" "Observation profile written: $($r.Json.path)")
        $plan = Get-Plan
        $needContract = -not (Test-ScopeFits $plan)
    }
    if ($plan.profile.status -ne 'observation_match') { throw (L "관측 프로파일이 이 PC와 맞지 않습니다: $($plan.profile.status) / $((@($plan.blockers | ForEach-Object { $_.code })) -join ', ')" "The observation profile does not match this PC: $($plan.profile.status) / $((@($plan.blockers | ForEach-Object { $_.code })) -join ', ')") }
    if ($needContract) {
        New-Item -ItemType Directory -Force -Path $localContracts | Out-Null
        $path = Join-Path $localContracts "$osId.json"
        if (Test-Path -LiteralPath $path) { Rename-Item -LiteralPath $path -NewName "$osId.replaced-$stamp.old" }
        $contract = [ordered]@{
            kind = 'dbi.contract-local-trial'; schema_version = 1; local = $true
            profile_id = $plan.profile.id; execution_supported = $true
            build_contract = [ordered]@{ status = 'trial' }; boot_contract = [ordered]@{ status = 'trial' }
            guest_session_contract = [ordered]@{ status = 'trial' }
            # Scope v4 (D-20261103-01): approves this build for any version of the package; the self-test below and
            # the record name what was run (payload, automation inputs).
            execution_scope = [ordered]@{ version = 4; viewer_listener = $true; host_execution_context = 'administrator_high' }
            trial = [ordered]@{ decision = 'D-20261030-02'; consent = 'wintainer.ps1 qualify -Trial'; created_at = (Get-Date).ToString('o')
                host_fingerprint = $plan.host_fingerprint }
            review_status = 'LOCAL QUALIFICATION RECORD: written on this PC for this Windows build (any package version, scope v4); a trial, never a verified contract.'
        }
        [IO.File]::WriteAllText($path, ($contract | ConvertTo-Json -Depth 6), (New-Object Text.UTF8Encoding($false)))
        Say (L "이 묶음용 로컬 시험 계약을 만들었습니다: $path" "Local trial contract for this package written: $path")
        $plan = Get-Plan
        if (-not (Test-ScopeFits $plan) -or -not ($plan.can_execute -or $plan.trial.eligible)) {
            throw (L "로컬 계약이 적용되지 않습니다: $((@($plan.blockers | ForEach-Object { $_.code })) -join ', ')" "The local contract does not apply: $((@($plan.blockers | ForEach-Object { $_.code })) -join ', ')")
        }
    }
    # The self-test, recorded whatever its result.
    $contractPath = Join-Path $localContracts "$osId.json"
    $record = [ordered]@{ kind = 'wintainer.qualification'; schema_version = 1; os = $osId; started_at = (Get-Date).ToString('o')
        package = $exeDir; profile = [ordered]@{ id = $plan.profile.id; source = $plan.profile.source }
        contract = [ordered]@{ id = $plan.contract.id; source = $plan.contract.source }
        contract_sha256 = (Get-FileSha256 $contractPath); profile_sha256 = (Get-FileSha256 (Join-Path $localProfiles "$osId.json"))
        image_key = $plan.image_key
        payload_sha256 = $plan.payload_sha256; automation_inputs_sha256 = $plan.automation_scope_viewer_sha256
        platform = Get-PlatformSnapshot
        # What the Sandbox check saw at the start (processes, Sandbox/CmService VMs, other HCS owners): a platform
        # update that renamed the Sandbox's owner and processes shows up here as a new owner.
        sandbox_presence = $sandbox.Raw
        steps = [ordered]@{}; result = 'failed' }
    $wid = $null
    try {
        # The entry check is a minute or more old by now (stability wait, observation).
        $null = Assert-SandboxClear
        $ws = Start-SelfTestWorkspace
        $wid = $ws.Id
        $record.workspace = $wid
        $record.steps.start = [ordered]@{ ok = $true; running_seconds = $ws.RunningSeconds; agent_seconds = $ws.AgentSeconds; boot_step = [string]$ws.Reply.boot.step }
        $label = 'qualify' + (Get-Date -Format 'HHmmss')
        $run = Control $wid @{ cmd = 'run'; exe = "C:\Windows\DBI\bin\GuiProbe.exe --instance $label --seconds 600 --size 520x380" } 'qualify-run'
        $target = $null
        for ($i = 0; $i -lt 30 -and -not $target; $i++) {
            Start-Sleep -Seconds 1
            $w = Control $wid @{ cmd = 'windows' } 'qualify-windows'
            $m = @($w.reply.windows | Where-Object { $_.class -eq 'DbiGuiProbeWindow' -and $_.title -eq "GuiProbe [$label]" })
            if ($m.Count -eq 1) { $target = @{ hwnd = [uint64]$m[0].hwnd; pid = [uint32]$m[0].pid } }
        }
        if (-not $target) { throw (L '시험 앱 창이 나타나지 않았습니다.' 'The test app window did not appear.') }
        $shot = Control $wid (@{ cmd = 'capture' } + $target) 'qualify-capture'
        $frame = if ($shot.frame -and (Test-Path -LiteralPath $shot.frame)) { Get-Item -LiteralPath $shot.frame } else { $null }
        if (-not $frame -or $frame.Length -le 0) { throw (L "앱 화면 캡처가 비었습니다: $($shot | ConvertTo-Json -Compress -Depth 4)" "The app screen capture is empty: $($shot | ConvertTo-Json -Compress -Depth 4)") }
        $png = Join-Path $logDir "qualify-$osId-$stamp.png"
        Copy-Item -LiteralPath $frame.FullName -Destination $png
        $record.steps.app = [ordered]@{ ok = $true; run_acknowledged = [bool]$run.acknowledged; capture_bytes = $frame.Length; capture = $png }
        # The logged-on desktop is tested by default (gap #1, 2026-11-02): it is what start does by default and
        # the part that rests on the viewer client and the guest's OOBE pin, which an update can break while
        # start/app/stop still pass. A failure here is recorded, not fatal: start then uses the app-window view.
        if ($skipDesktop) { $record.steps.desktop = [ordered]@{ ok = $null; skipped = $true; reason = 'no_desktop_option' } }
        elseif (@(Get-Process -Name 'WindowsSandboxClient' -ErrorAction SilentlyContinue).Count) {
            # The entry check above can be up to an hour old (image preparation); qualify has started no
            # client of its own yet, so one running now is someone else's (host-safety review 2026-11-02).
            $record.steps.desktop = [ordered]@{ ok = $null; skipped = $true; reason = 'sandbox_client_running' }
        } else {
            $d = $null
            $desktopError = $null
            # -AcceptUnverifiedPart: this is the check itself; the hold below is what the VM's acceptance rests on.
            try { $d = Start-Desktop $wid -Wait -AcceptUnverifiedPart } catch { $desktopError = $_.Exception.Message }
            if ($d -and $d.skipped) {
                $record.steps.desktop = [ordered]@{ ok = $null; skipped = $true; reason = [string]$d.skipped }
            } else {
                # dbictl reports some refusals as a string error (credential_audit_risk, viewer_busy) and
                # others as {code, message}; both are kept.
                $reason = if ($desktopError) { $desktopError } elseif ($d -and $d.error -is [string]) { $d.error } elseif ($d -and $d.error) { [string]$d.error.code }
                    elseif ($d -and $d.hidden_logon_incomplete) { 'hidden_logon_incomplete' }
                    elseif ($d -and $d.console_detach_incomplete) { 'console_detach_incomplete' + $(if ($d.session_detach.error) { ": $($d.session_detach.error)" } else { '' }) }
                    else { $null }
                $record.steps.desktop = [ordered]@{ ok = [bool]($d -and $d.console_attached -and -not $d.hidden_logon_incomplete -and -not $d.already_logged_on)
                    elapsed_ms = $(if ($d) { $d.elapsed_ms } else { $null })
                    error = $reason
                    # Whether the guest let the viewer sign in (the OOBE pin passed) apart from the console move after it.
                    logon = $(if ($d -and $d.logon) { [ordered]@{ ready = $d.logon.ready; reason = $d.logon.reason; session = $d.logon.session
                        # The self logon (-DesktopVia self): the guest's own error and whether its autologon was fully undone.
                        method = $d.method; error = $d.logon.error; win32 = $d.logon.win32; cleanup_incomplete = $d.cleanup_incomplete
                        claim_held_uncertain = $d.claim_held_uncertain } } else { $null })
                    client_end = $(if ($d) { $d.client_end } else { $null })
                    command_line_audited = $(if ($d) { $d.command_line_audited } else { $null })
                    report = $(if ($d) { $d.report_file } else { $null }) }
                # Why, in the guest's words: listener, user-OOBE switch and the OOBE-monitor step (a 1306 at
                # build_pin or dll_hash means this Windows build needs a new pin, platform-dependencies.md §6).
                # Asked up to three times: right after the logon the agent may be moving to the new session, and an
                # answer that never comes makes the hold below the long one (Get-DesktopHoldSeconds).
                $i = $null
                for ($try = 0; $try -lt 3 -and -not ($i -and $i.reply.viewer_preparation); $try++) {
                    if ($try) { Start-Sleep -Seconds 3 }
                    try { $i = Control $wid @{ cmd = 'info' } 'qualify-info' } catch { $i = $null }
                }
                if ($i -and $i.reply.viewer_preparation) { $record.steps.desktop.viewer_preparation = $i.reply.viewer_preparation }
                if ($record.steps.desktop.ok) {
                    $holdSeconds = Get-DesktopHoldSeconds $record.steps.desktop.viewer_preparation
                    if ($holdSeconds -gt 210) {
                        Say (L "바탕화면이 기대는 Windows 구성요소(oobe\UserOOBE.dll 또는 빌드 계열)가 이 Wintainer 판이 확인해 둔 것이 아닙니다(Windows 업데이트로 바뀐 경우). 진짜 바탕화면을 $([int]($holdSeconds / 60))분 유지하며 VM이 다시 시작되지 않는지 이 PC에서 직접 봅니다. 통과하면 바탕화면을 그대로 씁니다." "The Windows part the desktop depends on (oobe\UserOOBE.dll, or the build family) is not one this Wintainer version has checked (a Windows update changed it). Holding the logged-on desktop for $([int]($holdSeconds / 60)) minutes to see on this PC that the VM does not restart. If it passes, the desktop is used as before.")
                    } else {
                        Say (L '진짜 바탕화면을 3.5분 유지하며 VM이 다시 시작되지 않는지 봅니다(이 빌드의 OOBE 감시 확인).' "Holding the logged-on desktop for 3.5 minutes to see that the VM does not restart (this build's OOBE monitor check).")
                    }
                    $hold = Test-DesktopHold $wid $(if ($i) { $i.reply } else { $null }) $holdSeconds
                    if (-not $hold.ok -and $hold.reason -eq 'agent_unreachable') {
                        # A guest that restarted ends the VM (HCS); the agent stops answering a little before the
                        # workspace leaves Running (I-66: about 25 s from the restart request to the reset).
                        for ($k = 0; $k -lt 8; $k++) {
                            $s = Get-State $wid
                            if ($s -and $s.state -ne 'Running') { $hold.reason = 'guest_stopped'; $hold.workspace_state = [string]$s.state; break }
                            Start-Sleep -Seconds 5
                        }
                    }
                    $record.steps.desktop.hold = $hold
                    if (-not $hold.ok) { $record.steps.desktop.ok = $false; $record.steps.desktop.error = $hold.reason }
                }
            }
        }
        # Only a VM the hold saw end by itself (guest_stopped) is cleaned up like a stopped one: the desktop failure
        # is the finding, and start then uses the app-window view (D-20261102-03). Any other end must stop normally.
        $ended = [bool]($record.steps.desktop.hold -and $record.steps.desktop.hold.reason -eq 'guest_stopped')
        $stopped = Stop-Workspace $wid -AcceptEnded:$ended
        $final = $script:lastStopState
        $wid = $null
        $record.steps.stop = [ordered]@{ ok = $stopped; accepted_ended = $ended
            state = $(if ($final) { [string]$final.state } else { $null }); cleanup_confirmed = $(if ($final) { [bool]$final.cleanup_confirmed } else { $null }) }
        if (-not $stopped) { throw (L '끄기 뒤 정리가 확인되지 않았습니다.' 'The cleanup after the stop was not confirmed.') }
        $record.result = 'passed'
    } catch {
        $record.error = $_.Exception.Message
        if ($wid) { try { $null = Stop-Workspace $wid } catch {} }
    } finally {
        $record.finished_at = (Get-Date).ToString('o')
        New-Item -ItemType Directory -Force -Path $localQualifications | Out-Null
        [IO.File]::WriteAllText((Join-Path $localQualifications "$osId.json"), ($record | ConvertTo-Json -Depth 6), (New-Object Text.UTF8Encoding($false)))
    }
    $qualificationFile = Join-Path $localQualifications "$osId.json"
    if ($record.result -ne 'passed') { throw (L "자체 시험 실패: $($record.error) (기록: $qualificationFile)" "The self-test failed: $($record.error) (record: $qualificationFile)") }
    Say (L "자격 검증 통과($osId). 이제 start -Trial 로 쓸 수 있습니다. 기록: $qualificationFile" "Qualified ($osId). run (start -Trial) can be used now. Record: $qualificationFile")
    if ($record.steps.desktop.ok -eq $false) {
        Say (((L '진짜 바탕화면은 이 빌드에서 되지 않았습니다{0}. start 는 "AI 창 보기"로 씁니다.' 'The logged-on desktop did not work on this build{0}. run uses the "AI window view".') -f $(if ($record.steps.desktop.error) { "($($record.steps.desktop.error))" } else { '' })) + (Get-DesktopRefusalHint $record.steps.desktop))
    }
}
# The layer policy's delete (Invoke-Cleanup -Auto) for prepare and the stop of the last VM. Never fails its caller:
# returns one line for the person ('' when there was nothing to do) and sets $script:autoCleanNotice when it deleted
# something or stopped. With the policy off it only names the old layers. What it may delete is first narrowed from the
# work folder alone (Get-AutoCleanCandidates), so an old image it never deletes does not start the broker every 30 min.
function Invoke-AutoClean($plan) {
    $script:autoCleanNotice = $false
    $inUse = Get-InUseImage $plan
    $old = @(Get-OldImageKeys $inUse)
    # An old image a kept VM was made on stays while that VM exists: it is no old layer to delete or to tell about.
    $pins = Get-KeptPins
    $old = @($old | Where-Object { -not (Test-KeptPinned $pins $_) })
    if (-not $old.Count) { return '' }
    $c = Get-AutoCleanCandidates $plan $old
    if (-not (Test-LayerPolicy)) {
        # Autoclean is suggested only for what it would take (L0 2026-11-13: the old image there predates the origin
        # records, so 'autoclean on' would never delete it).
        return (L "옛 레이어 $($old.Count)개(다른 Windows 빌드용이거나 같은 빌드의 옛 이미지, 하나에 수 GB)가 남아 있습니다. 'wintainer cleanup -Execute' 로 지울 수 있습니다." "$($old.Count) old layer(s) are left (another Windows build's, or old images of this build; a few GB each). 'wintainer cleanup -Execute' deletes them.") +
            $(if ($c.Candidates.Count) { (L " 'wintainer config autoclean on' 이면 그중 $($c.Candidates.Count)개는 VM을 모두 끈 뒤 스스로 지웁니다." " With 'wintainer config autoclean on', $($c.Candidates.Count) of them go by themselves once every VM is stopped.") }
              else { (L ' (Windows 업데이트 전후 출처 기록이 없어 자동 정리 대상은 아닙니다.)' ' (They have no recorded update origin, so the automatic cleanup does not take them.)') })
    }
    $leftLine = if ($c.Left) { (L "같은 빌드의 옛 이미지 $($c.Left)개는 묶음을 바꿔 남았거나 출처 기록이 없어 자동으로 지우지 않습니다('wintainer cleanup -Execute' 로)." "$($c.Left) old image(s) of this build were left by a package change or have no recorded origin, so they are not deleted by themselves (use 'wintainer cleanup -Execute').") } else { '' }
    if (-not $c.Candidates.Count) { return $leftLine }
    Say (L "옛 레이어 $($c.Candidates.Count)개를 지웁니다(자동 정리 설정, 레이어마다 1~3분)." "Deleting $($c.Candidates.Count) old layer(s) (automatic cleanup; 1 to 3 minutes each).")
    $script:autoCleanResult = $null
    $failure = ''
    try { Invoke-Cleanup -Auto } catch { $failure = $_.Exception.Message }
    $r = $script:autoCleanResult
    if ($failure) {
        $script:autoCleanNotice = $true
        return (L "옛 레이어 자동 정리가 멈췄습니다: $failure" "The automatic layer cleanup stopped: $failure")
    }
    if (-not $r) { return $leftLine }
    if ($r.reason -eq 'vm_running') { return (L "켜진 VM이 있어 옛 레이어 $($c.Candidates.Count)개는 VM을 모두 끈 뒤 지웁니다." "VMs are running, so the $($c.Candidates.Count) old layer(s) are deleted once every VM is stopped.") }
    if ($r.reason) { return $leftLine }
    $n = @($r.deleted).Count
    if ($n) { $script:autoCleanNotice = $true }
    $line = if ($n) { (L "옛 레이어 ${n}개를 지웠습니다(기록: $($r.record))." "Deleted $n old layer(s) (record: $($r.record)).") } else { '' }
    if ($r.deferred) { $line = ($line + ' ' + (L "레이어 $($r.deferred)개는 다음 정리 때 다시 확인합니다." "$($r.deferred) layer(s) are checked again next time.")).Trim() }
    if ($leftLine) { $line = ($line + ' ' + $leftLine).Trim() }
    return $line
}
# Of the old images, those the layer policy may take (from the work folder alone; cleanup checks each again): another
# Windows build's (its image record's host_build), or this build's with a recorded origin whose host key differs from
# now's (Test-UpdateLeftover). Left: this build's other old images.
function Get-AutoCleanCandidates($plan, $old) {
    $v = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
    $build = "$($v.CurrentBuildNumber).$($v.UBR)"
    $origins = Get-ImageOrigins
    $candidates = @(); $left = 0
    foreach ($key in $old) {
        $recordFile = @(Get-ChildItem -LiteralPath (Join-Path $Root "images\$key") -Filter '*.imagerecord.json' -File -ErrorAction SilentlyContinue | Select-Object -First 1)
        $built = if ($recordFile.Count) { try { [string](Get-Content -LiteralPath $recordFile[0].FullName -Raw -Encoding UTF8 | ConvertFrom-Json).host_build } catch { '' } } else { '' }
        if ($built -and $built -ne $build) { $candidates += $key }
        elseif ($built -and (Test-UpdateLeftover $key $plan $origins)) { $candidates += $key }
        else { $left++ }
    }
    return [pscustomobject]@{ Candidates = $candidates; Left = $left }
}
# What keeps the layer policy's delete from running now, or $null: servicing that waits for a restart or still works
# (review F6), the plan's hard blockers. Used by prepare and the stop of the last VM alike. $servicing is sampled by the
# caller BEFORE it reads the plan: `dbictl image plan` itself starts TrustedInstaller/TiWorker (observed on L0
# 2026-11-13: none before, running 2 s after, gone about 2 minutes later), so a check after it always sees one.
function Get-AutoCleanHold($plan, [bool]$servicing) {
    $hard = @($plan.blockers | Where-Object { $_.code -in $hardBlockers })
    if ($hard.Count) { return (Get-PlanAdvice $plan) }
    if ($servicing) { return (L 'Windows가 업데이트를 설치하는 중입니다(TiWorker).' 'Windows is installing an update (TiWorker).') }
    return $null
}
# TiWorker's CPU seconds (all instances), or $null when none runs.
function Get-ServicingCpu {
    $p = @(Get-Process -Name 'TiWorker' -ErrorAction SilentlyContinue)
    if (-not $p.Count) { return $null }
    return [double](($p | Measure-Object -Property CPU -Sum).Sum)
}
# Whether Windows servicing is idle, waiting up to $Seconds: no TiWorker, or one that used under half a CPU second in
# 15 s. A TiWorker an earlier host check started stays a while doing nothing (observed on L0 2026-11-13: alive 8+ min
# after the last query, CPU time flat for a minute, CBS.log quiet); one that keeps working is an update. $true when idle.
function Wait-ServicingIdle([int]$Seconds = 180) {
    $deadline = (Get-Date).AddSeconds($Seconds)
    $said = $false
    $last = Get-ServicingCpu
    if ($null -eq $last) { return $true }
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 15
        $now = Get-ServicingCpu
        if ($null -eq $now -or $now - $last -lt 0.5) { return $true }
        $last = $now
        if (-not $said) { Say (L 'Windows 서비스(TiWorker)가 일하는 중이라 잠시 기다립니다(최대 3분).' 'Windows servicing (TiWorker) is at work, so this waits a moment (up to 3 minutes).'); $said = $true }
    }
    return $false
}
# A self-test that failed within the last hours (qualifications.local): prepare does not retry it in the background
# every 30 minutes; a person's qualify or run does. The failure time, or $null.
function Get-RecentQualifyFailure([int]$Hours = 2) {
    $q = try { Get-Content -LiteralPath (Join-Path $localQualifications "$(Get-OsId).json") -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
    if (-not $q -or $q.result -eq 'passed' -or -not $q.finished_at) { return $null }
    $at = try { [datetime]::Parse([string]$q.finished_at, [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::RoundtripKind).ToLocalTime() } catch { return $null }
    if (((Get-Date) - $at).TotalHours -lt $Hours) { return $at }
    return $null
}
# What prepare is doing, for the overview (Wintainer.exe reads it every second): phase checking | qualifying | cleaning |
# waiting | done, a message in the person's language, and notice when the overview should show it (something
# happened). pid and created (FILETIME, UTC) name this PowerShell, so a state an ended one left is not shown as running.
$prepareStatePath = Join-Path $logDir 'prepare-state.json'
function Set-PrepareState([string]$phase, [string]$message = '', [bool]$notice = $false) {
    try {
        $state = [ordered]@{ kind = 'wintainer.prepare-state'; phase = $phase; message = $message; notice = $notice; at = (Get-Date).ToString('o')
            pid = $PID; created = [uint64](Get-Process -Id $PID).StartTime.ToFileTimeUtc()
            failures = [int]$script:prepareFailures; failed_at = [string]$script:prepareFailedAt }
        [IO.File]::WriteAllText($prepareStatePath, ($state | ConvertTo-Json), (New-Object Text.UTF8Encoding($false)))
    } catch {}
}
# Whether the trial consent still holds now: the overview passes -Trial from when it opened, and the person may have
# withdrawn it since with 'config trial off' (the front end's record <root>.launcher\cli.json, D-20261105-05; review
# F7). WINTAINER_TRIAL=1/0 decides for one shell, as in the front end.
function Test-TrialConsentNow {
    if (-not $Trial) { return $false }
    if ($env:WINTAINER_TRIAL -eq '1') { return $true }
    if ($env:WINTAINER_TRIAL -eq '0') { return $false }
    $p = Join-Path $logDir 'cli.json'
    if (-not (Test-Path -LiteralPath $p)) { return $true }
    try { return [bool](Get-Content -LiteralPath $p -Raw -Encoding UTF8 | ConvertFrom-Json).trial } catch { return $false }
}
# What keeps the overview's background prepare from qualifying now, or $null (review F7): the first 15 minutes after a
# boot (an update may still settle), and running on battery. A person's `wintainer prepare` is not held by these.
function Get-BackgroundHold {
    $boot = try { (Get-CimInstance Win32_OperatingSystem -ErrorAction Stop).LastBootUpTime } catch { $null }
    if ($boot -and ((Get-Date) - $boot).TotalMinutes -lt 15) { return (L 'PC가 켜진 지 15분이 지나지 않았습니다.' 'The PC started less than 15 minutes ago.') }
    $onBattery = try { @(Get-CimInstance Win32_Battery -ErrorAction Stop | Where-Object { $_.BatteryStatus -eq 1 }).Count -gt 0 } catch { $false }
    if ($onBattery) { return (L '배터리로 동작 중입니다(전원에 연결되면 합니다).' 'The PC runs on battery (it is done once on power).') }
    return $null
}
# The prepare state before this run (failures carry over), or $null.
function Get-PrepareState {
    $s = try { Get-Content -LiteralPath $prepareStatePath -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
    if ($s -and $s.kind -eq 'wintainer.prepare-state') { return $s }
    return $null
}
# After failed background checks the next one waits 2 h, then 4, 8, 16 and at most 24 h (review F10); the failure time
# and count live in the prepare state. The time it may run again, or $null.
function Get-PrepareBackoff($previous) {
    if (-not $previous -or -not $previous.failures -or -not $previous.failed_at) { return $null }
    $at = try { [datetime]::Parse([string]$previous.failed_at, [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::RoundtripKind).ToLocalTime() } catch { return $null }
    $hours = [Math]::Min(24, 2 * [Math]::Pow(2, [Math]::Max(0, [int]$previous.failures - 1)))
    $until = $at.AddHours($hours)
    if ((Get-Date) -lt $until) { return $until }
    return $null
}
# prepare (2026-11-13, user: "고쳐" - each Windows update needed a manual qualify and cleanup): what an update needs,
# done before the next run asks for it. The overview runs it (-Background) when it opens, every 30 minutes and after
# its last VM stopped; a person runs `wintainer prepare`. With nothing to do it ends after one host check (seconds).
#   1. qualify, when start would for an app-window VM (Get-QualifyNeed without the desktop: a desktop never checked is
#      start's business, review F8): a new build or Windows setup gets its profile, contract and layer now. Under the
#      trial consent as it is now; not while servicing waits for a restart or still works, beside the user's Sandbox,
#      before the work folder exists; in the background also not on battery, within 15 minutes of a boot, or within
#      the back-off after failures (2 h doubling to 24 h).
#   2. old layers (Invoke-AutoClean): deleted with the layer policy on and no VM running, else named.
# One at a time with qualify, start and cleanup (the qualify lock). $script:prepareExit: 1 when a check failed.
function Invoke-Prepare {
    $script:prepareExit = 0
    $lock = Open-QualifyLock
    if (-not $lock) { Say (L '다른 준비·검증(prepare, qualify, run, cleanup)이 이 작업 폴더에서 진행 중입니다. 그것이 끝나면 됩니다.' 'Another preparation, check, start or cleanup runs in this work folder. It takes care of this.'); return }
    try {
        $previous = Get-PrepareState
        $script:prepareFailures = if ($previous -and $previous.failures) { [int]$previous.failures } else { 0 }
        $script:prepareFailedAt = if ($previous -and $previous.failed_at) { [string]$previous.failed_at } else { '' }
        if (-not (Test-Path -LiteralPath $Root)) {
            $m = L '이 작업 폴더에서 아직 VM을 켠 적이 없습니다. 첫 run 이 이 PC를 검증합니다.' 'No VM was started from this work folder yet. The first run checks this PC.'
            Say $m; Set-PrepareState 'waiting' $m
            return
        }
        Set-PrepareState 'checking'
        # Sampled before the plan, which starts TiWorker itself (Get-AutoCleanHold).
        $servicing = -not (Wait-ServicingIdle)
        $plan = Get-Plan
        if (@($plan.blockers | Where-Object { $_.code -in $hardBlockers }).Count) {
            $m = Get-PlanAdvice $plan
            Say $m; Set-PrepareState 'waiting' $m
            return
        }
        # A Windows cumulative update that waits to install (2026-11-15, I-180): this work folder's images get out of its
        # way (layer policy) or the person is told how, and no new layer is made for the build it is about to replace -
        # the check (qualify) and the old-layer cleanup wait until the update is in.
        # The wait is bounded (review F7, third review F9): it holds while a failure of the last week is in the log - the
        # layers still here (blocked) or gone (cleared: Windows is expected to try again soon). A staged update without
        # that (suspected), or with an older failure (Windows Update is paused or gave it up, the yield's own limit), is
        # said and prepare goes on.
        $block = try { Get-UpdateBlock } catch { $null }
        $updateLine = ''
        if ($block) {
            $recent = [bool]($block.FailedAt -and ((Get-Date) - $block.FailedAt).TotalDays -lt 7)
            if ($recent -and $block.State -in 'blocked', 'cleared') {
                $script:updateYieldFailed = $false
                if ($servicing) {
                    $script:autoCleanNotice = $false
                    $m = (Get-UpdateBlockLine $block) + ' ' + (L 'Windows가 지금 업데이트를 설치하는 중이라(TiWorker) 다음 확인 때 다시 봅니다.' 'Windows is installing an update right now (TiWorker), so this is looked at again at the next check.')
                } else {
                    $parts = @()
                    $shown = $false
                    # The layers an earlier update left are layers too: with the policy on they go first, under the
                    # same wait for a quiet moment as the yield.
                    if ($block.State -eq 'blocked' -and (Test-LayerPolicy) -and @(Get-OldImageKeys (Get-InUseImage $plan)).Count -and -not (Get-UpdateActivityHold)) {
                        Set-PrepareState 'cleaning' (L '옛 레이어를 확인하고 지우는 중입니다(자동 정리, 레이어마다 1~3분).' 'Checking and deleting old layers (automatic cleanup; 1 to 3 minutes each).')
                        $clean = Invoke-AutoClean $plan
                        if ($clean) { $parts += $clean }
                        $shown = [bool]$script:autoCleanNotice
                        $block = try { Get-UpdateBlock } catch { $null }
                    }
                    if ($block) {
                        if ($block.State -eq 'blocked' -and [int]$block.Mine -and (Test-LayerPolicyCovers 'update_yield') -and -not (Get-UpdateYieldHold $block)) { Set-PrepareState 'cleaning' (L 'Windows 업데이트가 설치될 수 있게 Wintainer 이미지를 치우는 중입니다(레이어마다 1~3분).' 'Deleting the Wintainer images so that the Windows update can install (1 to 3 minutes each).') }
                        $parts += (Invoke-UpdateYield $block)
                        $shown = $shown -or [bool]$script:autoCleanNotice
                    }
                    $script:autoCleanNotice = $shown
                    $m = $parts -join ' '
                }
                # The same words as the last run's are no news: a reason that lasts is shown by the overview once, not
                # at every check (third review F9). A delete that stopped always is.
                $again = [bool]($previous -and $previous.phase -eq 'done' -and [string]$previous.message -eq $m -and -not $script:updateYieldFailed)
                Say $m; Set-PrepareState 'done' $m ([bool]$script:autoCleanNotice -and -not $again)
                # A delete that stopped (a safety stop turns the policy off) is a failed run, as a failed check is.
                if ($script:updateYieldFailed) { $script:prepareExit = 1 }
                return
            }
            $updateLine = Get-UpdateBlockLine $block
        }
        $need = Get-QualifyNeed -WantDesktop $false -Plan $plan
        $qualified = $false
        if ($need) {
            $hold = $null
            if (-not (Test-TrialConsentNow)) { $hold = L "이 PC·Windows 빌드는 다시 검증해야 하는데($need) 시험 단계 동의가 꺼져 있습니다. 'wintainer config trial on' 으로 켜거나 'wintainer prepare --trial' 로 하세요." "This PC and Windows build need a new check ($need), but the trial consent is off. Turn it on with 'wintainer config trial on', or run 'wintainer prepare --trial'." }
            elseif ($servicing) { $hold = L 'Windows가 아직 업데이트를 마무리하는 중이라(TiWorker) 재검증은 다음으로 미룹니다.' 'Windows is still finishing an update (TiWorker), so the check waits for a later run.' }
            elseif ($limit = Get-ImageLimitHold $plan) { $hold = (L '재검증(새 이미지 준비)은 하지 않습니다: ' 'The check (which prepares a new image) does not run: ') + $limit }
            elseif ($Background -and ($why = Get-BackgroundHold)) { $hold = (L '재검증은 다음으로 미룹니다: ' 'The check waits for a later run: ') + $why }
            elseif ($Background -and ($until = Get-PrepareBackoff $previous)) { $hold = L ("지난 자동 재검증이 {0}번 실패해 {1:MM-dd HH:mm} 이후에 다시 합니다. 바로 하려면 'wintainer prepare' 를 실행하세요." -f $script:prepareFailures, $until) ("The automatic check failed {0} time(s), so it runs again after {1:MM-dd HH:mm}. To run it now: 'wintainer prepare'." -f $script:prepareFailures, $until) }
            elseif ($Background -and ($failedAt = Get-RecentQualifyFailure)) { $hold = L ("이 PC 검증이 {0:HH:mm}에 실패해 2시간 동안 자동으로 다시 하지 않습니다. 바로 하려면 'wintainer prepare' 를 실행하세요(기록: $localQualifications)." -f $failedAt) ("This PC's check failed at {0:HH:mm}, so it is not retried by itself for 2 hours. To run it now: 'wintainer prepare' (records: $localQualifications)." -f $failedAt) }
            else { try { $null = Assert-SandboxClear } catch { $hold = (L 'Windows 업데이트 반영(재검증)은 다음으로 미룹니다: ' 'Applying the Windows update (the check) waits for a later run: ') + $_.Exception.Message } }
            if ($hold) { Say $hold; Set-PrepareState 'waiting' $hold; return }
            $m = L "Windows 업데이트(또는 구성 변경)를 반영하는 중입니다: 이 PC를 다시 검증하고 새 레이어를 준비합니다($need, 보통 5~15분). 그동안 새 VM은 이것이 끝난 뒤 켜집니다." "Applying a Windows update (or setup change): checking this PC again and preparing the new layer ($need, usually 5 to 15 minutes). A new VM meanwhile starts once this ends."
            Say $m; Set-PrepareState 'qualifying' $m
            try { Invoke-QualifyCore -FromStart }
            catch {
                $script:prepareFailures++
                $script:prepareFailedAt = (Get-Date).ToString('o')
                $m = (L 'Windows 업데이트 반영(재검증)을 마치지 못했습니다: ' 'Could not finish applying the Windows update (the check failed): ') + $_.Exception.Message
                Say $m; Set-PrepareState 'done' $m $true
                $script:prepareExit = 1
                return
            }
            $script:prepareFailures = 0
            $script:prepareFailedAt = ''
            $qualified = $true
            $plan = Get-Plan
        }
        $clean = ''
        $cleanHold = Get-AutoCleanHold $plan $servicing
        if (-not $cleanHold) {
            if (@(Get-OldImageKeys (Get-InUseImage $plan)).Count -and (Test-LayerPolicy)) { Set-PrepareState 'cleaning' (L '옛 레이어를 확인하고 지우는 중입니다(자동 정리, 레이어마다 1~3분).' 'Checking and deleting old layers (automatic cleanup; 1 to 3 minutes each).') }
            $clean = Invoke-AutoClean $plan
        } else { $script:autoCleanNotice = $false }
        $parts = @()
        if ($updateLine) { $parts += $updateLine }
        if ($qualified) { $parts += (L 'Windows 업데이트를 반영했습니다: 이 PC가 다시 검증을 통과했고 새 레이어가 준비됐습니다.' 'The Windows update is applied: this PC passed its check again and the new layer is ready.') }
        if ($clean) { $parts += $clean }
        $m = $parts -join ' '
        Say $(if ($m) { $m } else { (L '할 일이 없습니다: 이 PC·Windows 빌드는 검증돼 있고 지울 옛 레이어도 없습니다.' 'Nothing to do: this PC and Windows build are checked, and no old layer is left to delete.') })
        # The overview shows it when something happened now (a check, a delete or a stop); a reminder alone is not shown
        # every 30 minutes.
        Set-PrepareState 'done' $m ($qualified -or [bool]$script:autoCleanNotice)
    } finally { $lock.Dispose() }
}
# cleanup as a function: the cleanup command runs it, and since 2026-11-13 the layer policy runs it with -Auto
# (Invoke-AutoClean): only another Windows build's layers and old images of this build, after the same checks, with
# the policy as the confirmation. A running VM, a refusal or anything unclear leaves the layer for a later run.
function Invoke-Cleanup([switch]$Auto, [switch]$Yield) {
    # Yielding to a Windows cumulative update (2026-11-15, I-180: the yield command, cleanup -ForUpdate, or the layer
    # policy through Invoke-UpdateYield): every image of this work folder goes, the one in use too, so the update can
    # install. The folders, settings and consents stay; the next run prepares the image again.
    # -ForUpdate is a person's word: it never turns an automatic cleanup into a yield (review F5a).
    $yielding = [bool]$Yield -or ([bool]$ForUpdate -and -not $Auto)
    if ($yielding -and $All) { throw (L '-All(전체 제거)과 -ForUpdate(yield)는 함께 쓰지 않습니다.' '-All (full removal) and -ForUpdate (yield) cannot be combined.') }
    $removeAll = [bool]$All -and -not $Auto
    $doDelete = [bool]$Execute -or $Auto
    $script:autoCleanResult = [ordered]@{ deleted = @(); deferred = 0; left = 0; unlisted = 0; reason = ''; record = ''; trial_needed = $false; trial_reason = ''; kept = @() }
    # The policy's yield runs only under a policy that covers it and for the update its caller named (Invoke-UpdateYield),
    # whoever calls (review F5a).
    if ($Auto -and $yielding -and (-not (Test-LayerPolicyCovers 'update_yield') -or -not $script:updateYieldTarget)) { $script:autoCleanResult.reason = 'not_covered'; return }
    $cleanupLock = $null
    $version = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
    # The product records the build the same way (CurrentBuildNumber.UBR).
    $build = "$($version.CurrentBuildNumber).$($version.UBR)"
    $keys = @(Get-ImageKeys)
    $startedBroker = $false
    $record = [ordered]@{ kind = 'wintainer.cleanup'; at = (Get-Date).ToString('o'); build = $build; root = $Root; all = [bool]$removeAll; for_update = [bool]$yielding; steps = @() }
    $recordPath = $null
    # Rewritten after every step, outside the folders -All removes.
    $save = {
        param($step)
        if ($step) { $record.steps += $step }
        if ($recordPath) { [IO.File]::WriteAllText($recordPath, ($record | ConvertTo-Json -Depth 8), (New-Object Text.UTF8Encoding($false))) }
    }
    try {
        $ws = Get-Workspaces
        if ($null -eq $ws -and $keys.Count) {
            # The inventory comes from the product broker. A dry-run retirement is how dbictl starts
            # it; a dry run deletes nothing.
            $null = Invoke-Dbictl @('workspace', 'image-retire', '--root', $Root, '--image-key', $keys[0], '--dry-run')
            $startedBroker = $true
            $ws = Get-Workspaces
        }
        $fromFiles = $false
        if ($null -eq $ws -and -not $keys.Count -and (Test-Path -LiteralPath (Join-Path $Root 'workspaces'))) {
            # No image: no broker can be started and no layer is recorded here (e.g. a first start
            # that failed). The records are read from disk instead.
            $ws = @(Get-ChildItem -LiteralPath (Join-Path $Root 'workspaces') -Filter '*.json' -File |
                ForEach-Object { Get-Content -LiteralPath $_.FullName -Raw -Encoding UTF8 | ConvertFrom-Json })
            $fromFiles = $true
        }
        $stale = if ($null -ne $ws -and -not $fromFiles) { Get-StaleWorkspaces } else { $null }
        $settleable = @($stale | Where-Object { $_ -and $_.outcome.would_settle })
        $settleIds = @($settleable | ForEach-Object { [string]$_.id })
        $wantDisks = @($settleable | Where-Object { $_.outcome.would_delete_storage } | ForEach-Object { [string]$_.outcome.would_delete_storage } | Sort-Object)
        $active = @($ws | Where-Object { $_ -and $_.state -notin 'Stopped', 'Failed', 'NeedsReconcile' })
        # Removing the root removes these records, the only trace of a VM whose cleanup was not confirmed.
        $unsettled = @($ws | Where-Object { $_ -and -not $_.cleanup_confirmed -and -not ($_.runtime_creation -eq 'not_attempted' -and -not $_.container_id) })
        # Those the confirmed reconcile below settles first do not keep the root from being removed.
        $unsettledAfter = @($unsettled | Where-Object { [string]$_.id -notin $settleIds })
        $plan = try { Get-Plan } catch { $null }
        # The policy's yield needs the plan: without it every ready image of this build reads as the one in use, and an
        # old image without a recorded origin would go with it (second review F2).
        if ($Auto -and $yielding -and -not $plan) { $script:autoCleanResult.reason = 'state_unreadable'; return }
        $inUse = if ($plan) { Get-InUseImage $plan } else { '' }
        # The layer policy deletes nothing before the image of this build is prepared: that one is kept, and it is what
        # tells this build's old images from the current one.
        if ($Auto -and -not $yielding -and -not $inUse) { $script:autoCleanResult.reason = 'no_current_image'; return }
        $images = @(Get-Images $build $inUse)
        # Kept VMs (D-20261209-03): the image a kept VM was made on stays while that VM exists (its disk hangs on the
        # image's layer; dbictl refuses that retirement too). No cleanup takes such an image, and the policy's yield,
        # which is all or nothing, takes nothing then.
        $pins = Get-KeptPins
        $pinned = @($images | Where-Object { Test-KeptPinned $pins $_.Key } | ForEach-Object Key)
        if ($Auto -and $yielding -and $pins.Rows.Count) { $script:autoCleanResult.reason = 'kept_vms'; $script:autoCleanResult.kept = @($pins.Names); return }
        if ($Auto -and $yielding) {
            # The policy's yield takes what the policy always took (another build's layer, an old image of this build
            # with a recorded update origin) and the image in use - never an interrupted or failed image (D-20261027-02;
            # deleting a layer that was never saved is not observed on any build) nor an old image without an origin
            # (review F2). It is all or nothing: while this work folder holds a layer it does not take, deleting the
            # rest would leave the update blocked and cost the image in use for nothing, so nothing is deleted.
            $origins = Get-ImageOrigins
            $targets = @($images | Where-Object { $_.State -in 'current', 'other_build' -or ($_.State -eq 'superseded' -and (Test-UpdateLeftover $_.Key $plan $origins)) })
            $kept = @($images | Where-Object { $_.State -in 'superseded', 'incomplete', 'retire_pending', 'unknown' -and $_.Key -notin @($targets | ForEach-Object Key) })
            if ($kept.Count) { $script:autoCleanResult.reason = 'not_all_deletable'; $script:autoCleanResult.left = $kept.Count; return }
        } elseif ($Auto) {
            # The layer policy (-Auto) takes only what an update leaves behind (review F3, F10): another build's layer,
            # or an old image of this build whose recorded host key differs from now; always a ready, unretired image,
            # never the one in use nor either key the plan names. Never an interrupted image (start retries those).
            $protected = @($inUse, [string]$plan.execution_image_keys.current, [string]$plan.execution_image_keys.legacy | Where-Object { $_ })
            $oldReady = @(Get-OldImageKeys $inUse)
            $origins = Get-ImageOrigins
            $targets = @($images | Where-Object { $_.Key -in $oldReady -and $_.Key -notin $protected -and
                ($_.State -eq 'other_build' -or ($_.State -eq 'superseded' -and (Test-UpdateLeftover $_.Key $plan $origins))) })
            $script:autoCleanResult.left = @($images | Where-Object { $_.State -eq 'superseded' -and $_.Key -in $oldReady -and $_.Key -notin @($targets | ForEach-Object Key) }).Count
        } else {
            $targets = @($images | Where-Object { $_.State -in 'other_build', 'superseded', 'incomplete' -or ($removeAll -and $_.State -in 'current', 'layer_missing') -or ($yielding -and $_.State -eq 'current') })
        }
        # The image in use goes last: when a run stops before its end, an old layer is gone and not the one the next start
        # needs (second review F2).
        $targets = @(@($targets | Where-Object { $_.State -ne 'current' }) + @($targets | Where-Object { $_.State -eq 'current' }))
        $heldBack = @($targets | Where-Object { $_.Key -in $pinned })
        $targets = @($targets | Where-Object { $_.Key -notin $pinned })
        $pending = @($images | Where-Object State -eq 'retire_pending')
        $label = @{ current = if ($removeAll -or $yielding) { (L '이 빌드용 — 지움' 'for this build - delete') } else { (L '이 빌드용 — 남김' 'for this build - keep') }; other_build = (L '다른 빌드용 — 지움' 'for another build - delete')
            superseded = (L '같은 빌드의 옛 이미지 — 지움' 'old image of the same build - delete'); incomplete = (L '준비가 끊기거나 실패한 이미지 — 지움' 'interrupted or failed image - delete')
            retired = (L '이미 지움(기록만 남음)' 'already deleted (record only)'); retire_pending = (L '삭제 확인 필요 — 확인함' 'delete to be confirmed - checked')
            layer_missing = if ($removeAll) { (L '레이어 없음(기록만) — 정리' 'no layer (record only) - clean up') } else { (L '레이어 없음(기록만)' 'no layer (record only)') }; unknown = (L '확인 불가 — 손대지 않음' 'cannot be checked - left alone') }
        $size = { param($p) if (Test-Path -LiteralPath $p) { '{0:N1} MB' -f ((Get-ChildItem -LiteralPath $p -Recurse -Force -File | Measure-Object Length -Sum).Sum / 1MB) } else { (L '없음' 'none') } }
        Say (L "Wintainer가 이 작업 폴더로 이 PC에 남긴 것(Windows $build)" "What Wintainer left on this PC for this work folder (Windows $build)")
        if ($yielding) { Write-Host (L '  Windows 누적 업데이트가 설치될 수 있게 이 작업 폴더의 이미지를 모두 치웁니다(지금 쓰는 것도). 폴더·설정은 남고, 업데이트·재부팅 뒤 다시 준비합니다.' '  Yielding to a Windows cumulative update: every image of this work folder goes (the one in use too). The folders and settings stay; the image is prepared again after the update and restart.') }
        foreach ($i in $images) {
            Write-Host ((L "  이미지 {0}…  레이어 {1}  빌드 {2}  : {3}" "  Image {0}...  layer {1}  build {2}  : {3}") -f $i.Key.Substring(0, 8), $(if ($i.Layer) { $i.Layer } else { '?' }), $i.Build,
                $(if ($i.Key -in $pinned -and $i.State -ne 'retired') { (L '보관 VM이 쓰는 이미지 — 남김' 'used by a kept VM - keep') } else { $label[$i.State] }))
            if ($i.Error) { Write-Host "      $($i.Error.Substring(0, [Math]::Min(200, $i.Error.Length)))" }
        }
        if (-not $images.Count) { Write-Host (L '  이미지 없음' '  No image') }
        foreach ($k in $pins.Rows) {
            Write-Host ((L "  보관 VM {0}  : {1}{2} — 남김(지우기: $frontEnd rm {0})" "  Kept VM {0}  : {1}{2} - kept (delete it: $frontEnd rm {0})") -f $k.Name,
                $(if ($k.Readable) { Get-KeptStateText ([pscustomobject]@{ state = $k.State }) } else { (L '기록을 읽지 못함' 'record unreadable') }),
                $(if ($k.ImageKey) { (L " · 이미지 $($k.ImageKey.Substring(0, 8))… 에 묶임" " - bound to image $($k.ImageKey.Substring(0, 8))...") } else { '' }))
        }
        foreach ($w in @($stale | Where-Object { $_ })) {
            $what = if ($w.outcome.would_settle) {
                if ($w.outcome.would_delete_storage) { (L "재부팅·비정상 종료로 끝남 — 디스크 $($w.outcome.would_delete_storage) 지움(VM 안 파일이 사라짐)" "ended with a restart or a crash - delete disk $($w.outcome.would_delete_storage) (the files in the VM are lost)") } else { (L '끝남 — 기록만 정리' 'ended - clean up the record only') }
            } else { (L "정리 못 함($(if ($w.outcome.reason) { $w.outcome.reason } else { $w.outcome.error.code }))" "cannot be cleaned up ($(if ($w.outcome.reason) { $w.outcome.reason } else { $w.outcome.error.code }))") }
            if ($w.outcome.would_delete_storage -and @(Get-StaleKernelDebug @($w)).Count) { $what += (L ' · 커널 디버거로 켠 VM(정리가 디버그 설정을 끄고 호스트 대기 시간 설정을 되돌립니다)' ' - started with the kernel debugger (the cleanup turns its debug configuration off, which restores the host timeouts)') }
            Write-Host ((L "  작업 환경 {0}…  만든 때 {1}  마지막 {2}  : {3}" "  VM {0}...  created {1}  last {2}  : {3}") -f ([string]$w.id).Substring(0, 8), $w.created_at, $w.updated_at, $what)
        }
        Write-Host ((L "  작업 환경 기록 {0}개, 켜진 것 {1}개, 정리 미확인 {2}개{3}" "  VM records {0}, running {1}, cleanup not confirmed {2}{3}") -f $(if ($null -eq $ws) { 0 } else { $ws.Count }), $active.Count, $unsettled.Count,
            $(if ($null -eq $ws) { (L ' (브로커가 없어 확인 못 함)' ' (not checked: no broker)') } elseif ($fromFiles) { (L ' (기록 파일에서 읽음)' ' (read from the record files)') } else { '' }))
        Write-Host (L "  작업 폴더 $Root : $(& $size $Root)" "  Work folder $Root : $(& $size $Root)")
        Write-Host (L "  실행기 기록 $logDir : $(& $size $logDir)" "  Launcher records $logDir : $(& $size $logDir)")
        Write-Host (L "  지울 레이어 $($targets.Count)개, 작업 환경 디스크 $($wantDisks.Count)개$(if ($removeAll) { ' + 두 폴더(제거)' })" "  Layers to delete: $($targets.Count), VM disks: $($wantDisks.Count)$(if ($removeAll) { ' + both folders (removal)' })")
        # What the kept VMs keep this run from doing, said with the list and again as the refusal of an -Execute.
        $keptHold = ''
        if ($pins.Rows.Count -and ($yielding -or $removeAll -or $heldBack.Count)) {
            $keptNames = $pins.Names -join ', '
            $keptHold = if ($yielding) { L "보관 VM($keptNames)이 이 작업 폴더의 이미지에 묶여 있어 그 이미지는 치울 수 없고, Windows 누적 업데이트는 계속 막힙니다. 비켜 주려면 먼저 보관 VM을 지워야 합니다($frontEnd rm <이름>: 그 VM 안의 파일과 설치한 프로그램이 사라집니다)." "The kept VM(s) $keptNames are bound to this work folder's image, so that image cannot go and a Windows cumulative update stays blocked. To get out of its way, delete the kept VMs first ($frontEnd rm <NAME>: the files and programs in that VM are lost)." }
                        elseif ($removeAll) { L "보관 VM($keptNames)이 있어 전체 제거를 하지 않습니다. 먼저 보관 VM을 지우세요($frontEnd rm <이름>: 그 VM 안의 파일과 설치한 프로그램이 사라집니다)." "The kept VM(s) $keptNames exist, so the full removal is not done. Delete the kept VMs first ($frontEnd rm <NAME>: the files and programs in that VM are lost)." }
                        else { L "보관 VM($keptNames)이 쓰는 이미지 $($heldBack.Count)개는 지우지 않습니다. 지우려면 먼저 그 보관 VM을 지우세요($frontEnd rm <이름>)." "$($heldBack.Count) image(s) the kept VM(s) $keptNames use are not deleted. To delete them, delete those kept VMs first ($frontEnd rm <NAME>)." }
            Write-Host "  $keptHold"
        }
        # The whole PC (2026-11-15, I-181): cleanup sees this work folder only, and the layers other work folders made
        # went unnoticed (15 for one Windows build). Listed with whose they are; only this work folder's are deleted here.
        $pc = Get-PcLayers
        $yieldInVain = ''
        if ($pc) {
            $pcRows = @($pc.layers)
            $pcOthers = @($pcRows | Where-Object { $_.role -eq 'other' })
            Write-Host ((L "  이 PC의 컨테이너 레이어 {0}개: Windows Sandbox 기본 {1}, 이 작업 폴더 {2}, 그 밖 {3}" "  Container layers on this PC: {0} - Windows Sandbox base {1}, this work folder {2}, others {3}") -f $pcRows.Count,
                @($pcRows | Where-Object { $_.role -eq 'sandbox_base' }).Count, @($pcRows | Where-Object { $_.role -eq 'this_root' }).Count, $pcOthers.Count)
            foreach ($o in $pcOthers) {
                $stateText = if ($o.state -eq 3) { (L '준비됨' 'ready') } elseif ($o.state -eq 1) { (L '만드는 중이거나 실패' 'being made, or failed') } else { [string]$o.state }
                Write-Host ((L "      그 밖: {0}  빌드 {1}  {2}{3}" "      other: {0}  build {1}  {2}{3}") -f $o.id, $(if ($o.build) { $o.build } else { '?' }), $stateText,
                    $(if ($o.first_boot_actions -eq 2) { (L ' (Wintainer 방식: 다른 작업 폴더의 이미지로 보임)' ' (made the Wintainer way: probably another work folder''s image)') } else { '' }))
            }
            if ($pcOthers.Count) { Write-Host (L '      그 밖의 레이어는 그것을 만든 작업 폴더에서만 지웁니다(그 폴더로 cleanup -Root <폴더>).' '      The other layers are deleted only from the work folder that made them (cleanup -Root <folder>).') }
            if ($pcRows.Count -ge 2) { Write-Host (L '      참고: 레이어가 둘 이상이면 Windows 누적 업데이트가 설치되지 않습니다(오류 0x8000ffff). 업데이트가 기다릴 때는 wintainer yield 로 비켜 줍니다.' '      Note: with two or more layers a Windows cumulative update does not install (error 0x8000ffff). When one waits, wintainer yield gets out of its way.') }
            # A person's yield that would not unblock the update only costs the image in use: said with the list and again
            # before the confirmation (second review F5).
            $pcRest = $pcRows.Count - @($pcRows | Where-Object { $_.role -eq 'this_root' }).Count
            if ($yielding -and -not $Auto -and $pcRest -gt 1) {
                $yieldInVain = L "주의: 이 작업 폴더의 이미지를 모두 치워도 레이어가 ${pcRest}개 남아 Windows 누적 업데이트는 계속 막힙니다. 지금 쓰는 이미지만 잃게 되니 다른 레이어부터 정리하세요." "Warning: with every image of this work folder gone, $pcRest layers are still left and a Windows cumulative update stays blocked. This only costs the image in use; deal with the other layers first."
                Write-Host "  $yieldInVain"
            }
        }
        if (-not $doDelete) {
            if ($yielding) { Say (L "보기만 했습니다. 지우려면: yield -Execute$(if ($Trial) { ' -Trial' })" "Shown only. To delete: yield -Execute$(if ($Trial) { ' -Trial' })"); return }
            Say (L "보기만 했습니다. 지우려면: cleanup$(if ($removeAll) { ' -All' }) -Execute$(if ($Trial) { ' -Trial' })" "Shown only. To delete: cleanup$(if ($removeAll) { ' -All' }) -Execute$(if ($Trial) { ' -Trial' })")
            return
        }
        # A person's yield or full removal beside kept VMs deletes nothing: the yield would not unblock the update (the
        # held image stays), and removing the work folder would leave the kept VMs' disks without their records.
        if (-not $Auto -and $keptHold -and ($yielding -or $removeAll)) { throw $keptHold }

        # The layer policy waits for a moment when no VM runs (the next prepare, or the stop of the last VM), and while
        # the user's Sandbox runs (no notice every 30 minutes for that).
        if ($Auto -and $active.Count) { $script:autoCleanResult.reason = 'vm_running'; return }
        if ($Auto) { try { Assert-NoUserSandbox } catch { $script:autoCleanResult.reason = 'sandbox'; return } }
        Assert-NoUserSandbox
        if ($active.Count) { throw ((L "켜진 작업 환경이 있습니다. 먼저 끄세요: " "Some VMs still run. Stop them first: ") + (($active | ForEach-Object { "wintainer stop $($_.id)" }) -join ' ; ')) }
        if ($null -eq $ws -and (Test-Path -LiteralPath $Root)) { throw (L '작업 환경 상태를 확인하지 못해 지우지 않습니다.' 'The VM states could not be checked, so nothing is deleted.') }
        if ($removeAll -and $unsettledAfter.Count) { throw (L "정리가 확인되지 않은 작업 환경 기록이 있어 제거하지 않습니다: $(($unsettledAfter | ForEach-Object { "$($_.id)=$($_.state)" }) -join ', ')" "Not removed: some VM records have no confirmed cleanup: $(($unsettledAfter | ForEach-Object { "$($_.id)=$($_.state)" }) -join ', ')") }
        if ($removeAll -and @($images | Where-Object State -eq 'unknown').Count) { throw (L '확인하지 못한 이미지가 있어 제거하지 않습니다(위 목록).' 'Not removed: some images could not be checked (see the list above).') }
        # The disks this run deletes before the layers: none under the layer policy, which settles no workspace (start
        # does that under the disk policy), so a layer still holding such a disk waits for a later run.
        $disksFirst = if ($Auto) { @() } else { $wantDisks }
        $plans = @(foreach ($t in $targets) {
            $d = Invoke-Dbictl @('workspace', 'image-retire', '--root', $Root, '--image-key', $t.Key, '--dry-run')
            if (-not ($d.Json -and $d.Json.ok -and $d.Json.result.dry_run)) {
                # Refused only because ended workspaces that this run settles still reference the image (lab
                # 2026-11-02: the restart that applied an update removed their disks itself and left the records
                # open). The layer is shown and retired on the next run, after the reconcile below settles them.
                $waits = $false
                if ($d.Json -and $d.Json.error.code -eq 'image_retire_refused' -and $settleIds.Count -and
                    [string]$d.Json.error.message -match 'does not accept: (.+)$' -and $Matches[1].Trim() -eq 'workspace_reference_unresolved') {
                    $cp = Invoke-Dbictl @('workspace', 'image-cleanup-plan', '--root', $Root, '--image-key', $t.Key)
                    $refs = @(if ($cp.Json -and $cp.Json.ok) { @($cp.Json.result.workspace_references) | Where-Object { $_ -and $_.blocks_cleanup } })
                    $waits = [bool]($refs.Count -and -not @($refs | Where-Object { [string]$_.id -notin $settleIds }).Count)
                }
                # The layer policy leaves a layer the preview refuses for a later run instead of stopping.
                if (-not $waits -and -not $Auto) { throw (L "삭제 미리보기 실패($($t.Key.Substring(0, 8))…): $($d.Text.Trim())" "The delete preview failed ($($t.Key.Substring(0, 8))...): $($d.Text.Trim())") }
                [pscustomobject]@{ Key = $t.Key; Layer = $t.Layer; Present = $true; Claims = 0; Rebuilt = @(); Deferred = $true }
                continue
            }
            $r = $d.Json.result
            # dbictl's own word that kept VMs hold this image (the list above is this launcher's reading of the same
            # records): never deleted, whoever asks.
            $keptOnImage = @($r.kept_vms | Where-Object { $null -ne $_ })
            if ($keptOnImage.Count) {
                if (-not $Auto) { throw (L "이미지 $($t.Key.Substring(0, 8))… 는 보관 VM($($keptOnImage -join ', '))이 쓰고 있어 지우지 않습니다. 먼저 그 보관 VM을 지우세요($frontEnd rm <이름>)." "Image $($t.Key.Substring(0, 8))... is used by the kept VM(s) $($keptOnImage -join ', ') and is not deleted. Delete those kept VMs first ($frontEnd rm <NAME>).") }
                [pscustomobject]@{ Key = $t.Key; Layer = $t.Layer; Present = $true; Claims = 0; Rebuilt = @(); Deferred = $true }
                continue
            }
            # A disk the reconcile below deletes first may still hang off the layer.
            $refusals = @($r.assessment.refusals | Where-Object {
                -not ($_ -eq 'retire_unclaimed_dependents' -and -not @($r.assessment.unclaimed | Where-Object { [string]$_.id -notin $disksFirst }).Count) })
            # Only unclaimed entries while dead workspaces' disks go first: deleting a disk can change what the
            # service holds on the layer (L0 2026-11-02: the old base went with its disk, and the entries a
            # restart rebuilt then fit). That layer is shown again on the next run, not deleted in this one.
            $deferred = $settleable.Count -and $refusals.Count -and -not @($refusals | Where-Object { $_ -ne 'retire_unclaimed_dependents' }).Count
            # The layer policy waits on any refusal (the service's state, or a delete not observed on this build without
            # the trial consent); a person's cleanup -Execute stops on it.
            if ($refusals.Count -and -not $deferred) {
                if (-not $Auto) { throw (L "서비스 상태가 레이어 $($t.Layer) 삭제를 거부합니다: $($refusals -join ', ')" "The service state refuses to delete layer $($t.Layer): $($refusals -join ', ')") }
                $deferred = $true
            }
            if ($r.target.layer_id -ne $t.Layer) {
                if ($Auto) { Set-LayerPolicy 'off' 'safety' }
                throw (L "미리보기 레이어($($r.target.layer_id))가 목록($($t.Layer))과 다릅니다." "The preview layer ($($r.target.layer_id)) differs from the list ($($t.Layer)).")
            }
            if (-not $r.delete_observed_on_this_build -and -not $Trial) {
                if (-not $Auto) { throw (L "이 빌드($build)에서 레이어 삭제는 시험 단계입니다. -Trial 을 붙이세요(D-20261028-01)." "On this build ($build) the layer delete is still a trial. Add -Trial (D-20261028-01).") }
                $deferred = $true
                $script:autoCleanResult.trial_needed = $true
                $script:autoCleanResult.trial_reason = 'command'
            }
            # The layer policy deletes on a build where this delete was not observed only when the person turned it on
            # for such builds too (trial_builds, review F1): the install's run consent does not cover deleting.
            if ($Auto -and -not $r.delete_observed_on_this_build -and -not (Get-LayerPolicy).trial_builds) { $deferred = $true; $script:autoCleanResult.trial_needed = $true; if (-not $script:autoCleanResult.trial_reason) { $script:autoCleanResult.trial_reason = 'policy' } }
            [pscustomobject]@{ Key = $t.Key; Layer = [string]$r.target.layer_id; Present = [bool]$r.assessment.present; Claims = @($r.target.claims).Count
                ClaimIds = @($r.target.claims | Where-Object { $_ } | ForEach-Object { ([string]$_.id).ToLowerInvariant() })
                Rebuilt = @($r.assessment.rebuilt_by_service | Where-Object { $_ } | ForEach-Object { [string]$_.id } | Sort-Object); Deferred = [bool]$deferred }
        })
        $later = @($plans | Where-Object Deferred)
        $plans = @($plans | Where-Object { -not $_.Deferred })
        if ($removeAll -and $later.Count) { Write-Host (L "  (레이어 $($later.Count)개는 끝난 작업 환경을 정리한 뒤 다시 확인해야 해서, 이번에는 작업 폴더를 지우지 않습니다)" "  ($($later.Count) layer(s) must be checked again after the ended VMs are cleaned up, so the work folder is not deleted this time)") }
        $script:autoCleanResult.deferred = $later.Count
        # The policy's yield is all or nothing here too: a layer it may not delete now (the service refuses, an ended
        # VM's disk hangs off it, a trial build without the consent) would keep the update blocked.
        if ($Auto -and $yielding -and $later.Count) { $script:autoCleanResult.reason = 'not_all_deletable'; return }
        if ($Auto -and $yielding) {
            # ... and every layer the census counts as this work folder's must be one this run deletes: a layer whose folder
            # is gone while its service entry is left (state layer_missing, as after the ProgramData loss of 2026-11-13,
            # I-177) is not deleted here and would keep the update blocked (second review F2).
            if (-not $pc) { $script:autoCleanResult.reason = 'state_unreadable'; return }
            $planned = @($plans | ForEach-Object { ([string]$_.Layer).Trim('{', '}').ToLowerInvariant() })
            $unlisted = @($pc.layers | Where-Object { $_.role -eq 'this_root' } | ForEach-Object { ([string]$_.id).Trim('{', '}').ToLowerInvariant() } | Where-Object { $_ -notin $planned })
            if ($unlisted.Count) { $script:autoCleanResult.reason = 'not_all_deletable'; $script:autoCleanResult.unlisted = $unlisted.Count; return }
        }
        if (-not $plans.Count -and -not $pending.Count -and ($Auto -or -not $settleable.Count) -and -not $removeAll) {
            Say $(if ($Auto -and $later.Count) { (L "지금 지울 수 있는 옛 레이어가 없습니다(레이어 $($later.Count)개는 다음 정리 때 다시 확인)." "No old layer can be deleted now ($($later.Count) layer(s) are checked again next time).") } else { (L '지울 것이 없습니다.' 'Nothing to delete.') })
            return
        }
        Say (L '지울 것:' 'To delete:')
        foreach ($w in $(if ($Auto) { @() } else { $settleable })) {
            Write-Host ("  {0}" -f $(if ($w.outcome.would_delete_storage) { (L "작업 환경 $($w.id) 의 디스크 $($w.outcome.would_delete_storage) (재부팅·비정상 종료로 끝난 VM, 안의 파일이 사라짐)" "disk $($w.outcome.would_delete_storage) of VM $($w.id) (a VM a restart or a crash ended; the files in it are lost)") } else { (L "작업 환경 $($w.id) 의 기록 정리(지울 자원 없음)" "the record of VM $($w.id) (nothing to delete)") }))
        }
        foreach ($p in $plans) {
            Write-Host ((L "  레이어 {0} ({1}, 함께 지워지는 서비스 자원 {2}개: 레이어·스냅샷·저장소, 그 레이어의 템플릿)" "  Layer {0} ({1}; {2} service resources go with it: layer, snapshots, storages, the layer's template)") -f $p.Layer, $(if ($p.Present) { (L '있음' 'present') } else { (L '이미 없음, 기록만 정리' 'already gone, record only') }), $p.Claims)
            # A restart gave part of the layer's template chain new ids (CmService client 1, I-109); they go with it.
            if ($p.Rebuilt.Count) { Write-Host ((L "      + 재부팅 때 Windows가 이 레이어에 다시 만든 항목 {0}개: {1}" "      + {0} entries Windows made again on this layer at a restart: {1}") -f $p.Rebuilt.Count, ($p.Rebuilt -join ', ')) }
        }
        foreach ($i in $pending) { Write-Host (L "  레이어 $($i.Layer) 삭제 결과 확인(지우지 않음, 기록만 갱신)" "  Layer $($i.Layer): check the delete result (nothing deleted, the record is updated)") }
        foreach ($p in $later) {
            if ($Auto) { Write-Host (L "  레이어 $($p.Layer): 이번에는 지우지 않음(서비스가 아직 거부하거나 끝난 작업 환경의 디스크가 남음, 다음 정리 때 다시 확인)" "  Layer $($p.Layer): not deleted this time (the service still refuses, or an ended VM's disk is left; checked again next time)") }
            else { Write-Host (L "  레이어 $($p.Layer): 끝난 작업 환경을 먼저 정리(디스크 삭제 포함)한 뒤 다음 cleanup -Execute 에서 다시 확인(이번에는 지우지 않음)" "  Layer $($p.Layer): the ended VMs are cleaned up first (disks included); the next cleanup -Execute checks it again (not deleted this time)") }
        }
        if ($removeAll -and -not $later.Count) { Write-Host (L "  작업 폴더 $Root`n  실행기 기록 $logDir" "  Work folder $Root`n  Launcher records $logDir") }
        # Confirmation by a person: typed '삭제', or the exact lists written out (-ExpectLayer, and
        # for -All the root itself with -ExpectRemove). An agent's own dry run is not a confirmation.
        $want = @($plans | ForEach-Object Layer | Sort-Object)
        # Under the layer policy the person's earlier 'config autoclean on' is the confirmation (layer-policy.json).
        if ($Auto) { }
        elseif ($ExpectLayer -or $ExpectRemove -or $ExpectStorage) {
            $given = @($ExpectLayer | ForEach-Object { $_.Trim().Trim('{', '}').ToLowerInvariant() } | Where-Object { $_ -and $_ -ne 'none' } | Sort-Object)
            if (($given -join ',') -ne ($want -join ',')) { throw (L "-ExpectLayer 가 지울 레이어와 다릅니다. 지울 레이어: $(if ($want.Count) { $want -join ',' } else { 'none' })" "-ExpectLayer differs from the layers to delete. Layers to delete: $(if ($want.Count) { $want -join ',' } else { 'none' })") }
            $givenDisks = @($ExpectStorage | ForEach-Object { $_.Trim().Trim('{', '}').ToLowerInvariant() } | Where-Object { $_ -and $_ -ne 'none' } | Sort-Object)
            if (($givenDisks -join ',') -ne ($wantDisks -join ',')) { throw (L "-ExpectStorage 가 지울 작업 환경 디스크와 다릅니다. 지울 디스크: $(if ($wantDisks.Count) { $wantDisks -join ',' } else { 'none' })" "-ExpectStorage differs from the VM disks to delete. Disks to delete: $(if ($wantDisks.Count) { $wantDisks -join ',' } else { 'none' })") }
            if ($removeAll -and (-not $ExpectRemove -or [IO.Path]::GetFullPath($ExpectRemove).TrimEnd('\') -ne $Root)) { throw (L "-All 은 -ExpectRemove 에 작업 폴더 전체 경로($Root)를 적어야 합니다." "-All needs the full work folder path ($Root) in -ExpectRemove.") }
        } else {
            # The word typed is the one shown, in the language of the messages.
            $deleteWord = L '삭제' 'delete'
            if ($yieldInVain) { Write-Host "  $yieldInVain" }
            $answer = try { Read-Host (L "계속하려면 '삭제'를 입력하세요" "Type 'delete' to go on") } catch { '' }
            if ($answer -ne $deleteWord) { Say (L '취소했습니다. 아무것도 지우지 않았습니다.' 'Cancelled. Nothing was deleted.'); return }
        }

        # A person's delete holds the prepare lock from the confirmation on (review F5, N2): no qualify, start or
        # automatic delete beside it. The layer policy's caller already holds it.
        if (-not $Auto) {
            $cleanupLock = Open-QualifyLock
            if (-not $cleanupLock) { throw (L '다른 준비·검증(prepare, qualify, run)이 이 작업 폴더에서 진행 중이라 지우지 않습니다. 끝난 뒤 다시 하세요.' 'Another preparation, check or start (prepare, qualify, run) is in progress in this work folder, so nothing is deleted. Try again when it ends.') }
        }
        if ($removeAll) { $recordPath = Join-Path ([IO.Path]::GetTempPath()) ("Wintainer-cleanup-{0:yyyyMMdd-HHmmss}.json" -f (Get-Date)) }
        else {
            New-Item -ItemType Directory -Force -Path $logDir | Out-Null
            $recordPath = Join-Path $logDir ("cleanup-{0:yyyyMMdd-HHmmss}.json" -f (Get-Date))
        }
        $script:autoCleanResult.record = $recordPath
        & $save ([ordered]@{ step = 'confirmed'; layers = $want; disks = $(if ($Auto) { @() } else { $wantDisks }); settle = $(if ($Auto) { @() } else { $settleIds })
            remove = @(if ($removeAll) { $Root; $logDir })
            by = if ($Auto) { 'layer_policy' } elseif ($ExpectLayer -or $ExpectRemove -or $ExpectStorage) { 'expect' } else { 'typed' }
            policy = if ($Auto) { Get-LayerPolicy } else { $null } })
        Say (L "정리 기록: $recordPath" "Cleanup record: $recordPath")
        if ($settleable.Count -and -not $Auto) {
            # The stop a restart or a crashed broker could not finish (D-20261101-01): the broker checks
            # again that each VM is gone and that each disk is that workspace's own before deleting it.
            Assert-NoUserSandbox
            Say (L "끝난 작업 환경 $($settleable.Count)개를 정리합니다." "Cleaning up $($settleable.Count) ended VM(s).")
            $reconcileArgs = @('workspace', 'reconcile', '--root', $Root, '--confirm-delete-storage', '--expect-storages', $(if ($wantDisks.Count) { $wantDisks -join ',' } else { 'none' }))
            if ($Trial) { $reconcileArgs += '--trial-unverified-build' }
            $rc = Invoke-Dbictl $reconcileArgs
            $rows = @(if ($rc.Json -and $rc.Json.ok) { $rc.Json.result.records })
            & $save ([ordered]@{ step = 'reconcile'; response = if ($rc.Json) { $rc.Json } else { $rc.Text } })
            foreach ($row in $rows) {
                $rowReason = if ($row.outcome.reason) { $row.outcome.reason } else { $row.outcome.error.code }
                Say ((L "  작업 환경 {0}… : {1}" "  VM {0}... : {1}") -f ([string]$row.id).Substring(0, 8), $(if ($row.settled) { (L "정리됨$(if ($row.outcome.storage) { "(디스크 $($row.outcome.storage))" })" "cleaned up$(if ($row.outcome.storage) { " (disk $($row.outcome.storage))" })") } else { (L "정리 못 함($rowReason)" "not cleaned up ($rowReason)") }))
            }
            # What became of the host timeouts a kernel debug VM among them left: read again, not assumed.
            $debugCleaned = @(try { Get-StaleKernelDebug @($settleable) } catch { })
            if ($debugCleaned.Count) {
                $debugNote = try { Get-KernelDebugLeftNote $debugCleaned @($settleable) $true (Test-KernelDebugTimeouts) $frontEnd } catch { '' }
                if ($debugNote) { Say $debugNote }
            }
            $missed = @($settleIds | Where-Object { $id = $_; -not @($rows | Where-Object { [string]$_.id -eq $id -and $_.settled }).Count })
            if ($missed.Count) { throw (L "작업 환경 정리가 확인되지 않아 여기서 멈춥니다(레이어는 지우지 않았습니다): $($missed -join ', ')" "Stopping here: the VM cleanup was not confirmed (no layer was deleted): $($missed -join ', ')") }
        }
        $yieldRecorded = $false
        foreach ($p in $plans) {
            # Windows may have started on the update while the layers before this one went (review F3): the rest waits.
            if ($Auto -and $yielding) {
                $busy = Get-UpdateActivityHold
                if ($busy) {
                    $script:autoCleanResult.deferred = @($plans).Count - @($script:autoCleanResult.deleted).Count
                    Say ((L '남은 레이어는 다음으로 미룹니다: ' 'The remaining layers wait for a later run: ') + $busy)
                    break
                }
            }
            Assert-NoUserSandbox
            $arguments = @('workspace', 'image-retire', '--root', $Root, '--image-key', $p.Key, '--expect-layer', $p.Layer,
                '--expect-rebuilt', $(if ($p.Rebuilt.Count) { $p.Rebuilt -join ',' } else { 'none' }), '--confirm-delete-image')
            if ($Trial) { $arguments += '--trial-unverified-build' }
            # Under the layer policy no person reads the entries the service rebuilt (review F2): CmService's snapshots and
            # storages are read around the delete instead, and any that vanish beyond the layer's claims and rebuilt
            # entries stop it and turn the policy off (the disks' C4 check, Resolve-StaleDisks).
            $entriesBefore = $null
            if ($Auto) {
                try { $entriesBefore = @(Get-ServiceEntries) } catch {}
                if ($null -eq $entriesBefore -and $yielding) {
                    # All or nothing: no layer after one that cannot be watched (second review F2).
                    $script:autoCleanResult.deferred = @($plans).Count - @($script:autoCleanResult.deleted).Count
                    Say (L 'CmService 상태를 읽지 못해 남은 레이어는 다음으로 미룹니다.' 'Could not read the CmService state, so the remaining layers wait for a later run.')
                    break
                }
                if ($null -eq $entriesBefore) { $script:autoCleanResult.deferred++; Say (L "CmService 상태를 읽지 못해 레이어 $($p.Layer) 는 다음 정리로 미룹니다." "Could not read the CmService state, so layer $($p.Layer) waits for the next cleanup."); continue }
            }
            # The yield is on record before its first delete is asked for (second review F3): a window closed during the
            # minutes a delete takes must not leave a yield the next check knows nothing of.
            if ($Auto -and $yielding -and -not $yieldRecorded) {
                try { Save-UpdateYieldRecord $script:updateYieldTarget }
                catch {
                    $unrecorded = $_.Exception.Message
                    Set-LayerPolicy 'off' 'safety'
                    throw (L "치운 기록을 남기지 못해 지우지 않았습니다: $unrecorded" "The yield could not be recorded, so nothing was deleted: $unrecorded")
                }
                $yieldRecorded = $true
            }
            Say (L "레이어 $($p.Layer) 를 지웁니다(서비스가 정리하는 데 1~3분)." "Deleting layer $($p.Layer) (the service takes 1 to 3 minutes).")
            $before = Get-LayerFolders
            $started = Get-Date
            $r = Invoke-Dbictl $arguments
            $after = Get-LayerFolders
            $result = if ($r.Json -and $r.Json.ok) { $r.Json.result } else { $null }
            $outcome = if ($result) { [string]$result.outcome } else { '' }
            $gone = @($before | Where-Object { $_ -notin $after })
            $unexpected = @($gone | Where-Object { $_ -ne $p.Layer })
            $vanished = @(if ($result) { $result.compute_systems_vanished })
            & $save ([ordered]@{ step = 'retire'; key = $p.Key; layer = $p.Layer; outcome = $outcome; seconds = [int]((Get-Date) - $started).TotalSeconds
                layer_folders_gone = $gone; compute_systems_vanished = $vanished; response = if ($r.Json) { $r.Json } else { $r.Text } })
            # Each check stops everything after it, the folder removal included. Under the layer policy such a stop also
            # turns the policy off: the next delete waits for a person's cleanup -Execute.
            $safetyStop = if ($unexpected.Count) { (L "지우려 하지 않은 레이어 폴더도 사라졌습니다: $($unexpected -join ', '). 여기서 멈춥니다. 기록: $recordPath" "Layer folders that were not meant to be deleted vanished too: $($unexpected -join ', '). Stopping here. Record: $recordPath") }
                # At most this layer's own template VM goes with it (I-89).
                elseif ($vanished.Count -gt 1) { (L "레이어 삭제 중 VM $($vanished.Count)개가 사라졌습니다(예상 최대 1). 여기서 멈춥니다. 기록: $recordPath" "$($vanished.Count) VMs vanished during the layer delete (at most 1 expected). Stopping here. Record: $recordPath") }
            if (-not $safetyStop -and $Auto) {
                $entriesAfter = $null
                try { $entriesAfter = @(Get-ServiceEntries) } catch {}
                $allowed = @($p.ClaimIds) + @($p.Rebuilt | ForEach-Object { ([string]$_).ToLowerInvariant() })
                $entriesGone = @()
                if ($null -ne $entriesAfter) { $afterIds = @($entriesAfter | ForEach-Object id); $entriesGone = @($entriesBefore | Where-Object { $_.id -notin $afterIds }) }
                # What vanished cannot be told: stop, as for an unexpected vanish (review F2).
                if ($null -eq $entriesAfter) { $safetyStop = L "레이어 $($p.Layer) 삭제 뒤 CmService 상태를 읽지 못했습니다. 여기서 멈춥니다. 기록: $recordPath" "Could not read the CmService state after deleting layer $($p.Layer). Stopping here. Record: $recordPath" }
                $entriesUnexpected = @($entriesGone | Where-Object { $_.id -notin $allowed })
                & $save ([ordered]@{ step = 'service_entries'; layer = $p.Layer; before = $entriesBefore.Count; after = $(if ($null -eq $entriesAfter) { 'unreadable' } else { $entriesAfter.Count })
                    gone = $entriesGone; unexpected = $entriesUnexpected })
                if ($entriesUnexpected.Count) {
                    $names = ($entriesUnexpected | ForEach-Object { "$($_.collection)/$($_.id)" }) -join ', '
                    $safetyStop = L "레이어 삭제 중 그 레이어 것이 아닌 CmService 항목 $($entriesUnexpected.Count)개도 사라졌습니다($names). 여기서 멈춥니다. 기록: $recordPath" "CmService entries that were not the layer's vanished during the delete ($names). Stopping here. Record: $recordPath"
                }
            }
            if ($safetyStop) {
                if ($Auto) { Set-LayerPolicy 'off' 'safety' }
                throw $safetyStop
            }
            if ($outcome -notin 'deleted', 'already_absent') {
                # An unfinished or failed automatic delete also turns the policy off: a person looks at it next.
                if ($Auto) { Set-LayerPolicy 'off' 'safety' }
                $outcomeText = if ($outcome) { $outcome } else { $r.Text.Trim() }
                throw (L "레이어 $($p.Layer) 삭제가 끝나지 않았습니다($outcomeText). 기록은 그대로 두었습니다. 나중에 cleanup -Execute 로 다시 확인합니다." "The delete of layer $($p.Layer) did not finish ($outcomeText). The records stay as they are; check again later with cleanup -Execute.")
            }
            Say ((L "삭제됨: {0} ({1}, {2:N0}초{3})" "Deleted: {0} ({1}, {2:N0} s{3})") -f $p.Layer, $outcome, ((Get-Date) - $started).TotalSeconds, $(if ($vanished.Count) { (L ", 함께 끝난 VM $($vanished.Count)개(그 레이어의 템플릿)" ", $($vanished.Count) VM(s) ended with it (the layer's template)") } else { '' }))
            $script:autoCleanResult.deleted += $p.Layer
        }
        # The time on record becomes the end of the deletes: a failed install logged while they ran is not a new failure
        # since the yield (third review a). The record itself is already there, so this may fail.
        if ($yieldRecorded) { try { Save-UpdateYieldRecord $script:updateYieldTarget -Touch } catch { } }
        foreach ($i in $pending) {
            $r = Invoke-Dbictl @('workspace', 'image-retire', '--root', $Root, '--image-key', $i.Key, '--reconcile')
            $outcome = if ($r.Json -and $r.Json.ok) { [string]$r.Json.result.outcome } else { '' }
            & $save ([ordered]@{ step = 'reconcile'; key = $i.Key; layer = $i.Layer; outcome = $outcome })
            Say (L "삭제 확인: 레이어 $($i.Layer) → $(if ($outcome) { $outcome } else { $r.Text.Trim() })" "Delete checked: layer $($i.Layer) -> $(if ($outcome) { $outcome } else { $r.Text.Trim() })")
        }
        $left = Get-LayerFolders
        Say (L "이 PC의 나머지 레이어 $($left.Count)개는 그대로입니다." "The other $($left.Count) layer(s) on this PC stay as they are.")
        # A person's yield: what the waiting update looks like now.
        if ($yielding -and -not $Auto) {
            $after = try { Get-UpdateBlock } catch { $null }
            if ($after) { Say ((Get-UpdateBlockLine $after) + $(if ($after.State -ne 'cleared') { ' ' + (Get-UpdateBlockAdvice $after) } else { '' })) }
            else { Say (L '기다리는 Windows 누적 업데이트는 보이지 않습니다. 다음 run 이 이미지를 다시 준비합니다.' 'No Windows cumulative update is seen waiting. The next run prepares the image again.') }
        }
        if ($later.Count -and $Auto) { Say (L "레이어 $($later.Count)개는 이번에 지우지 않았습니다(다음 정리 때 다시 확인)." "$($later.Count) layer(s) were not deleted this time (checked again next time)."); return }
        if ($later.Count) {
            $againCommand = "cleanup -Execute$(if ($removeAll) { ' -All' })$(if ($Trial) { ' -Trial' })"
            Say (L "레이어 $($later.Count)개는 끝난 작업 환경을 정리한 뒤 다시 확인해야 해서 이번에는 지우지 않았습니다. '$againCommand' 을 한 번 더 실행해 새 목록을 확인한 뒤 지우세요." "$($later.Count) layer(s) must be checked again after the ended VMs are cleaned up, so they were not deleted this time. Run '$againCommand' once more, check the new list, then delete.")
            return
        }

        if ($removeAll) {
            # The root holds the records proving which layers are Wintainer's, so it goes only when
            # every image's layer is verified gone. already_absent leaves no retirement marker, so
            # such an image still reads layer_missing.
            $absent = @($record.steps | Where-Object { $_.step -eq 'retire' -and $_.outcome -eq 'already_absent' } | ForEach-Object { $_.key })
            $notDone = @(Get-Images $build $inUse | Where-Object { $_.State -ne 'retired' -and -not ($_.State -eq 'layer_missing' -and $_.Key -in $absent) })
            if ($notDone.Count) { throw (L "아직 삭제가 확인되지 않은 이미지가 있어 작업 폴더를 남깁니다: $(($notDone | ForEach-Object { "$($_.Key.Substring(0, 8))…=$($_.State)/$($_.Marker)" }) -join ', ')" "The work folder stays: some image deletes are not confirmed yet: $(($notDone | ForEach-Object { "$($_.Key.Substring(0, 8))...=$($_.State)/$($_.Marker)" }) -join ', ')") }
            $sh = Invoke-Dbictl @('workspace', 'shutdown', '--root', $Root, '--confirm-stop')
            if (-not ($sh.Json -and ($sh.Json.ok -or $sh.Json.error.code -eq 'broker_unavailable'))) { throw (L "브로커를 끄지 못했습니다: $($sh.Text.Trim())" "Could not shut the broker down: $($sh.Text.Trim())") }
            for ($i = 0; $i -lt 20 -and $null -ne (Get-Workspaces); $i++) { Start-Sleep -Seconds 1 }
            if ($null -ne (Get-Workspaces)) { throw (L '브로커가 아직 이 작업 폴더를 잡고 있어 지우지 않습니다.' 'Not deleted: the broker still holds this work folder.') }
            Assert-NoUserSandbox
            if (Test-Path -LiteralPath $Root) {
                $owner = try { Get-Content -LiteralPath (Join-Path $Root 'owner.json') -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
                $me = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
                if (-not $owner -or $owner.kind -ne 'dbi.workspace-owner' -or $owner.sid -ne $me) { throw (L "이 사용자의 Wintainer 작업 폴더 표시(owner.json)가 없어 지우지 않습니다: $Root" "Not deleted: the folder has no Wintainer owner mark (owner.json) of this user: $Root") }
                Remove-OwnedFolder $Root '^(images|payload|workspaces)$' '^(owner\.json|broker\.lock)$'
            }
            & $save ([ordered]@{ step = 'removed'; path = $Root })
            # The lock file lives in the launcher folder, which goes next (review N1): released first.
            if ($cleanupLock) { $cleanupLock.Dispose(); $cleanupLock = $null }
            # Every file name this launcher writes here (host-safety review 2026-11-02: qualify, resolution and
            # the disk policy were missing, so a full removal stopped at this folder; 2026-11-09: the front end's
            # consent record cli.json, the language/theme settings.json and screenshot's default PNGs; 2026-11-13: the
            # layer policy layer-policy.json and prepare's prepare-state.json).
            Remove-OwnedFolder $logDir '^files$' '^(last-workspace-id\.txt|disk-policy\.json|layer-policy\.json|image-origins\.json|update-yield\.json(\.tmp)?|cli\.json|settings\.json|(action|demo|desktop|view|viewer|cleanup|qualify|prepare|resolution|hub|screenshot)-[^\\/]+)$'
            & $save ([ordered]@{ step = 'removed'; path = $logDir })
            Say (L "이 작업 폴더의 Wintainer 흔적을 이 PC에서 지웠습니다. 남은 것은 실행기 폴더($PSScriptRoot)와 정리 기록($recordPath)이며 직접 지우면 됩니다." "The Wintainer traces of this work folder are deleted from this PC. What is left is the launcher folder ($PSScriptRoot) and the cleanup record ($recordPath); delete them yourself.")
        }
    } finally {
        # Leaves no broker this command started itself (it refuses while a workspace is live).
        if ($startedBroker) { $null = Invoke-Dbictl @('workspace', 'shutdown', '--root', $Root, '--confirm-stop') }
        if ($cleanupLock) { $cleanupLock.Dispose() }
    }
}
# With -Json a failure is a result too: one object with ok false, then exit code 1 (the try ends after the switch).
try {
switch ($Command) {
    'start' {
        # The memory asked for, before anything else: out of range or more than this PC has is refused in words.
        # This PC's memory as dbictl counts it (host_memory_mb): the larger of what is installed and what Windows sees
        # of it, so that asking for the PC's nominal size passes (a 16 GB PC shows about 15.9 GB).
        $hostOs = try { Get-CimInstance Win32_OperatingSystem -ErrorAction Stop } catch { $null }
        $installedMb = try { [int64]((Get-CimInstance Win32_PhysicalMemory -ErrorAction Stop | Measure-Object -Property Capacity -Sum).Sum / 1MB) } catch { [int64]0 }
        $visibleMb = if ($hostOs) { [int64]($hostOs.TotalVisibleMemorySize / 1KB) } else { [int64]0 }
        $memoryProblem = Get-MemoryRequestProblem $MemoryMb ([Math]::Max($visibleMb, $installedMb)) $(if ($hostOs) { [int64]($hostOs.FreePhysicalMemory / 1KB) } else { 0 })
        if ($memoryProblem.Refuse) { throw $memoryProblem.Refuse }
        if ($memoryProblem.Note) { Say $memoryProblem.Note }
        # -Program (D-20261105-06): its window is the view, so no logged-on desktop; its folder or notepad comes along.
        $programRequest = $null
        if ($Program -and $Program.Trim()) {
            $programRequest = Get-ProgramRequest $Program
            $NoDesktop = $true
            if ($programRequest.Kind -eq 'host' -and -not (Test-ShareCovers $programRequest.Folder (Get-ShareRequests))) { $Share = @(@($Share) + $programRequest.Folder | Where-Object { $_ }) }
            if ($programRequest.Kind -eq 'app') { $App = @(@($App) + $programRequest.App | Where-Object { $_ } | Select-Object -Unique) }
        }
        # A kept VM (D-20261209-03): -Keep -Name <name> makes a new one, -Resume <name> runs an existing one again.
        # Its name is the VM's name too, so every other command finds it by that name while it runs.
        $script:keepAs = $null
        $script:resumeKept = $null
        if ($Keep -and $Resume) { throw (L '-Keep 과 -Resume 은 함께 쓰지 않습니다.' '-Keep and -Resume are not used together.') }
        if ($Keep -or $Resume) {
            if ($KernelDebug) { throw (L '보관 VM은 커널 디버거(--kd)와 함께 켤 수 없습니다.' 'A kept VM cannot be started with the kernel debugger (--kd).') }
            $keptName = Get-KeptName $(if ($Resume) { $Resume } else { $Name })
            if (-not $keptName) {
                throw (L "보관 VM의 이름은 영문 소문자·숫자·'-'·'_' 로 1~32자이고 글자나 숫자로 시작합니다(예: $frontEnd run --keep --name dev)." "A kept VM's name is 1 to 32 of a-z, 0-9, '-' and '_' and starts with a letter or a digit (for example: $frontEnd run --keep --name dev).")
            }
            $existing = Find-KeptVm $keptName
            if ($script:keptUnknown) { throw (L '보관 VM 목록을 읽지 못했습니다. 잠시 뒤 다시 실행하세요.' 'The kept VMs could not be listed. Run this again in a moment.') }
            if ($Keep) {
                if ($existing) { throw (L "'$keptName' 이름의 보관 VM이 이미 있습니다. 다시 켜려면 '$frontEnd start $keptName', 지우려면 '$frontEnd rm $keptName'." "A kept VM named '$keptName' already exists. Start it with '$frontEnd start $keptName', or delete it with '$frontEnd rm $keptName'.") }
                $script:keepAs = $keptName
            } else {
                if (-not $existing) { throw (L "'$keptName' 이름의 보관 VM이 없습니다($frontEnd ps -a 로 확인하세요). 새로 만들려면: $frontEnd run --keep --name $keptName" "There is no kept VM named '$keptName' (see $frontEnd ps -a). To make one: $frontEnd run --keep --name $keptName") }
                if ($existing.error) { throw (L "보관 VM '$keptName' 의 기록을 읽지 못했습니다($($existing.error))." "The record of the kept VM '$keptName' could not be read ($($existing.error)).") }
                # Its VM was cut off (a restart, a crash): the broker settles that record and leaves the disk.
                if ([string]$existing.state -eq 'needs_reconcile') {
                    Say (L "보관 VM '$keptName' 은(는) 켜진 채 끊겼습니다(PC 재시작 등). 기록을 정리하고 켭니다(디스크는 그대로)." "The kept VM '$keptName' was cut off while it ran (a restart of the PC, for example). Its record is settled first (the disk stays).")
                    $null = Resolve-KeptRecords
                    $existing = Find-KeptVm $keptName
                }
                if ($existing -and [string]$existing.state -eq 'running') { throw (L "보관 VM '$keptName' 은(는) 이미 켜져 있습니다($frontEnd ps)." "The kept VM '$keptName' already runs ($frontEnd ps).") }
                if ($existing -and [string]$existing.state -eq 'lost') { throw (L "보관 VM '$keptName' 의 디스크가 Windows에 없습니다. '$frontEnd rm $keptName' 으로 기록을 지우세요." "Windows no longer has the disk of the kept VM '$keptName'. Delete its record with '$frontEnd rm $keptName'.") }
                $script:resumeKept = $keptName
            }
            $Name = $keptName
        }
        # A plain VM does not take a kept VM's name: `rm <name>` would then name both, and rm deletes a kept VM's disk.
        elseif ($Name -and (Find-KeptVm $Name)) {
            throw (L "'$(Get-KeptName $Name)' 은(는) 보관 VM의 이름입니다. 그 VM을 켜려면 '$frontEnd start $(Get-KeptName $Name)', 새 VM에는 다른 이름을 주세요." "'$(Get-KeptName $Name)' is the name of a kept VM. Start that VM with '$frontEnd start $(Get-KeptName $Name)', or give the new VM another name.")
        }
        if ($Name) { Assert-NameFree $Name }
        # Every version (D-20261103-01): a Windows build or package not qualified on this PC yet is qualified here
        # first, under the same -Trial consent, instead of stopping with "run qualify -Trial". A prepare that is
        # qualifying or deleting old layers right now (the overview's, after a Windows update) is waited for first.
        $wantDesktop = [bool](-not $NoDesktop -and -not $RdpViewer -and -not $SeparateSession)
        # The lock is held from here until the workspace is registered (Request-Workspace lets it go), so neither a
        # prepare's check nor an automatic layer delete runs between this decision and the VM (review F4).
        $lock = Wait-PrepareLock -Hold
        try {
        # Once more under the lock: of two runs of this launcher at the same moment, the second sees the first's VM.
        if ($Name) { Assert-NameFree $Name }
        # A Windows cumulative update that waits to install (2026-11-15, I-180): said before a VM (and maybe a new image)
        # is made. The run goes on: the person asked for a VM now.
        $updateBlock = try { Get-UpdateBlock } catch { $null }
        if ($updateBlock) { Say (Get-UpdateStartNotice $updateBlock) }
        $need = Get-QualifyNeed -WantDesktop $wantDesktop
        if ($need) {
            if (-not $Trial) { throw (L "이 PC·Windows 빌드(또는 이 묶음)는 아직 검증 전입니다($need). 시험 단계 동의가 꺼져 있습니다. 'wintainer config trial on' 으로 켜거나 --trial 을 붙이면 먼저 자동으로 검증하고 켭니다(예전 쓰는 법: start -Trial)." "This PC and Windows build (or this package) are not checked yet ($need), and the trial consent is off. With 'wintainer config trial on' or --trial, run checks them first by itself and then starts the VM (old form: start -Trial).") }
            # Refused before the check when it could only end at the image limit (no failed self-test is recorded).
            $limitHold = Get-ImageLimitHold
            if ($limitHold) { throw $limitHold }
            Say (L "Windows 호환성을 확인합니다($need). 검증용 VM은 자동으로 종료되고 이후 요청한 VM이 시작됩니다. 검증에 15분 이상 걸릴 수 있습니다." "Checking Windows compatibility ($need). The temporary VM closes automatically before the requested VM starts. This check can take 15 minutes or more.")
            # Under the lock start already holds.
            Invoke-QualifyCore -FromStart
        }
        Assert-Qualified
        if ($need) { Say (L '호환성 검증을 마쳤습니다. 요청한 VM을 시작합니다.' 'Compatibility check complete. Starting the requested VM.') }
        $script:startLock = $lock
        $lock = $null
        $wid = (Start-Workspace).Id
        } finally {
            if ($lock) { $lock.Dispose() }
            if ($script:startLock) { $script:startLock.Dispose(); $script:startLock = $null }
        }
        $partial = 0
        # The window is a view only: when it cannot open, the VM runs on and the rest of the start still happens.
        if (-not $NoViewer) {
            try { $null = Open-Viewer $wid }
            catch { Say (L "VM 창을 열지 못했습니다: $($_.Exception.Message) VM은 켜져 있습니다(나중에 wintainer view 로 엽니다)." "Could not open the VM window: $($_.Exception.Message) The VM runs (open it later with wintainer view)."); $partial++ }
        }
        # The logged-on desktop as this start's --json answer names it: none (not asked for), unavailable (not usable
        # on this build), or what Get-DesktopState reads from the logon (ready, preparing, skipped, failed).
        $desktopState = 'none'
        if (-not $NoDesktop -and -not $RdpViewer -and -not $SeparateSession) {
            # On a locally qualified build the desktop opens only where qualify saw it hold (D-20261102-03): the
            # guest's OOBE pin no longer names the UBR, so that hold is what checks this UBR.
            $qd = Get-QualifiedDesktop
            if ($qd.Local -and $qd.Ok -eq $false) { $desktopState = 'unavailable'; Say (L "이 빌드에서는 진짜 바탕화면이 되지 않았습니다(qualify 결과$(if ($qd.Reason) { ": $($qd.Reason)" })). AI 창 보기로 씁니다.$($qd.Hint)" "The logged-on desktop did not work on this build (qualify result$(if ($qd.Reason) { ": $($qd.Reason)" })). The AI window view is used.$($qd.Hint)") }
            elseif ($qd.Local -and $qd.Ok -ne $true) { $desktopState = 'unavailable'; Say (L "이 빌드에서 진짜 바탕화면은 아직 검증되지 않았습니다(qualify$(if ($qd.Skipped) { " 건너뜀: $($qd.Skipped)" })). AI 창 보기로 씁니다. 쓰려면 qualify -Trial 을 다시 하세요(-NoDesktop 없이)." "The logged-on desktop is not checked on this build yet (qualify$(if ($qd.Skipped) { " skipped: $($qd.Skipped)" })). The AI window view is used. To use it, run qualify -Trial again (without -NoDesktop).") }
            # A Windows part the VM has no analyzed row for is taken only where this PC's record shows the hold passed
            # with exactly the DLL of now ($qd.DllMatched). Without that (no local record, or one that does not name
            # the DLL) the VM decides by itself, and the result is waited for so that its refusal is said here instead
            # of leaving a start that silently stays in the app-window view (D-20261129-01, I-189).
            # The viewer way of logging on (-DesktopVia viewer) carries no word, so it is waited for like the others.
            # There the logon is left to finish by itself after this run, unless a size (Start-Desktop waits for it)
            # or --wait-desktop asks for the desktop to be there when the run ends (2026-12-08).
            elseif ($qd.DllMatched -and $DesktopVia -ne 'viewer') {
                $null = Start-Desktop $wid -Wait:$WaitDesktop -Size $Resolution -AcceptUnverifiedPart
                $desktopState = Get-DesktopState $script:lastDesktop
                if ($WaitDesktop -and (Test-DesktopMissing $script:lastDesktop)) { $partial++ }
            }
            else {
                $null = Start-Desktop $wid -Wait -Size $Resolution
                $desktopState = Get-DesktopState $script:lastDesktop
                # The VM runs, but without the desktop that was asked for (the VM refused the part, or the logon did
                # not end well): partly done (exit 3), which the overview shows.
                if (Test-DesktopMissing $script:lastDesktop) { $partial++ }
            }
        }
        # The screen size (D-20261110-02): in every VM, after its logged-on desktop when it has one (Start-Desktop waits
        # for the logon when a size is asked).
        if ($Resolution -and $ResolutionVia -ne 'rdp') { if (-not (Set-VmResolution $wid $Resolution)) { $partial++ } }
        if ($Network -eq 'proxy') {
            try { Enable-Network $wid }
            catch { Say (L "네트워크를 켜지 못했습니다: $($_.Exception.Message) VM은 네트워크 없이 켜져 있습니다." "Could not turn the network on: $($_.Exception.Message) The VM runs without a network."); $partial++ }
        }
        Clear-FileCopies $wid
        $shares = Add-Shares $wid
        if ($shares.Done -lt $shares.Asked) { $partial++ }
        $apps = Add-Apps $wid
        if ($apps.Done -lt $apps.Asked) { $partial++ }
        if ($programRequest) {
            # Not $command: that is this script's -Command parameter (PowerShell names ignore case; its ValidateSet refuses).
            $programLine = switch ($programRequest.Kind) {
                'host' { $g = Get-GuestProgramPath $programRequest.Host $shares.Items; if ($g) { Get-ProgramCommand $g $programRequest.Arguments } }
                'app' { if (@($apps.Items | Where-Object { $_.App -eq $programRequest.App -and $_.Shown }).Count) { Get-ProgramCommand 'C:\Users\Public\Desktop\메모장.exe' $programRequest.Arguments } }
                default { $programRequest.Command }
            }
            if (-not $programLine) {
                Say (L "프로그램을 띄우지 못했습니다: 그 프로그램(폴더)이 VM에 붙지 않았습니다($Program)." "Could not start the program: it (or its folder) did not reach the VM ($Program).")
                $partial++
            } else {
                $started = try { Start-GuestProgram $wid $programLine } catch { [pscustomobject]@{ Outcome = 'unknown'; Reason = $_.Exception.Message } }
                switch ($started.Outcome) {
                    'started' { Say (L "VM에서 실행했습니다(pid $($started.Pid)): $programLine" "Started in the VM (pid $($started.Pid)): $programLine") }
                    'failed' { Say (L "VM에서 프로그램을 시작하지 못했습니다($(Get-SafeText $started.Error 40), Windows 오류 $(Get-Win32Text $started.Win32)): $programLine" "Could not start the program in the VM ($(Get-SafeText $started.Error 40), Windows error $(Get-Win32Text $started.Win32)): $programLine"); $partial++ }
                    'refused' { Say (L "VM이 프로그램 실행을 거부했습니다: $($started.Reply | ConvertTo-Json -Compress)" "The VM refused to run the program: $($started.Reply | ConvertTo-Json -Compress)"); $partial++ }
                    default { Say (L "VM에서 프로그램이 시작됐는지 확인하지 못했습니다($($started.Reason)). 창은 wintainer screenshot 으로 보세요: $programLine" "Could not confirm that the program started in the VM ($($started.Reason)). See its window with wintainer screenshot: $programLine"); $partial++ }
                }
            }
        }
        # The next commands name this VM the way they find it: by the label the broker keeps (Request-Workspace's
        # spelling), quoted for PowerShell when it is more than one plain word, else by the start of its id.
        $self = if ($packaged) { '.\wintainer.ps1' } else { '.\scripts\wintainer.ps1' }
        $hintLabel = if ($Name) { ($Name -replace '[\x00-\x1f]', ' ' -replace '"', "'").Trim() } else { '' }
        if ($hintLabel.Length -gt 64) { $hintLabel = $hintLabel.Substring(0, 64) }
        $short = if (-not $hintLabel) { $wid.Substring(0, 12) } elseif ($hintLabel -match '^[\w.-]+$') { $hintLabel } else { "'" + ($hintLabel -replace "'", "''") + "'" }
        Say ((L "다음: {0} ps  /  {0} exec {1} cmd.exe /c dir  /  {0} screenshot {1}  /  {0} stop {1}" "Next: {0} ps  /  {0} exec {1} cmd.exe /c dir  /  {0} screenshot {1}  /  {0} stop {1}") -f $self, $short)
        $keptStarted = if ($script:keepAs) { $script:keepAs } else { $script:resumeKept }
        if ($keptStarted) {
            Say ((L "보관 VM '{1}': 꺼도 디스크가 남습니다. 끄기 {0} stop {1}  /  다시 켜기 {0} start {1}  /  디스크까지 지우기 {0} rm {1}. 이 Windows 빌드와 지금의 이미지에 묶여 있어, Windows 누적 업데이트 뒤에는 다시 켜지지 않을 수 있습니다." "Kept VM '{1}': its disk stays when it is stopped. Stop: {0} stop {1}  /  start again: {0} start {1}  /  delete it with its disk: {0} rm {1}. It is bound to this Windows build and the current image, so it may not start again after a Windows cumulative update.") -f $self, $keptStarted)
        }
        # partial: the VM runs, but something asked for with it (window, desktop, network, a mount, the program) did not arrive.
        if ($Json) {
            # desktop: none | ready | preparing (the logon goes on for up to a minute after this answer) | skipped |
            # unavailable | failed.
            $started = [ordered]@{ ok = $true; vm = $wid; name = $hintLabel; partial = [bool]$partial; desktop = $desktopState }
            # kept: the kept VM this VM is (its disk stays when it is stopped), else absent.
            if ($keptStarted) { $started.kept = $keptStarted }
            if ($desktopState -eq 'skipped' -and $script:lastDesktop) { $started.desktop_reason = [string]$script:lastDesktop.skipped }
            # A Windows cumulative update that waits behind this work folder's image: said in the result too.
            if ($updateBlock) { $started.windows_update_notice = [string](Get-UpdateStartNotice $updateBlock) }
            ConvertTo-AsciiJson $started
        }
        # Once, while nobody has decided it: may Wintainer get out of a blocked Windows update's way by itself?
        try { Request-LayerPolicy } catch { Say (L "레이어 자동 정리를 정하지 못했습니다: $($_.Exception.Message)" "The automatic layer cleanup was not decided: $($_.Exception.Message)") }
        # 3: the VM runs, but the network, a folder/file or the -Program did not arrive (the hub tells the person).
        if ($partial) { exit 3 }
    }
    'viewer' { $null = Open-Viewer (Resolve-Id) }
    'hub' {
        # The overview (Wintainer.exe next to dbictl): its 새 VM runs this launcher's start, so new workspaces get
        # the same agent wait and logged-on desktop as here.
        # In a package the overview is wintainer-gui.exe: a Wintainer.exe there would take `wintainer` in cmd.exe (.EXE comes
        # before .CMD in PATHEXT) away from wintainer.cmd. The build tree keeps the target's own name.
        $hubExe = Join-Path (Split-Path $dbictl -Parent) $(if ($packaged) { 'wintainer-gui.exe' } else { 'Wintainer.exe' })
        if (-not (Test-Path -LiteralPath $hubExe)) { throw (L "모아 보기 실행 파일이 없습니다: $hubExe" "The overview program is missing: $hubExe") }
        $hubArgs = @('--root', "`"$Root`"", '--launcher', "`"$PSCommandPath`"")
        if ($Trial) { $hubArgs += '--trial' }
        # Opened without the consent on a trial build, the overview's 새 VM is refused: say so where it opens.
        if (-not $Trial) {
            $plan = try { Get-Plan } catch { $null }
            if ($plan -and -not $plan.can_execute -and $plan.trial.eligible) {
                Say (L "이 Windows 빌드는 시험 단계인데 동의 없이 열어, 모아 보기 창의 '새 VM'은 거부됩니다. 'wintainer config trial on' 으로 다시 켜거나 'wintainer gui --trial' 로 여세요." "This Windows build is a trial build and the overview was opened without the trial consent, so its New VM is refused. Turn the consent back on with 'wintainer config trial on', or open it with 'wintainer gui --trial'.")
            }
        }
        $p = Use-WintainerLanguage { Start-Process -FilePath $hubExe -ArgumentList $hubArgs -PassThru }
        Say (L "모아 보기 창을 열었습니다(pid $($p.Id)). VM을 더블클릭하면 그 VM 창이 뜹니다. 닫아도 VM은 계속 돕니다." "The overview is open (pid $($p.Id)). Double-click a VM to open its window. Closing the overview does not stop any VM.")
    }
    'desktop' {
        # An explicit request still runs; it only warns where the local qualification did not see the desktop hold.
        # The VM is found first: a wrong name is answered before any warning about the desktop.
        $wid = Resolve-Id
        $qd = Get-QualifiedDesktop
        if ($qd.Local -and $qd.Ok -ne $true) {
            Say (L '경고: 이 빌드에서 진짜 바탕화면은 qualify에서 검증되지 않았습니다. 로그온 약 2분 뒤 VM이 다시 시작될 수 있습니다(OOBE 감시, I-67).' 'Warning: qualify did not check the logged-on desktop on this build. The VM may restart about 2 minutes after the logon (OOBE monitor, I-67).')
        }
        if ($TakeOver) {
            $holder = Get-DesktopHolder $wid
            # Held back (I-145, lab 2026-11-04): in this guest a logged-off desktop session leaves no console session
            # at all, so the holder's AI agent has nowhere to run afterwards. Until that is solved, handing over
            # would leave the holder without automation; stopping it is the way to free the desktop.
            if ($holder -and $env:WINTAINER_HANDOVER_EXPERIMENT -ne '1') {
                $blockedKo = "바탕화면 넘기기는 아직 막아 두었습니다: 넘겨준 VM({0})은 AI가 일할 세션을 잃습니다(실험실 확인, I-145). " +
                             "지금은 그 VM을 끄면(wintainer stop {0}) 이 VM이 바탕화면을 받을 수 있습니다: wintainer desktop <이 VM>"
                $blockedEn = "Handing the desktop over is still blocked: the VM that gives it ({0}) would lose the session the AI works in (lab finding, I-145). " +
                             "For now, stop that VM (wintainer stop {0}); then this VM can take the desktop: wintainer desktop <this VM>"
                throw ((L $blockedKo $blockedEn) -f $holder)
            }
            if ($holder) {
                Say (L "작업 환경 $holder 의 진짜 바탕화면을 이 VM으로 넘깁니다. 그 바탕화면에 열린 프로그램은 닫히고, 그 VM은 앱 창 보기로 계속 돕니다." "Handing the logged-on desktop of VM $holder over to this VM. Programs open on that desktop close; that VM goes on in the app-window view.")
                $released = Release-DesktopHolder $holder
                if (-not $released.Released) { throw (L "바탕화면을 넘기지 못했습니다($($released.Reason)). 그 VM은 그대로입니다." "Could not hand the desktop over ($($released.Reason)). That VM is unchanged.") }
                Say ((L "{0} 의 바탕화면을 놓았습니다({1:N0}초)." "{0} gave up its desktop ({1:N0} s).") -f $holder, $released.Seconds)
            }
        }
        $verifiedHere = try { [bool]((Get-QualifiedDesktop).DllMatched) } catch { $false }
        $null = Start-Desktop $wid -Wait -Size $Resolution -AcceptUnverifiedPart:$verifiedHere
        $desktopResult = $script:lastDesktop
        # The screen size (D-20261110-02) also when the desktop was not made: the virtual monitor does not need it.
        $resolutionOk = if ($Resolution -and $ResolutionVia -ne 'rdp') { Set-VmResolution $wid $Resolution } else { $true }
        # The exit code says what happened (2026-11-09): 3 when the desktop was not tried (the user's Sandbox runs,
        # another VM has it), 1 when the logon did not give this VM the console desktop or the size was not set.
        if ($desktopResult -and $desktopResult.skipped) { exit 3 }
        if (-not ($desktopResult -and $desktopResult.console_attached -and -not $desktopResult.hidden_logon_incomplete)) { exit 1 }
        if (-not $resolutionOk) { exit 1 }
    }
    'resolution' {
        # A running VM's screen size (D-20261110-02): exit 0 when the VM's screen is at that size, 1 otherwise.
        $wid = Resolve-Id
        if (-not (Set-VmResolution $wid $Resolution)) { exit 1 }
    }
    'view' {
        $wid = Resolve-Id
        $out = Join-Path $logDir ("view-{0:yyyyMMdd-HHmmss}.json" -f (Get-Date))
        $p = Start-HelperProcess $dbictl @('workspace', 'view', '--root', "`"$Root`"", '--id', $wid) $out
        $url = $null
        for ($i = 0; $i -lt 30 -and -not $url; $i++) {
            Start-Sleep -Milliseconds 500
            $t = Get-Content -LiteralPath $out -Raw -ErrorAction SilentlyContinue
            if ($t) { try { $url = ($t | ConvertFrom-Json).viewer } catch {} }
        }
        if (-not $url) { throw (L "브라우저 뷰어 주소를 얻지 못했습니다: $(Get-Content ($out + '.err') -Raw -ErrorAction SilentlyContinue)" "Could not get the browser viewer address: $(Get-Content ($out + '.err') -Raw -ErrorAction SilentlyContinue)") }
        Say (L "AI 세션 화면: $url (dbictl pid $($p.Id), 끝낼 때 Stop-Process -Id $($p.Id))" "AI session screen: $url (dbictl pid $($p.Id); to end it: Stop-Process -Id $($p.Id))")
        Start-Process $url
    }
    'run' {
        # Starts one program on the AI's desktop in the guest (agent `run`), shown in the DbiView window.
        $wid = Resolve-Id
        $started = Start-GuestProgram $wid $Exe
        switch ($started.Outcome) {
            'started' {
                if ($started.Waited) { Say ((L "게스트에서 실행했습니다(pid {0}, 시작에 {1:N1}초): {2}" "Started in the VM (pid {0}, {1:N1} s to start): {2}") -f $started.Pid, ($started.ElapsedMs / 1000), $Exe) }
                else { Say (L "게스트에서 실행했습니다(pid $($started.Pid)): $Exe" "Started in the VM (pid $($started.Pid)): $Exe") }
            }
            'failed' { throw (L "VM 안에서 그 프로그램을 시작하지 못했습니다(Windows 오류 $(Get-Win32Text $started.Win32)): $Exe" "The VM could not start that program (Windows error $(Get-Win32Text $started.Win32)): $Exe") }
            'refused' { throw (L "게스트가 실행을 거부했습니다: $($started.Reply | ConvertTo-Json -Compress)" "The VM refused to run it: $($started.Reply | ConvertTo-Json -Compress)") }
            default {
                # Not known whether it started: not a success (exit code), and how to look.
                throw ((L "게스트에서 시작했는지 확인하지 못했습니다({0}). 창이 떴는지 wintainer screenshot으로 확인하세요: {1}" "Could not confirm that it started in the VM ({0}). Check its window with wintainer screenshot: {1}") -f $started.Reason, $Exe)
            }
        }
    }
    'exec' {
        # A program in the VM, the way docker exec runs one: its output comes here and its exit code is this command's.
        # A window program (notepad, a browser) is only started under the default -ExecMode auto, as before.
        # Exit codes of this command itself: 124 the time limit ended the program, 125 the VM could not be asked,
        # 127 the VM could not start the program.
        $wid = Resolve-Id
        $exitWith = 0
        try {
            if (-not $PSBoundParameters.ContainsKey('Exe') -or -not $Exe.Trim()) { throw (L 'exec 에는 프로그램이 있어야 합니다.' 'exec needs a program.') }
            $plainStart = $ExecMode -eq 'detach'
            if (-not $plainStart) {
                $encoding = Get-OutputEncoding $OutputEncoding
                # Text: the program's lines flow to the output as they come.
                if ($Json) { Invoke-GuestExec $wid $Exe $ExecMode $WorkDir $TimeoutSeconds $encoding -Collect }
                else { Invoke-GuestExec $wid $Exe $ExecMode $WorkDir $TimeoutSeconds $encoding }
                if ($script:execOutcome.Outcome -eq 'old_agent') {
                    [Console]::Error.WriteLine((L '이 VM은 출력을 돌려주는 exec 가 생기기 전에 켠 것이라 시작만 합니다(출력·종료 코드 없음). 새로 켠 VM에서는 됩니다.' 'This VM was started before exec could return output, so the program is only started (no output, no exit code). A newly started VM does it.'))
                    $plainStart = $true
                }
            }
            if ($plainStart) {
                $started = Start-GuestProgram $wid $Exe
                if ($started.Outcome -eq 'started') {
                    if ($Json) { ConvertTo-AsciiJson ([ordered]@{ ok = $true; vm = $wid; outcome = 'detached'; detached = $true; pid = $started.Pid }) }
                    else { Say (L "게스트에서 실행했습니다(pid $($started.Pid)): $Exe" "Started in the VM (pid $($started.Pid)): $Exe") }
                } elseif ($started.Outcome -eq 'failed') {
                    $exitWith = 127
                    throw (L "VM 안에서 그 프로그램을 시작하지 못했습니다(Windows 오류 $(Get-Win32Text $started.Win32)): $Exe" "The VM could not start that program (Windows error $(Get-Win32Text $started.Win32)): $Exe")
                } else { throw ((L "게스트에서 시작했는지 확인하지 못했습니다({0}): {1}" "Could not confirm that it started in the VM ({0}): {1}") -f $(if ($started.Reason) { $started.Reason } else { $started.Reply | ConvertTo-Json -Compress }), $Exe) }
            } else {
                $o = $script:execOutcome
                $report = [ordered]@{ ok = $true; vm = $wid; outcome = $o.Outcome; exit_code = $null; pid = $o.Pid; detached = $false; timed_out = $false
                                      stdout = $o.Stdout; stderr = $o.Stderr; output_cut = [bool]$o.Cut; dropped_bytes = $o.Dropped }
                switch ($o.Outcome) {
                    'exited' { $report.exit_code = $o.ExitCode; $exitWith = ConvertTo-ExitCode $o.ExitCode }
                    'detached' {
                        $report.detached = $true
                        if (-not $Json) { [Console]::Error.WriteLine((L "창 프로그램이라 시작만 했습니다(pid $($o.Pid)). 끝날 때까지 기다리려면 --wait 를 붙이세요." "A window program: only started (pid $($o.Pid)). To wait for it to end, add --wait.")) }
                    }
                    'timeout' {
                        $report.timed_out = $true; $exitWith = 124
                        if (-not $Json) { [Console]::Error.WriteLine((L "$TimeoutSeconds 초가 지나 프로그램을 끝냈습니다." "The program was ended after $TimeoutSeconds s.")) }
                    }
                    'failed' {
                        $exitWith = 127
                        throw (L "VM 안에서 그 프로그램을 시작하지 못했습니다(Windows 오류 $(Get-Win32Text $o.Win32)): $Exe" "The VM could not start that program (Windows error $(Get-Win32Text $o.Win32)): $Exe")
                    }
                    default { throw ((L "프로그램이 어떻게 됐는지 확인하지 못했습니다({0}): {1}" "Could not tell what became of the program ({0}): {1}") -f $o.Reason, $Exe) }
                }
                if (-not $Json -and $o.Dropped) { [Console]::Error.WriteLine((L "출력 $($o.Dropped) 바이트를 읽기 전에 잃었습니다(프로그램이 읽는 속도보다 빨리 썼습니다)." "$($o.Dropped) bytes of output were lost before they were read (the program wrote faster than it was read).")) }
                if ($Json) { ConvertTo-AsciiJson $report }
            }
        } catch {
            if (-not $exitWith) { $exitWith = 125 }
            if ($Json) { ConvertTo-AsciiJson ([ordered]@{ ok = $false; vm = $wid; error = [string]$_.Exception.Message; exit_code = $exitWith }) }
            else { [Console]::Error.WriteLine((L '오류: {0}' 'Error: {0}') -f (Get-CleanOutput ([string]$_.Exception.Message))) }
        } finally { Remove-JobActionFile }
        if ($exitWith) { exit $exitWith }
    }
    'cp' {
        # docker cp: a file or folder of this PC into the VM, or out of it.
        $wid = Resolve-Id
        if (-not $Direction -or -not $HostPath -or -not $GuestPath) { throw (L "cp <이 PC의 경로> <VM>:<VM 안 경로>  또는  cp <VM>:<VM 안 경로> <이 PC의 경로>" "cp <PATH ON THIS PC> <VM>:<PATH IN THE VM>  or  cp <VM>:<PATH IN THE VM> <PATH ON THIS PC>") }
        try { $done = Copy-WithVm $wid $Direction $HostPath $GuestPath } finally { Remove-JobActionFile }
        $skipped = if ($done.SkippedLinks) { (L " (링크 $($done.SkippedLinks)개는 건너뜀)" " ($($done.SkippedLinks) link(s) skipped)") } else { '' }
        if ($Json) { ConvertTo-AsciiJson ([ordered]@{ ok = $true; vm = $wid; direction = $Direction; files = $done.Files; bytes = $done.Bytes; skipped_links = $done.SkippedLinks; target = $done.Target }) }
        else { Say ((L "복사했습니다: 파일 {0}개, {1:N2} MB → {2}{3}" "Copied: {0} file(s), {1:N2} MB -> {2}{3}") -f $done.Files, ([double]$done.Bytes / 1MB), (Get-SafeText $done.Target 260), $skipped) }
    }
    'click' {
        $wid = Resolve-Id
        if (@($Point).Count -ne 2) { throw (L 'click <VM> <X> <Y> [--right] [--double] [--window HWND]' 'click <VM> <X> <Y> [--right] [--double] [--window HWND]') }
        if ($Window -and ($RightButton -or $DoubleClick)) { throw (L '--window 클릭은 왼쪽 한 번만 됩니다.' 'A --window click is a single left click.') }
        if ($RightButton -and $DoubleClick) { throw (L '--right 와 --double 은 함께 쓰지 않습니다.' '--right and --double do not go together.') }
        $action = @{ cmd = 'click'; x = $Point[0]; y = $Point[1] } + (Get-WindowTarget $wid $Window)
        if ($DoubleClick) { $action.count = 2 }
        if ($RightButton) { $action.button = 'right' }
        Send-Input $wid $action 'click' ((L '클릭했습니다: ({0}, {1}){2}' 'Clicked: ({0}, {1}){2}') -f $Point[0], $Point[1], $(if ($RightButton) { (L ' 오른쪽' ' right') } elseif ($DoubleClick) { (L ' 두 번' ' double') } else { '' }))
    }
    'move' {
        $wid = Resolve-Id
        if (@($Point).Count -ne 2) { throw 'move <VM> <X> <Y>' }
        Send-Input $wid @{ cmd = 'move'; x = $Point[0]; y = $Point[1] } 'move' ((L '포인터를 옮겼습니다: ({0}, {1})' 'Pointer moved: ({0}, {1})') -f $Point[0], $Point[1])
    }
    'scroll' {
        $wid = Resolve-Id
        if (@($Point).Count -ne 2 -or -not $Delta -or $Delta -lt -30 -or $Delta -gt 30) { throw (L 'scroll <VM> <X> <Y> <칸수: -30..30, 0 제외> [--horizontal]' 'scroll <VM> <X> <Y> <NOTCHES: -30..30, not 0> [--horizontal]') }
        $action = @{ cmd = 'scroll'; x = $Point[0]; y = $Point[1]; delta = $Delta }
        if ($Horizontal) { $action.horizontal = $true }
        Send-Input $wid $action 'scroll' ((L '휠을 돌렸습니다: ({0}, {1}) {2}칸' 'Wheel turned: ({0}, {1}) {2} notch(es)') -f $Point[0], $Point[1], $Delta)
    }
    'drag' {
        $wid = Resolve-Id
        if (@($Point).Count -ne 4) { throw 'drag <VM> <X1> <Y1> <X2> <Y2>' }
        Send-Input $wid @{ cmd = 'drag'; x = $Point[0]; y = $Point[1]; x2 = $Point[2]; y2 = $Point[3] } 'drag' ((L '끌었습니다: ({0}, {1}) → ({2}, {3})' 'Dragged: ({0}, {1}) -> ({2}, {3})') -f $Point[0], $Point[1], $Point[2], $Point[3])
    }
    'type' {
        $wid = Resolve-Id
        if (-not $PSBoundParameters.ContainsKey('Text') -or -not $Text) { throw (L 'type <VM> <글> [--window HWND]' 'type <VM> <TEXT> [--window HWND]') }
        Send-Input $wid (@{ cmd = 'type'; text = $Text } + (Get-WindowTarget $wid $Window)) 'type' ((L '입력했습니다: {0}자' 'Typed: {0} character(s)') -f $Text.Length)
    }
    'key' {
        $wid = Resolve-Id
        if (-not $Keys) { throw (L 'key <VM> <키> (예: enter, ctrl+s, alt+f4, win+r) [--window HWND]' 'key <VM> <KEY> (for example enter, ctrl+s, alt+f4, win+r) [--window HWND]') }
        $codes = ConvertTo-KeyCodes $Keys
        if ($Window) {
            # A window takes one key at a time (posted to it): pressed, then released.
            if ($codes.Count -ne 1) { throw (L '--window 에는 키 하나만 보냅니다(조합 키는 화면 입력으로).' 'A --window key is one key (send a chord as screen input).') }
            $target = Get-WindowTarget $wid $Window
            $null = Control $wid (@{ cmd = 'key'; vk = $codes[0]; down = $true } + $target) 'key-down'
            Send-Input $wid (@{ cmd = 'key'; vk = $codes[0]; down = $false } + $target) 'key-up' ((L '키를 보냈습니다: {0}' 'Key sent: {0}') -f $Keys)
        } else { Send-Input $wid @{ cmd = 'keys'; vks = $codes } 'keys' ((L '키를 보냈습니다: {0}' 'Key sent: {0}') -f $Keys) }
    }
    'windows' {
        # The VM's visible windows, front first: what click/type/key/screenshot --window name.
        $wid = Resolve-Id
        $list = Control $wid @{ cmd = 'windows' } 'windows'
        $rows = @($list.reply.windows | Where-Object { $_ } | ForEach-Object {
            [ordered]@{ hwnd = [uint64]$_.hwnd; pid = [uint32]$_.pid; title = [string]$_.title; class = [string]$_.class
                        left = [int]$_.left; top = [int]$_.top; width = [int]$_.right - [int]$_.left; height = [int]$_.bottom - [int]$_.top } })
        if ($Json) { ConvertTo-AsciiJson ([ordered]@{ ok = $true; vm = $wid; windows = $rows; truncated = [bool]$list.reply.truncated }) }
        elseif (-not $rows.Count) { Say (L '떠 있는 창이 없습니다.' 'No window is shown.') }
        else {
            $rows | ForEach-Object { [pscustomobject][ordered]@{ HWND = $_.hwnd; PID = $_.pid; (L '제목' 'TITLE') = (Get-SafeText $_.title 50); (L '종류' 'CLASS') = (Get-SafeText $_.class 30)
                                                               X = $_.left; Y = $_.top; W = $_.width; H = $_.height } } | Format-Table -AutoSize | Out-String -Width 200 | Write-Host
        }
    }
    'clipboard' {
        # The VM's own clipboard (never this PC's).
        $wid = Resolve-Id
        if ($ClipboardAction -eq 'set') {
            if (-not $PSBoundParameters.ContainsKey('Text') -or -not $Text) { throw (L 'clipboard <VM> set <글>' 'clipboard <VM> set <TEXT>') }
            Send-Input $wid @{ cmd = 'clipboard_set'; text = $Text } 'clipboard-set' ((L 'VM 클립보드에 넣었습니다: {0}자' "Put on the VM's clipboard: {0} character(s)") -f $Text.Length)
        } else {
            $result = Control $wid @{ cmd = 'clipboard_get' } 'clipboard-get' -AllowRefusal
            if (-not $result.acknowledged) { throw (L "VM 클립보드를 읽지 못했습니다($(Get-SafeText ([string]$result.reply.error) 80))." "Could not read the VM's clipboard ($(Get-SafeText ([string]$result.reply.error) 80)).") }
            if ($Json) { ConvertTo-AsciiJson ([ordered]@{ ok = $true; vm = $wid; has_text = [bool]$result.reply.has_text; text = $result.reply.text; truncated = [bool]$result.reply.truncated }) }
            elseif (-not $result.reply.has_text) { Say (L 'VM 클립보드에 글이 없습니다.' "The VM's clipboard holds no text.") }
            else { foreach ($one in ([string]$result.reply.text -split "`n")) { Get-CleanOutput $one.TrimEnd("`r") } }
        }
    }
    'demo' {
        $wid = Resolve-Id
        $label = 'demo' + (Get-Date -Format 'HHmmss')
        $dir = "C:\Users\Public\dbi-$label"
        $null = Wait-Agent $wid
        Say (L 'AI 쪽 조작 데모: 게스트에서 GuiProbe 앱을 띄웁니다.' 'AI control demo: starting the GuiProbe app in the VM.')
        $null = Control $wid @{ cmd = 'run'; exe = "C:\Windows\System32\cmd.exe /d /c `"mkdir $dir && C:\Windows\DBI\bin\GuiProbe.exe --instance $label --dir $dir --hz 10 --seconds 3600 --size 800x500`"" } 'run'
        $target = $null
        for ($i = 0; $i -lt 30 -and -not $target; $i++) {
            Start-Sleep -Seconds 1
            $w = Control $wid @{ cmd = 'windows' } 'windows'
            $m = @($w.reply.windows | Where-Object { $_.class -eq 'DbiGuiProbeWindow' -and $_.title -eq "GuiProbe [$label]" })
            if ($m.Count -eq 1) { $target = @{ hwnd = [uint64]$m[0].hwnd; pid = [uint32]$m[0].pid } }
        }
        if (-not $target) { throw (L '게스트 앱 창을 찾지 못했습니다.' 'Could not find the app window in the VM.') }
        Say (L "앱 창 hwnd=$($target.hwnd) pid=$($target.pid). 클릭·한글 입력·Enter를 보냅니다." "App window hwnd=$($target.hwnd) pid=$($target.pid). Sending a click, typed text and Enter.")
        $null = Control $wid (@{ cmd = 'click'; x = 400; y = 250 } + $target) 'click'
        $null = Control $wid (@{ cmd = 'type'; text = $Text } + $target) 'type'
        Start-Sleep -Milliseconds 600
        $typed = Control $wid (@{ cmd = 'capture' } + $target) 'capture-typed'
        $null = Control $wid (@{ cmd = 'key'; vk = 13; down = $true } + $target) 'enter-down'
        $null = Control $wid (@{ cmd = 'key'; vk = 13; down = $false } + $target) 'enter-up'
        Start-Sleep -Milliseconds 800
        $saved = Control $wid (@{ cmd = 'capture' } + $target) 'capture-saved'
        # Whole-screen capture needs the Default input desktop; at the logon screen it is refused.
        $screen = try { Control $wid @{ cmd = 'capture' } 'capture-screen' } catch { Say (L '전체 화면 캡처는 건너뜀(게스트 콘솔이 로그온 화면)' 'Whole-screen capture skipped (the VM console shows the logon screen)'); $null }
        foreach ($pair in @(@('typed', $typed), @('saved', $saved), @('screen', $screen))) {
            $c = $pair[1]
            if ($c.frame -and (Test-Path -LiteralPath $c.frame)) {
                $png = Join-Path $logDir ("demo-{0}-{1}.png" -f $label, $pair[0])
                Copy-Item -LiteralPath $c.frame -Destination $png
                Say (L "캡처($($pair[0])): $png" "Capture ($($pair[0])): $png")
            } else { Say (L "캡처 응답($($pair[0])): $($c | ConvertTo-Json -Compress -Depth 4)" "Capture answer ($($pair[0])): $($c | ConvertTo-Json -Compress -Depth 4)") }
        }
        # Captures are only saved; nothing is opened on the user's desktop.
        Say (L "캡처는 파일로만 저장했습니다: $logDir" "The captures are only saved as files: $logDir")
    }
    'status' {
        $wid = Resolve-Id
        $s = Get-State $wid
        # No answer from a broker (none runs after the last VM stopped): the record file the broker last wrote.
        if (-not $s) {
            $s = Get-WorkspaceRecord $wid
            if ($s) { Say (L '브로커가 답하지 않아 기록 파일의 마지막 상태를 보여 줍니다(그 뒤 PC 재시작 등으로 끝났을 수 있습니다).' 'No broker answered, so this is the last state in the record file (the VM may have ended since, for example with a restart).') }
        }
        if ($s) { $s | Select-Object id, label, state, container_id, viewer, trial, created_at, updated_at, image_id | Format-List } else { Say (L '조회 실패' 'Could not read the VM state.') }
    }
    'ps' {
        # docker ps: the running VMs (-All: every record of this root), newest first.
        $now = (Get-Date).ToUniversalTime()
        $rows = @(Get-AllWorkspaces | Where-Object { $All -or -not (Test-Ended ([string]$_.state)) } | Sort-Object { [string]$_.created_at } -Descending)
        # The kept VMs (their disks stay while they are stopped): listed by --json always, by the table with -All.
        $keptRows = @(Get-KeptVms)
        $keptTable = {
            $keptRows | ForEach-Object { [pscustomobject]([ordered]@{ (L '보관 VM' 'KEPT VM') = [string]$_.name; (L '상태' 'STATE') = (Get-KeptStateText $_)
                (L '만든 때' 'CREATED') = (Format-Age ([string]$_.created_at) $now); (L '켠 횟수' 'STARTS') = $_.starts }) } | Format-Table -AutoSize | Out-String -Width 200 | Write-Host
        }
        if ($Json) {
            ConvertTo-AsciiJson ([ordered]@{ ok = $true; from_record_files = [bool]$script:workspacesFromFiles; vms = @($rows | ForEach-Object {
                [ordered]@{ id = [string]$_.id; name = [string]$_.label; state = [string]$_.state; created_at = [string]$_.created_at; memory_mb = $_.memory_mb
                            network = $(if ($_.network) { [string]$_.network } else { 'none' }); desktop = [bool]$_.viewer_session
                            mounts = @($_.host_shares | Where-Object { $_ -and $_.state -eq 'Attached' }).Count
                            kept = $(if ($_.kept -and $_.kept.name) { [string]$_.kept.name } else { $null }) } })
                kept = @($keptRows | ForEach-Object {
                    [ordered]@{ name = [string]$_.name; state = $(if ($_.error) { 'unreadable' } else { [string]$_.state }); created_at = [string]$_.created_at
                                last_stopped_at = [string]$_.last_stopped_at; starts = $_.starts; vm = [string]$_.workspace_id } }) })
        }
        elseif ($Quiet) { $rows | ForEach-Object { [string]$_.id } }
        elseif (-not $rows.Count -and $All -and $keptRows.Count) { & $keptTable }
        elseif (-not $rows.Count) {
            Say $(if ($All) { (L '기록된 VM이 없습니다.' 'No VM is recorded.') } else { (L '켜진 VM이 없습니다(꺼진 것까지: ps -a).' 'No VM runs (stopped ones too: ps -a).') })
            if ($keptRows.Count) { Say ((L "보관 VM {0}개: {1} (다시 켜기: $frontEnd start <이름>)" "{0} kept VM(s): {1} (start one again: $frontEnd start <NAME>)") -f $keptRows.Count, ((@($keptRows) | ForEach-Object { [string]$_.name }) -join ', ')) }
        }
        else {
            $rows | ForEach-Object { ConvertTo-PsRow $_ $now } | Format-Table -AutoSize | Out-String -Width 200 | Write-Host
            # Read from the record files (no broker runs): a VM shown as running there ended with a restart or a crash.
            if ($script:workspacesFromFiles -and @($rows | Where-Object { -not (Test-Ended ([string]$_.state)) }).Count) {
                Say (L '이 PC에 Wintainer 브로커가 없어 기록 파일의 마지막 상태입니다. 켜진 것으로 보이는 VM은 PC 재시작이나 비정상 종료로 이미 끝났습니다. 남은 디스크는 wintainer cleanup 으로 보고 -Execute 로 지웁니다(자동 삭제를 켠 PC는 다음 run 이 지웁니다).' 'No Wintainer broker runs on this PC, so these are the last states in the record files. A VM shown as running there already ended with a restart or a crash. See what it left with wintainer cleanup and delete it with -Execute (where the automatic delete is on, the next run deletes it).')
            }
            if ($All -and $keptRows.Count) { & $keptTable }
        }
    }
    'mount' {
        # Folders/files into a VM that already runs (the same steps start takes for -Share / -ShareWritable).
        $wid = Resolve-Id
        if (-not @(Get-ShareRequests).Count -and -not @($App | Where-Object { $_ }).Count) { throw (L '붙일 경로가 없습니다: mount <VM> C:\자료[:ro|:rw] (-Share / -ShareWritable) 또는 --app notepad' 'Nothing to mount: mount <VM> C:\data[:ro|:rw] (-Share / -ShareWritable) or --app notepad') }
        $shares = Add-Shares $wid
        $apps = Add-Apps $wid
        if ($shares.Done -lt $shares.Asked -or $apps.Done -lt $apps.Asked) { exit 3 }
    }
    'inspect' {
        $wid = Resolve-Id
        $s = Get-State $wid
        # No answer from a broker: the record file the broker last wrote, marked as such in the JSON.
        if (-not $s) {
            $s = Get-WorkspaceRecord $wid
            if ($s) { $s | Add-Member -NotePropertyName last_known_record -NotePropertyValue $true -Force }
        }
        if (-not $s) { throw (L '조회 실패' 'Could not read the VM record.') }
        $s | ConvertTo-Json -Depth 8
    }
    'logs' {
        # What a VM leaves on this PC: its record's times and, in network mode proxy, the connection log.
        $wid = Resolve-Id
        $s = Get-State $wid
        $lastKnown = $false
        if (-not $s) { $s = Get-WorkspaceRecord $wid; $lastKnown = [bool]$s }
        if ($s) { Say ((L "{0} {1}: 상태 {2}, 만든 때 {3}, 마지막 변경 {4}{5}" "{0} {1}: state {2}, created {3}, last change {4}{5}") -f $wid.Substring(0, 12), [string]$s.label, $s.state, $s.created_at, $s.updated_at, $(if ($lastKnown) { (L ' (기록 파일의 마지막 상태)' ' (last state in the record file)') } else { '' })) }
        $audit = Join-Path $Root "workspaces\$wid\egress.jsonl"
        if (-not (Test-Path -LiteralPath $audit)) { Say (L '연결 기록이 없습니다(네트워크 없이 켠 VM이거나 아직 연결이 없음).' 'No connection log (the VM runs without a network, or made no connection yet).') }
        else {
            Get-Content -LiteralPath $audit -Tail $Tail -Encoding UTF8 | ForEach-Object {
                $l = try { $_ | ConvertFrom-Json } catch { $null }
                if ($l) { "{0}  {1,-8} {2}:{3}  {4}{5}" -f $l.at, $l.decision, $l.host, $l.port, $l.reason, $(if ($l.address) { "  $($l.address)" } else { '' }) } else { $_ }
            }
        }
    }
    'screenshot' {
        $wid = Resolve-Id
        # Right after run the logged-on desktop is still coming (about a minute): the input desktop is then the
        # logon screen and the agent refuses a whole-screen capture (input_desktop_not_default). Wait for it.
        # A VM without a logged-on desktop (run --no-desktop, --program, or a desktop that could not be made) has no
        # screen to capture (user PC 2026-11-16: 90 s of waiting, then an error): its windows are saved instead,
        # drawn together as the VM window shows them (Read-VmScreen, Save-WindowsView).
        $shotTarget = if ($Out) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out) } else { Join-Path $logDir ("screenshot-{0}-{1:yyyyMMdd-HHmmss}.png" -f $wid.Substring(0, 8), (Get-Date)) }
        if ($Window) {
            # One window (2026-12-03): the agent's own capture of it, whether or not the VM has a logged-on desktop.
            $c = Control $wid (@{ cmd = 'capture' } + (Get-WindowTarget $wid $Window)) 'capture-window'
            if (-not (Test-FrameFile $wid ([string]$c.frame))) { throw (L "그 창을 받지 못했습니다: $(Get-SafeText ($c.reply | ConvertTo-Json -Compress) 200)" "That window was not captured: $(Get-SafeText ($c.reply | ConvertTo-Json -Compress) 200)") }
            Copy-Item -LiteralPath $c.frame -Destination $shotTarget -Force
            Remove-Item -LiteralPath $c.frame -Force -ErrorAction SilentlyContinue
            if ($Json) { ConvertTo-AsciiJson ([ordered]@{ ok = $true; vm = $wid; path = $shotTarget; kind = 'window'; width = $c.reply.width; height = $c.reply.height }) }
            else {
                $sizeLabel = Get-CaptureSizeLabel $shotTarget
                Say (L "창 화면${sizeLabel}: $shotTarget" "Window${sizeLabel}: $shotTarget")
            }
            return
        }
        $screen = Read-VmScreen $wid
        $c = $screen.Capture
        $waiting = [bool]$screen.Waited
        if (-not $c) {
            $viewTarget = if ($Out) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out) } else { Join-Path $logDir ("screenshot-{0}-{1:yyyyMMdd-HHmmss}.png" -f $wid.Substring(0, 8), (Get-Date)) }
            $view = Save-WindowsView $wid $viewTarget
            if (-not $view) {
                throw ((L "이 VM에는 로그인된 바탕화면이 없고 떠 있는 창도 없어 저장할 화면이 없습니다. 프로그램을 띄운 뒤 다시 찍으세요(예: {0} exec -d {1} cmd.exe). 진짜 바탕화면이 필요하면 {0} desktop {1} 입니다." "This VM has no logged-on desktop and shows no window, so there is no screen to save. Start a program and try again (for example {0} exec -d {1} cmd.exe). For the logged-on desktop: {0} desktop {1}.") -f $frontEnd, $wid.Substring(0, 12))
            }
            if ($waiting) { Say (L '바탕화면이 90초 안에 준비되지 않았습니다.' 'The desktop was not ready within 90 s.') }
            $sizeLabel = if ($Json) { '' } else { Get-CaptureSizeLabel $viewTarget }
            Say ((L "화면{3}(로그인된 바탕화면이 없는 VM이라 떠 있는 창 {0}개를 모아 그렸습니다: {1}): {2}" "Screen{3} (this VM has no logged-on desktop, so its {0} window(s) are drawn together: {1}): {2}") -f $view.Count, ((@($view.Titles) | Select-Object -First 4) -join ', '), $viewTarget, $sizeLabel)
            if ($Json) { ConvertTo-AsciiJson ([ordered]@{ ok = $true; vm = $wid; path = $viewTarget; kind = 'windows_drawn_together'; windows = $view.Count }) }
            return
        }
        if (-not ($c.frame -and (Test-Path -LiteralPath $c.frame))) { throw (L "화면을 받지 못했습니다: $($c | ConvertTo-Json -Compress -Depth 4)" "No screen was captured: $($c | ConvertTo-Json -Compress -Depth 4)") }
        # A relative -o is relative to the PowerShell location (wintainer.ps1 runs in the person's own PowerShell, where
        # cd does not move .NET's current directory, so [IO.Path]::GetFullPath would land in the start folder).
        $target = if ($Out) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out) } else { Join-Path $logDir ("screenshot-{0}-{1:yyyyMMdd-HHmmss}.png" -f $wid.Substring(0, 8), (Get-Date)) }
        Copy-Item -LiteralPath $c.frame -Destination $target -Force
        # display_epoch: what a click on coordinates of this picture can name, so the VM refuses it once its screen changed.
        if ($Json) { ConvertTo-AsciiJson ([ordered]@{ ok = $true; vm = $wid; path = $target; kind = 'screen'; width = $c.reply.width; height = $c.reply.height; display_epoch = $c.reply.display_epoch }) }
        else {
            $sizeLabel = Get-CaptureSizeLabel $target
            Say (L "화면${sizeLabel}: $target" "Screen${sizeLabel}: $target")
        }
    }
    'stop' {
        # A kept VM named while none of its VMs runs: it is stopped already (every start of it left one more ended
        # record of that name, which would otherwise read as "more than one VM matches").
        $keptAsked = if ($Id) { Find-KeptVm $Id } else { $null }
        if ($keptAsked -and -not @(Find-Workspace $Id @(Get-AllWorkspaces) | Where-Object { -not (Test-Ended ([string]$_.state)) -and [string]$_.state -ne 'NeedsReconcile' }).Count) {
            Say (L "보관 VM '$($keptAsked.name)' 은(는) 이미 꺼져 있습니다(디스크 보관). 다시 켜기: $frontEnd start $($keptAsked.name)" "The kept VM '$($keptAsked.name)' is already stopped (its disk is kept). Start it again: $frontEnd start $($keptAsked.name)")
            if ($Json) { ConvertTo-AsciiJson ([ordered]@{ ok = $true; kept = [string]$keptAsked.name; stopped = $true }) }
            return
        }
        $wid = Resolve-Id
        $shortId = $wid.Substring(0, [Math]::Min(12, $wid.Length))
        # No broker on this PC (it ends with the last VM, or with a restart): none of this root's VMs runs, and dbictl
        # would only wait 10 s per call for a broker that is not there. The record file says how the VM ended.
        if (Test-NoBroker) {
            Clear-FileCopies ''
            $lastRecord = Get-WorkspaceRecord $wid
            # A kept VM a restart or a crash ended: its disk is kept, and the next start of it settles the record.
            if ($lastRecord -and -not (Test-Ended ([string]$lastRecord.state)) -and $lastRecord.kept -and $lastRecord.kept.name) {
                Say (L "보관 VM '$($lastRecord.kept.name)' 은(는) PC 재시작이나 비정상 종료로 이미 꺼졌습니다. 디스크는 남아 있습니다. 다시 켜기: $frontEnd start $($lastRecord.kept.name)" "The kept VM '$($lastRecord.kept.name)' already ended with a restart or a crash. Its disk is kept. Start it again: $frontEnd start $($lastRecord.kept.name)")
                if ($Json) { ConvertTo-AsciiJson ([ordered]@{ ok = $true; vm = $wid; kept = [string]$lastRecord.kept.name; stopped = $true }) }
                return
            }
            if ($lastRecord -and (Test-Ended ([string]$lastRecord.state))) {
                Say (L "VM $shortId 은(는) 이미 꺼져 있습니다(상태 $($lastRecord.state))." "VM $shortId is already stopped (state $($lastRecord.state)).")
                return
            }
            if (-not $lastRecord) { throw (L "VM $wid 의 기록이 이 작업 폴더에 없습니다(wintainer ps -a 로 확인하세요)." "This work folder has no record of VM $wid (see wintainer ps -a).") }
            throw (L "VM $shortId 은(는) 기록상 $($lastRecord.state) 이지만 이 PC에 Wintainer 브로커가 없습니다(PC 재시작이나 비정상 종료로 이미 끝난 VM). 남은 디스크는 wintainer cleanup 으로 보고 -Execute 로 지웁니다(자동 삭제를 켠 PC는 다음 run 이 지웁니다)." "VM $shortId is recorded as $($lastRecord.state), but no Wintainer broker runs on this PC (the VM already ended with a restart or a crash). See what it left with wintainer cleanup and delete it with -Execute (where the automatic delete is on, the next run deletes it).")
        }
        # A kept VM: Windows in the VM is shut down first, so that what it wrote is on the disk that stays. The broker
        # ends the workspace by itself once the VM is gone (cms_lifetime.hpp); the stop below then only confirms it,
        # and ends the VM the hard way when the shutdown did not come within the wait (the disk stays either way: a
        # VM ended without a guest shutdown started again in the lab, I-236).
        $keptRecord = Get-State $wid
        if ($keptRecord -and $keptRecord.kept -and [string]$keptRecord.state -eq 'Running') {
            Say (L "보관 VM '$($keptRecord.kept.name)': VM 안의 Windows를 먼저 종료합니다(최대 60초)." "Kept VM '$($keptRecord.kept.name)': shutting Windows down inside the VM first (up to 60 s).")
            $asked = try { Start-GuestProgram $wid 'C:\Windows\System32\shutdown.exe /s /f /t 0' 10 } catch { $null }
            if ($asked -and $asked.Outcome -in 'started', 'unknown') {
                $deadline = (Get-Date).AddSeconds(60)
                do { Start-Sleep -Seconds 3; $after = Get-State $wid } while ($after -and [string]$after.state -eq 'Running' -and (Get-Date) -lt $deadline)
                if ($after -and [string]$after.state -eq 'Running') { Say (L 'VM이 스스로 꺼지지 않아 바로 끕니다(디스크는 남습니다).' 'The VM did not shut down by itself, so it is ended now (the disk stays).') }
            } else { Say (L 'VM 안에서 종료를 시작하지 못해 바로 끕니다(디스크는 남습니다).' 'The shutdown could not be started inside the VM, so the VM is ended now (the disk stays).') }
        }
        $stopped = Stop-Workspace $wid
        Clear-FileCopies ''
        $script:updateYielded = $false
        if (-not $stopped) {
            Say (L "VM $shortId 의 끄기와 정리가 확인되지 않았습니다. wintainer ps -a 로 상태를 보세요." "The stop and cleanup of VM $shortId were not confirmed. See its state with wintainer ps -a.")
            exit 1
        }
        # The layer policy (2026-11-13): the stop of the last VM is a moment nothing runs, so the old layers an update
        # left go now. Skipped while a prepare or qualify holds the lock (that one does it). Never fails the stop.
        # Since 2026-11-15 also a Windows cumulative update this work folder's images keep from installing (I-180): its
        # staged package is one registry read, so a policy that covers it looks every time.
        $yieldCovered = Test-LayerPolicyCovers 'update_yield'
        $stagedUpdate = if (Test-LayerPolicy) { Get-StagedCumulativeUpdate } else { $null }
        if ((Test-LayerPolicy) -and (@(Get-ImageKeys).Count -gt 1 -or ($yieldCovered -and $stagedUpdate))) {
            try {
                $running = @(Get-Workspaces | Where-Object { $_ -and $_.state -notin 'Stopped', 'Failed', 'NeedsReconcile' })
                $lock = if (-not $running.Count) { Open-QualifyLock } else { $null }
                if ($lock) {
                    try {
                        $servicing = -not (Wait-ServicingIdle 15)
                        $plan = Get-Plan
                        $hold = Get-AutoCleanHold $plan $servicing
                        # Read whenever an update is staged, whatever the policy covers: the leftover cleanup too waits for a
                        # moment Windows is not at a blocked update (second review F9).
                        $block = if ($stagedUpdate) { try { Get-UpdateBlock } catch { $null } } else { $null }
                        if ($hold) { Say ((L '레이어 자동 정리는 다음으로 미룹니다: ' 'The automatic layer cleanup waits for a later run: ') + $hold) }
                        else {
                            # The layers an earlier update left first, then the yield (as prepare does); while an update is
                            # blocked both wait for a moment Windows is not at it.
                            $windowsIdle = -not ($block -and $block.State -eq 'blocked' -and (Get-UpdateActivityHold))
                            if ($windowsIdle -and @(Get-ImageKeys).Count -gt 1) { $line = Invoke-AutoClean $plan; if ($line) { Say $line } }
                            if ($yieldCovered -and $block -and $block.State -eq 'blocked') {
                                $block = try { Get-UpdateBlock } catch { $null }
                                if ($block) { $line = Invoke-UpdateYield $block; if ($line) { Say $line } }
                            }
                        }
                    } finally { $lock.Dispose() }
                }
            } catch { Say (L "레이어 자동 정리를 하지 못했습니다(VM은 꺼졌습니다): $($_.Exception.Message)" "The automatic layer cleanup did not run (the VM is stopped): $($_.Exception.Message)") }
        }
        if (-not $script:updateYielded) { Say (L '기본 레이어는 다음 start에서 재사용됩니다(Windows 빌드당 1개). 남은 흔적은 cleanup 으로 확인합니다.' 'The base layer is reused by the next run (one per Windows build). See what is left with wintainer images.') }
        $keptStopped = if ($keptRecord -and $keptRecord.kept) { [string]$keptRecord.kept.name } else { '' }
        if ($keptStopped) { Say (L "보관 VM '$keptStopped' 의 디스크는 남아 있습니다. 다시 켜기: $frontEnd start $keptStopped  /  지우기: $frontEnd rm $keptStopped" "The disk of the kept VM '$keptStopped' stays. Start it again: $frontEnd start $keptStopped  /  delete it: $frontEnd rm $keptStopped") }
        if ($Json) {
            $answer = [ordered]@{ ok = $true; vm = $wid; stopped = $true }
            if ($keptStopped) { $answer.kept = $keptStopped }
            ConvertTo-AsciiJson $answer
        }
    }
    'rm' {
        # rm <name>: a kept VM is deleted with its disk. It must be stopped (stop keeps the disk; rm is the one
        # command that deletes it), and it is named exactly. The front end sends anything else to stop, as before.
        $keptName = Get-KeptName $Id
        $kept = if ($keptName) { Find-KeptVm $keptName } else { $null }
        if ($script:keptUnknown) { throw (L '보관 VM 목록을 읽지 못했습니다. 잠시 뒤 다시 실행하세요.' 'The kept VMs could not be listed. Run this again in a moment.') }
        if (-not $kept) { throw (L "'$Id' 이름의 보관 VM이 없습니다($frontEnd ps -a 로 확인하세요)." "There is no kept VM named '$Id' (see $frontEnd ps -a).") }
        # The word must not also name a VM that runs (its own VM, or another one by the start of its id): that VM is
        # stopped first, by a command that says stop. Records read from files (no broker) run nowhere.
        $everyVm = @(Get-AllWorkspaces)
        $runs = @(Find-Workspace $Id $everyVm | Where-Object { -not (Test-Ended ([string]$_.state)) -and [string]$_.state -ne 'NeedsReconcile' })
        if ($runs.Count -and -not $script:workspacesFromFiles) {
            throw (L "'$keptName' 은(는) 켜져 있는 VM의 이름(또는 ID 앞부분)이기도 합니다. 먼저 끄세요($frontEnd stop $keptName). 끄기만 하면 보관 VM의 디스크는 남고, 그 뒤의 rm 이 디스크를 지웁니다." "'$keptName' also names a VM that runs (by its name or the start of its ID). Stop it first ($frontEnd stop $keptName). A stop keeps the kept VM's disk; the rm after it deletes the disk.")
        }
        $arguments = @('workspace', 'kept-remove', '--root', $Root, '--name', $keptName)
        if ($Trial) { $arguments += '--trial-unverified-build' }
        try {
            # What dbictl would do, first: nothing is deleted by this call.
            $dry = Invoke-Dbictl ($arguments + '--dry-run')
            if ($dry.Json -and [string]$dry.Json.error.code -eq 'kept_in_use') { throw (L "보관 VM '$keptName' 은(는) 켜져 있습니다. 먼저 끄세요($frontEnd stop $keptName)." "The kept VM '$keptName' runs. Stop it first ($frontEnd stop $keptName).") }
            if (-not $dry.Json -or -not $dry.Json.ok) { throw (L "보관 VM '$keptName' 을 확인하지 못했습니다: $($dry.Text.Trim())" "The kept VM '$keptName' could not be checked: $($dry.Text.Trim())") }
            $preview = $dry.Json.result
            if ([string]$preview.storage -notin 'never_created', 'already_gone' -and -not $preview.would_remove) { throw (Get-KeptRemoveAdvice $keptName $preview) }
            if ($preview.outcome.would_delete_storage -and -not $preview.outcome.delete_observed_on_this_build -and -not $Trial) {
                throw (Get-KeptRemoveAdvice $keptName ([pscustomobject]@{ outcome = [pscustomobject]@{ reason = 'storage_delete_unverified' } }))
            }
            Say (L "보관 VM '$keptName' 과 그 디스크를 지웁니다(안의 파일과 설치한 프로그램이 사라집니다)." "Deleting the kept VM '$keptName' and its disk (the files and programs in it are gone after this).")
            $done = Invoke-Dbictl ($arguments + '--confirm-delete-kept')
            if (-not $done.Json -or -not $done.Json.ok) { throw (L "보관 VM '$keptName' 을 지우지 못했습니다: $($done.Text.Trim())" "The kept VM '$keptName' could not be removed: $($done.Text.Trim())") }
            if (-not $done.Json.result.removed) { throw (Get-KeptRemoveAdvice $keptName $done.Json.result) }
            Say (L "보관 VM '$keptName' 을 지웠습니다." "The kept VM '$keptName' is removed.")
        } finally {
            # kept-remove starts a broker when none runs: ended again when nothing else runs (it refuses otherwise).
            $null = Invoke-Dbictl @('workspace', 'shutdown', '--root', $Root, '--confirm-stop')
        }
        if ($Json) { ConvertTo-AsciiJson ([ordered]@{ ok = $true; kept = $keptName; removed = $true }) }
    }
    'qualify' { Invoke-Qualify }
    'prepare' {
        Invoke-Prepare
        if ($script:prepareExit) { exit $script:prepareExit }
    }
    'cleanup' { Invoke-Cleanup }
    # Out of a waiting Windows cumulative update's way (I-180): cleanup -ForUpdate.
    'yield' { Invoke-Cleanup -Yield }
}
} catch {
    if (-not $Json) { throw }
    ConvertTo-AsciiJson ([ordered]@{ ok = $false; error = [string]$_.Exception.Message })
    exit 1
}
