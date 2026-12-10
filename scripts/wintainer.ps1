<#
.SYNOPSIS
  Wintainer 명령줄(도커처럼 쓰기, 2026-11-03 사용자 요청). 관리자 PowerShell(또는 같은 폴더의 wintainer.cmd)에서 실행한다.
.DESCRIPTION
  wintainer run [--name 이름] [-v 경로[:ro|:rw]]... [--app notepad] [--network proxy --allow 이름,...] [-m 4g] [-d] [--no-desktop] [--wait-desktop] [--resolution 1920x1080]
                         새 VM을 만들고 켠다. -v 는 이 PC의 폴더·파일을 VM 바탕화면에 붙인다(기본 :ro 읽기 전용,
                         :rw 는 VM에서 고칠 수 있다, 파일은 복사본). --app notepad 는 이 PC의 메모장을 복사해 VM 바탕화면에
                         '메모장'으로 붙인다(VM 이미지에는 메모장이 없다). -d 는 창을 열지 않는다.
                         --wait-desktop 은 진짜 바탕화면이 준비된 뒤에 끝난다(없으면 준비를 시작해 둔 채로 끝날 수 있고,
                         --json 답의 desktop 이 ready / preparing 등으로 그 상태를 알려 준다).
                         --program <프로그램> 은 바탕화면 대신 그 프로그램 창 하나를 띄운다(이 PC의 프로그램이면 그
                         폴더를 읽기 전용으로 붙여 VM에서 실행, cmd.exe 같은 VM 안 프로그램은 그대로)
  wintainer ps [-a] [-q]   켜진 VM 목록(-a 꺼진 것까지, -q ID만)
  wintainer stop <VM>...   끈다(rm 도 같다: VM은 한 번 쓰고 버린다)
  wintainer exec [-d] [--wait] [-w 폴더] [--timeout 초] <VM> <프로그램> [인자...]
                         VM 안에서 프로그램을 실행한다. 콘솔 프로그램이면 끝날 때까지 기다려 출력을 보여 주고 그 종료 코드로
                         끝난다(docker exec). 창 프로그램(메모장, 브라우저)은 시작만 한다(--wait: 끝까지 기다림).
                         -d 는 기다리지 않고 VM 바탕화면에 띄운다(콘솔 창이 보인다).
  wintainer cp <이 PC의 경로> <VM>:<VM 안 경로>   파일·폴더를 VM에 넣는다(거꾸로 쓰면 VM에서 꺼낸다)
  wintainer windows / click / move / scroll / drag / type / key / clipboard   VM 화면 조작(AI 도구가 쓰는 것과 같은 명령)
  --json                 결과를 JSON 한 줄로(ps, exec, cp, screenshot, windows, 조작 명령, run, stop). 안내 문구는 stderr 로 간다
  wintainer view <VM>      그 VM 창을 연다(attach, open 도 같다)
  wintainer mount <VM> <경로>[:ro|:rw]... [--app notepad]   켜진 VM에 폴더·파일(메모장)을 더 붙인다
  wintainer screenshot <VM> [-o 파일.png]   VM 화면을 PNG로 저장한다
  wintainer resolution <VM> 1920x1080   켜진 VM의 화면 크기를 바꾼다(run --resolution 도 같은 방식: VM 안 가상 모니터)
  wintainer logs <VM> [-n 50]   VM 기록과(네트워크를 켠 VM이면) 연결 기록
  wintainer inspect <VM>   VM 기록 전체(JSON)
  wintainer desktop <VM>   그 VM을 로그인된 바탕화면으로 만든다. 바탕화면은 이 PC에 하나라서, 다른 VM이 쓰고 있으면
                         그 VM을 끈 뒤에 한다(--take 넘겨받기는 아직 막혀 있다: 넘겨준 VM이 AI 세션을 잃는다)
  wintainer gui            모아 보기 창(hub 도 같다)
  wintainer images         이 PC의 레이어·폴더 보기(cleanup). PC 전체의 컨테이너 레이어 수와 주인도 보여 준다
  wintainer yield          Windows 누적 업데이트가 Wintainer 이미지 때문에 설치되지 못할 때(오류 0x8000ffff) 이 작업 폴더의 이미지를
                         치운다(보기만; 지우려면 yield -Execute). 업데이트·재부팅 뒤 다시 준비한다
  wintainer qualify        이 PC·Windows 빌드 검증
  wintainer prepare        Windows 업데이트 반영: 필요하면 미리 재검증하고, 자동 정리가 켜져 있으면 옛 레이어를 지운다
                         (모아 보기 창이 열 때·30분마다 스스로 한다)
  wintainer config autoclean on|off   옛 레이어 자동 정리(첫 run 뒤에 한 번 묻는다. 정하기 전에는 꺼짐). 켜면 켜진 VM이 없을 때
                         prepare·마지막 VM stop 이 지운다
  wintainer config trial on|off   시험 단계 빌드 동의. 설치로 이미 켜져 있다(끄면 명령마다 --trial)
  <VM> 은 이름, 또는 ID 앞부분(3자 이상)이다.
  예전 쓰는 법(.\wintainer.ps1 start -Trial -Name ...)도 그대로 된다.
.NOTES
  param 블록이 없다: 인자가 PowerShell에 묶이지 않고 그대로 $args로 와서 도커식 옵션(-v, --name, -d)을 여기서 읽는다.
  실제 일은 옆의 wintainer-core.ps1(개발 트리에서는 dbi-workspace.ps1)이 한다.
#>
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$core = Join-Path $here 'wintainer-core.ps1'
if (-not (Test-Path -LiteralPath $core)) { $core = Join-Path $here 'dbi-workspace.ps1' }

# The language of the messages (ko|en), the same rules as wintainer-core.ps1, Wintainer.exe and DbiView: WINTAINER_LANG
# (ko|en), then "language" in <root>.launcher\settings.json (ko|en; auto, anything else or nothing: next rule), then the
# Windows display language (Korean: ko, anything else: en). Values compare in any case with surrounding spaces trimmed.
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
# The overview's settings write it.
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
# WINTAINER_LANG (and WINTAINER_THEME when one is set) for what runs next (the core and its children); Restore-ChildSettings
# puts both back, because this script may run inside the person's own PowerShell. Returns the values from before.
function Set-ChildSettings {
    $before = @([Environment]::GetEnvironmentVariable('WINTAINER_LANG', 'Process'), [Environment]::GetEnvironmentVariable('WINTAINER_THEME', 'Process'))
    [Environment]::SetEnvironmentVariable('WINTAINER_LANG', $script:WintainerLang, 'Process')
    if ($script:WintainerTheme) { [Environment]::SetEnvironmentVariable('WINTAINER_THEME', $script:WintainerTheme, 'Process') }
    return , $before
}
function Restore-ChildSettings($before) {
    [Environment]::SetEnvironmentVariable('WINTAINER_LANG', $before[0], 'Process')
    [Environment]::SetEnvironmentVariable('WINTAINER_THEME', $before[1], 'Process')
}
# Writes "language" into the settings file and keeps every other field. A file that is not a JSON object is not
# overwritten: it may be someone's own, and a guess would lose it.
function Set-LanguageSetting([string]$path, [string]$language) {
    $settings = [ordered]@{}
    if (Test-Path -LiteralPath $path) {
        $text = [IO.File]::ReadAllText($path)
        $saved = $null
        try { $saved = $text | ConvertFrom-Json } catch { $saved = $null }
        if (-not ($text.Trim().StartsWith('{') -and $saved -is [Management.Automation.PSCustomObject])) {
            throw (L "설정 파일이 JSON 개체가 아니라 바꾸지 않았습니다: $path" "The settings file is not a JSON object, so it was not changed: $path")
        }
        foreach ($p in $saved.PSObject.Properties) { $settings[$p.Name] = $p.Value }
    }
    $settings['language'] = ([string]$language).Trim().ToLowerInvariant()
    New-Item -ItemType Directory -Force -Path (Split-Path $path -Parent) | Out-Null
    [IO.File]::WriteAllText($path, ($settings | ConvertTo-Json -Depth 20), (New-Object Text.UTF8Encoding($false)))
}

function Show-Usage {
    if ($script:WintainerLang -eq 'en') {
        return @'
Wintainer command line (Docker style)
  wintainer run [--name NAME] [-v PATH[:ro|:rw]]... [--app notepad] [--network proxy --allow NAME,...] [-m 4g] [-d] [--no-desktop] [--wait-desktop] [--resolution 1920x1080]
              [--program PROGRAM]         one program window instead of the desktop (a program of this PC: its folder is mounted read-only)
              [--wait-desktop]            end only when the logged-on desktop is ready (without it run may end while the
                                          desktop is still being prepared; the --json answer says which: desktop = ready, preparing, ...)
  wintainer ps [-a] [-q]                    list VMs (-a: stopped ones and kept VMs too)
  wintainer stop <VM>... / rm <VM>...       stop VMs
  wintainer run --keep --name NAME ...      a kept VM: its disk stays when it is stopped, so what you installed is there
                                          the next time. NAME is 1 to 32 of a-z, 0-9, '-' and '_'
  wintainer start NAME                      start a kept VM again (stop NAME turns it off and keeps the disk)
  wintainer rm NAME                         delete a stopped kept VM with its disk
  wintainer exec [-d] [--wait] [-w DIR] [--timeout SECONDS] [--encoding oem|utf8] <VM> <PROGRAM> [ARGS...]
                                          run a program in the VM. A console program is waited for: its output is shown and
                                          its exit code is this command's (docker exec). A window program (Notepad, a browser)
                                          is only started (--wait: wait for it too). -d: do not wait, show it on the VM desktop
  wintainer cp <PATH> <VM>:<PATH IN VM>     copy a file or folder into the VM;  cp <VM>:<PATH IN VM> <PATH> copies out
  wintainer windows [VM]                    list the VM's windows (HWND, PID, title, place)
  wintainer click [VM] <X> <Y> [--right] [--double] [--window HWND]      move [VM] <X> <Y>
  wintainer scroll [VM] <X> <Y> <NOTCHES> [--horizontal]                 drag [VM] <X1> <Y1> <X2> <Y2>
  wintainer type [--window HWND] <VM> <TEXT...>                          key [VM] <KEY> (enter, ctrl+s, alt+f4, win+r)
  wintainer clipboard [VM] get | set <TEXT...>                           the VM's own clipboard
  --json                                  the result as one line of JSON (ps, exec, cp, screenshot, windows, the input
                                          commands, run, stop); progress lines then go to stderr
  wintainer view <VM>                       open the VM window
  wintainer mount <VM> <PATH>[:ro|:rw]... [--app notepad]   add folders, files or Notepad to a running VM
  wintainer screenshot <VM> [-o FILE.png]   save the VM screen
  wintainer resolution <VM> 1920x1080       change a running VM's screen size (run --resolution WxH sets it at start)
  wintainer logs <VM> [-n 50] / inspect <VM>
  wintainer desktop <VM>                    make it the logged-on desktop (if another VM has it, stop that VM first)
  wintainer run --kd ...                    start the VM with the kernel debugger on (trial feature). kd must be attached before
                                          the VM boots: its window is opened for you (or the command is shown at once;
                                          --no-kd-window only shows it). A kd attached later only catches a crash
  wintainer gui                             overview window
  wintainer images / qualify                images also lists every container layer on this PC and whose it is
  wintainer yield [-Execute]                get out of a Windows cumulative update's way: delete this work folder's images
                                          (error 0x8000ffff: Windows Update gives up over more than one container layer);
                                          they are prepared again after the update and restart
  wintainer run --allow-extra-image ...     prepare an image although other work folders already hold two or more layers
  wintainer prepare                         apply a Windows update ahead: check this PC again when needed, delete old layers
                                          when autoclean is on (the overview does this when it opens and every 30 minutes)
  wintainer config autoclean on|off         delete old layers by themselves once no VM runs, and yield to a blocked
                                          Windows cumulative update (asked once after the first run; off until decided)
  wintainer config trial on|off             trial consent
  wintainer config language ko|en|auto      display language (auto: the Windows display language)
<VM>: a name, or the first 3 or more characters of an ID. Left out: the last VM started (not for exec, type and cp).
Trial consent is on with the install (turn it off: config trial off). The old form (start -Trial ...) still works.
Examples: wintainer run --name report -v C:\data -v C:\results:rw --app notepad
          wintainer exec report cmd.exe /c dir
          wintainer cp C:\data\in.csv report:C:\Users\Public\in.csv
          wintainer stop report
'@
    }
    @'
Wintainer 명령줄 (도커처럼)
  wintainer run [--name 이름] [-v 경로[:ro|:rw]]... [--app notepad] [--network proxy --allow 이름,...] [-m 4g] [-d] [--no-desktop] [--wait-desktop] [--resolution 1920x1080]
              [--program 프로그램]       바탕화면 대신 그 프로그램 창 하나(이 PC의 프로그램이면 그 폴더를 읽기 전용으로 붙임)
              [--wait-desktop]            진짜 바탕화면이 준비된 뒤에 끝남(없으면 준비를 시작해 둔 채로 끝날 수 있음.
                                          --json 답의 desktop 이 ready, preparing 등으로 알려 줌)
  wintainer ps [-a] [-q]                    VM 목록(-a: 꺼진 것과 보관 VM까지)
  wintainer stop <VM>... / rm <VM>...       끄기
  wintainer run --keep --name 이름 ...      보관 VM: 꺼도 디스크가 남아, 설치해 둔 것이 다음에도 그대로 있음.
                                          이름은 영문 소문자·숫자·'-'·'_' 1~32자
  wintainer start 이름                      보관 VM 다시 켜기(stop 이름 은 끄기만 하고 디스크는 남김)
  wintainer rm 이름                         꺼진 보관 VM을 디스크까지 지우기
  wintainer exec [-d] [--wait] [-w 폴더] [--timeout 초] [--encoding oem|utf8] <VM> <프로그램> [인자...]
                                          VM 안에서 실행. 콘솔 프로그램은 끝날 때까지 기다려 출력을 보여 주고 그 종료 코드로
                                          끝남(docker exec). 창 프로그램(메모장, 브라우저)은 시작만 함(--wait: 끝까지 기다림).
                                          -d: 기다리지 않고 VM 바탕화면에 띄움
  wintainer cp <경로> <VM>:<VM 안 경로>     파일·폴더를 VM에 넣기.  cp <VM>:<VM 안 경로> <경로> 는 꺼내기
  wintainer windows [VM]                    VM의 창 목록(HWND, PID, 제목, 위치)
  wintainer click [VM] <X> <Y> [--right] [--double] [--window HWND]      move [VM] <X> <Y>
  wintainer scroll [VM] <X> <Y> <칸수> [--horizontal]                    drag [VM] <X1> <Y1> <X2> <Y2>
  wintainer type [--window HWND] <VM> <글...>                            key [VM] <키> (enter, ctrl+s, alt+f4, win+r)
  wintainer clipboard [VM] get | set <글...>                             VM 자신의 클립보드
  --json                                  결과를 JSON 한 줄로(ps, exec, cp, screenshot, windows, 조작 명령, run, stop).
                                          안내 문구는 stderr 로 감
  wintainer view <VM>                       VM 창 열기
  wintainer mount <VM> <경로>[:ro|:rw]... [--app notepad]   켜진 VM에 폴더·파일(메모장) 붙이기
  wintainer screenshot <VM> [-o 파일.png]    화면 저장
  wintainer resolution <VM> 1920x1080       켜진 VM의 화면 크기 바꾸기(run --resolution WxH 는 켤 때 정함)
  wintainer logs <VM> [-n 50] / inspect <VM>
  wintainer desktop <VM>                    로그인된 바탕화면으로(다른 VM이 쓰고 있으면 그 VM을 먼저 끄기)
  wintainer run --kd ...                    그 VM만 커널 디버거를 켜고 켠다(시험 기능). kd는 VM이 부팅하기 전에 붙어야 한다:
                                          kd 창을 대신 열어 준다(없으면 명령을 바로 보여 줌; --no-kd-window 는 보여 주기만).
                                          나중에 붙인 kd는 크래시만 잡는다
  wintainer gui                             모아 보기 창
  wintainer images / qualify                images 는 이 PC 전체의 컨테이너 레이어와 주인도 보여 줌
  wintainer yield [-Execute]                Windows 누적 업데이트에 길 내주기: 이 작업 폴더의 이미지를 치움
                                          (오류 0x8000ffff: Windows 업데이트는 컨테이너 레이어가 둘 이상이면 설치를 포기함).
                                          업데이트·재부팅 뒤 다시 준비함
  wintainer run --allow-extra-image ...     다른 작업 폴더의 레이어가 이미 둘 이상이어도 이미지를 하나 더 준비
  wintainer prepare                         Windows 업데이트 반영을 미리: 필요하면 재검증, 자동 정리가 켜져 있으면 옛 레이어 삭제
                                          (모아 보기 창이 열 때·30분마다 스스로 한다)
  wintainer config autoclean on|off         켜진 VM이 없을 때 옛 레이어를 스스로 지우고, 막힌 Windows 누적 업데이트에
                                          스스로 길 내주기(첫 run 뒤에 한 번 물음. 정하기 전에는 꺼짐)
  wintainer config trial on|off             시험 단계 동의
  wintainer config language ko|en|auto      표시 언어(auto: Windows 표시 언어)
<VM>: 이름 또는 ID 앞부분(3자 이상). 빼면 마지막으로 켠 VM(exec, type, cp 제외).
시험 단계 빌드 동의는 설치로 켜져 있다(끄기: config trial off). 예전 쓰는 법(start -Trial ...)도 됩니다.
예) wintainer run --name 보고서 -v C:\자료 -v C:\결과:rw --app notepad
    wintainer exec 보고서 cmd.exe /c dir
    wintainer cp C:\자료\in.csv 보고서:C:\Users\Public\in.csv
    wintainer stop 보고서
'@
}

# A -v spec: PATH, PATH:ro or PATH:rw. A drive letter's colon is part of the path (C:\data:rw).
function Split-Volume([string]$spec) {
    $path = $spec; $writable = $false
    if ($spec -match '^(?<p>.+):(?<m>ro|rw)$') { $path = $Matches.p; $writable = $Matches.m -eq 'rw' }
    if ($path -match '^[A-Za-z]:\\.+:') { throw (L "VM 안 위치는 정할 수 없습니다(VM 바탕화면에 같은 이름으로 붙습니다): $spec" "A place inside the VM cannot be given (it appears on the VM desktop under its own name): $spec") }
    if (-not $path) { throw (L "경로가 비었습니다: $spec" "The path is empty: $spec") }
    return [pscustomobject]@{ Path = $path.Trim().Trim('"'); Writable = $writable }
}
# <VM>:<path> of cp. A one-letter prefix is a drive of this PC (C:\data), not a VM.
function Split-VmPath([string]$text) {
    if ($text -match '^(?<vm>[^:\\/]{2,}):(?<path>.+)$') { return [pscustomobject]@{ Vm = $Matches.vm; Path = $Matches.path } }
    return $null
}
# 4g, 4096m, 4096 -> MB.
function ConvertTo-MemoryMb([string]$text) {
    if ($text -match '^(?<n>\d+)\s*(?<u>[gGmM]?)[bB]?$') {
        $n = [int64]$Matches.n
        $mb = if ($Matches.u -in 'g', 'G') { $n * 1024 } else { $n }
        if ($mb -lt 1024 -or $mb -gt 131072) { throw (L "메모리는 1g~128g 사이로 주세요: $text" "Give the memory between 1g and 128g: $text") }
        return [int]$mb
    }
    throw (L "메모리 값을 읽지 못했습니다(예: 4g, 4096m): $text" "Could not read the memory value (for example 4g, 4096m): $text")
}
# One program and its arguments as one command line (arguments with spaces or quotes are quoted).
function Join-CommandLine([string[]]$parts) {
    return (@($parts | ForEach-Object { if ($_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ } }) -join ' ')
}
# Reads argv into what the core needs: { Command; Named; Targets; Trial; Error }.
function ConvertFrom-CliArgs([string[]]$argv) {
    $r = [pscustomobject]@{ Command = $null; Named = @{}; Targets = @(); Trial = $false; Forward = $false; Help = $false; Remove = $false }
    if (-not $argv.Count -or $argv[0] -in 'help', '-h', '--help', '/?') { $r.Help = $true; return $r }
    $verb = $argv[0].ToLowerInvariant()
    $rest = @($argv | Select-Object -Skip 1)
    # The PowerShell-style form of before (start -Trial -Name x ..., run -Exe ..., stop -Id ...): handed to the
    # core as it is. `run` is the old program-in-the-VM command only with its own parameters.
    # The old commands, handed over as they are when they carry a PowerShell-style parameter (-Trial, -Id, -Name).
    $legacy = 'start', 'stop', 'desktop', 'hub', 'viewer', 'status', 'cleanup', 'qualify', 'yield'
    $psStyle = @($rest | Where-Object { $_ -cmatch '^-[A-Z][A-Za-z]+$' })
    if ($verb -eq 'demo' -or ($verb -eq 'run' -and @($psStyle | Where-Object { $_ -in '-Exe', '-Id' }).Count) -or ($verb -in $legacy -and $psStyle.Count)) {
        $r.Command = $verb; $r.Forward = $true; return $r
    }
    $positional = @()
    $ro = @(); $rw = @()
    $rawLine = $false
    $i = 0
    while ($i -lt $rest.Count) {
        $a = [string]$rest[$i]
        # exec: after the VM, everything is the program and its arguments, flags included (docker exec). The same for
        # the text of type and of clipboard set: what follows is the text, whatever it looks like.
        if ($verb -in 'exec', 'type' -and $positional.Count -ge 1) { $positional += @($rest | Select-Object -Skip $i); break }
        if ($verb -eq 'clipboard' -and $positional.Count -ge 1 -and $positional[-1] -eq 'set') { $positional += @($rest | Select-Object -Skip $i); break }
        $value = $null; $inline = $false
        if ($a -match '^(--[a-z-]+)=(.*)$') { $a = $Matches[1]; $value = $Matches[2]; $inline = $true }
        # Dot-sourced, so it moves $i past the value it takes.
        $next = { if ($inline) { $value } else { if ($i + 1 -ge $rest.Count) { throw (L "$a 다음에 값이 있어야 합니다." "$a needs a value.") }; $i++; [string]$rest[$i] } }
        switch -CaseSensitive ($a) {
            { $_ -in '--trial', '-Trial', '-trial' } { $r.Trial = $true; break }
            { $_ -in '--name' } { $r.Named.Name = . $next; break }
            { $_ -in '-v', '--volume', '--mount' } { $v = Split-Volume (. $next); if ($v.Writable) { $rw += $v.Path } else { $ro += $v.Path }; break }
            { $_ -in '--network', '--net' } { $r.Named.Network = (. $next).ToLowerInvariant(); break }
            { $_ -in '--allow' } { $r.Named.Allow = @(@($r.Named.Allow) + @((. $next) -split '[,\s]+') | Where-Object { $_ }); break }
            { $_ -in '-m', '--memory' } { $r.Named.MemoryMb = ConvertTo-MemoryMb (. $next); break }
            { $_ -in '-d', '--detach', '--no-viewer' } { $r.Named.NoViewer = $true; break }
            { $_ -in '--no-desktop' } { $r.Named.NoDesktop = $true; break }
            # run: end only when the logged-on desktop is ready (2026-12-08).
            { $_ -in '--wait-desktop' } { $r.Named.WaitDesktop = $true; break }
            { $_ -in '--program' } { $r.Named.Program = . $next; break }
            { $_ -in '--kd', '--kernel-debug' } { $r.Named.KernelDebug = $true; break }
            { $_ -in '--no-kd-window' } { $r.Named.NoKdWindow = $true; break }
            { $_ -in '--allow-extra-image' } { $r.Named.AllowExtraImage = $true; break }
            # run --keep --name NAME (D-20261209-03): the VM's disk stays when it is stopped.
            { $_ -in '--keep' } { $r.Named.Keep = $true; break }
            { $_ -in '--take' } { $r.Named.TakeOver = $true; break }
            { $_ -in '--app' } {
                $app = (. $next).Trim().ToLowerInvariant()
                if ($app -notin 'notepad') { throw (L "--app 은 지금 notepad(메모장)만 됩니다: $app" "--app takes only notepad for now: $app") }
                $r.Named.App = @(@($r.Named.App) + @($app) | Where-Object { $_ } | Select-Object -Unique); break
            }
            { $_ -in '--resolution' } { $r.Named.Resolution = ([string](. $next)).ToLowerInvariant(); break }
            { $_ -in '-a', '--all' } { $r.Named.All = $true; break }
            { $_ -in '-q', '--quiet' } { $r.Named.Quiet = $true; break }
            { $_ -in '-o', '--output' } { $r.Named.Out = . $next; break }
            { $_ -in '-n', '--tail' } { $r.Named.Tail = [int](. $next); break }
            # 2026-12-03: one JSON object as the result (for a program that calls this), exec's options, the input commands'.
            { $_ -in '--json' } { $r.Named.Json = $true; break }
            { $_ -in '--wait' } { $r.Named.ExecMode = 'wait'; break }
            # exec --cmdline <VM> "<whole command line>": the one word after the VM is the command line as it is.
            { $_ -in '--cmdline' } { $rawLine = $true; break }
            { $_ -in '-w', '--workdir' } { $r.Named.WorkDir = . $next; break }
            { $_ -in '--timeout' } {
                $seconds = 0
                if (-not [int]::TryParse((. $next), [ref]$seconds) -or $seconds -lt 1 -or $seconds -gt 86400) { throw (L '--timeout 은 초(1~86400)입니다.' '--timeout is seconds (1 to 86400).') }
                $r.Named.TimeoutSeconds = $seconds; break
            }
            { $_ -in '--encoding' } { $r.Named.OutputEncoding = . $next; break }
            { $_ -in '--window' } { $r.Named.Window = . $next; break }
            { $_ -in '--right' } { $r.Named.RightButton = $true; break }
            { $_ -in '--double' } { $r.Named.DoubleClick = $true; break }
            { $_ -in '--horizontal' } { $r.Named.Horizontal = $true; break }
            default {
                # A negative number is a value (scroll's notches), not an option.
                if ($a.StartsWith('-') -and $a.Length -gt 1 -and $a -notmatch '^-\d+$') { throw (L "모르는 옵션입니다: $a (wintainer help)" "Unknown option: $a (wintainer help)") }
                $positional += $a
            }
        }
        $i++
    }
    if ($ro.Count) { $r.Named.Share = $ro }
    if ($rw.Count) { $r.Named.ShareWritable = $rw }
    if ($r.Named.AllowExtraImage -and $verb -notin 'run', 'create', 'start') { throw (L '--allow-extra-image 는 run 에만 씁니다.' '--allow-extra-image is for run only.') }
    if ($r.Named.WaitDesktop -and $verb -notin 'run', 'create', 'start') { throw (L '--wait-desktop 은 run 에만 씁니다.' '--wait-desktop is for run only.') }
    if ($r.Named.Keep -and $verb -notin 'run', 'create') { throw (L '--keep 은 run 에만 씁니다(wintainer run --keep --name 이름).' '--keep is for run only (wintainer run --keep --name NAME).') }
    if ($r.Named.Keep -and -not $r.Named.Name) { throw (L '--keep 에는 --name 이 필요합니다(wintainer run --keep --name 이름).' '--keep needs --name (wintainer run --keep --name NAME).') }
    if ($r.Named.TakeOver -and $verb -ne 'desktop') { throw (L '--take 는 desktop 에만 씁니다(wintainer desktop <VM> --take)' '--take is for desktop only (wintainer desktop <VM> --take)') }
    switch ($verb) {
        { $_ -in 'run', 'create', 'start' } {
            # start NAME (D-20261209-03): the kept VM of that name, again. Without a name, start is run as before.
            if ($verb -eq 'start' -and $positional.Count -eq 1) {
                if ($r.Named.Name) { throw (L 'start <이름> 에는 --name 을 함께 쓰지 않습니다.' 'start <NAME> takes no --name.') }
                $r.Named.Resume = [string]$positional[0]
                $positional = @()
            }
            if ($positional.Count) { throw (L "run 은 이미지 이름을 받지 않습니다(이 PC의 Windows가 이미지입니다): $($positional -join ' ')" "run takes no image name (this PC's Windows is the image): $($positional -join ' ')") }
            if ($r.Named.Network -and $r.Named.Network -notin 'none', 'proxy') { throw (L "--network 는 none 또는 proxy 입니다: $($r.Named.Network)" "--network is none or proxy: $($r.Named.Network)") }
            $r.Command = 'start'
        }
        { $_ -in 'ps', 'ls', 'list' } {
            if ($positional.Count) { throw (L "ps 는 VM을 받지 않습니다: $($positional -join ' ')" "ps takes no VM: $($positional -join ' ')") }
            $r.Command = 'ps'
        }
        # Without a VM: the last one started here (what the old commands did).
        # rm NAME deletes the kept VM of that name with its disk (the main part decides, word by word: a word that
        # names no kept VM is a VM to stop, as rm always was).
        { $_ -in 'stop', 'rm', 'kill' } { $r.Command = 'stop'; $r.Targets = $positional; if ($verb -eq 'rm') { $r.Remove = $true } }
        { $_ -in 'exec' } {
            if ($positional.Count -lt 2) { throw (L 'wintainer exec [-d] [--wait] [-w 폴더] [--timeout 초] <VM> <프로그램> [인자...]' 'wintainer exec [-d] [--wait] [-w DIR] [--timeout SECONDS] <VM> <PROGRAM> [ARGS...]') }
            if ($rawLine -and $positional.Count -ne 2) { throw (L '--cmdline 뒤에는 VM 과 명령줄 하나(따옴표로 묶은 한 덩어리)가 옵니다.' '--cmdline takes the VM and one word: the whole command line, quoted.') }
            $r.Command = 'exec'; $r.Targets = @($positional[0])
            $r.Named.Exe = if ($rawLine) { [string]$positional[1] } else { Join-CommandLine @($positional | Select-Object -Skip 1) }
            # -d here is docker exec's: start it on the VM's desktop and do not wait (what exec did before 2026-12-03).
            if ($r.Named.NoViewer) { $r.Named.Remove('NoViewer'); $r.Named.ExecMode = 'detach' }
        }
        # cp (2026-12-03): one side is <VM>:<path in the VM>, the other a path of this PC (docker cp).
        { $_ -in 'cp', 'copy' } {
            $usage = (L 'wintainer cp <이 PC의 경로> <VM>:<VM 안 경로>  또는  wintainer cp <VM>:<VM 안 경로> <이 PC의 경로>' 'wintainer cp <PATH ON THIS PC> <VM>:<PATH IN THE VM>  or  wintainer cp <VM>:<PATH IN THE VM> <PATH ON THIS PC>')
            if ($positional.Count -ne 2) { throw $usage }
            $from = Split-VmPath $positional[0]; $to = Split-VmPath $positional[1]
            if ([bool]$from -eq [bool]$to) { throw $usage }
            $r.Command = 'cp'
            if ($to) { $r.Named.Direction = 'to_vm'; $r.Named.HostPath = $positional[0]; $r.Named.GuestPath = $to.Path; $r.Targets = @($to.Vm) }
            else { $r.Named.Direction = 'from_vm'; $r.Named.HostPath = $positional[1]; $r.Named.GuestPath = $from.Path; $r.Targets = @($from.Vm) }
        }
        # The input commands (2026-12-03): the numbers are the last words, a VM before them is optional (the last VM).
        { $_ -in 'click', 'move', 'scroll', 'drag' } {
            $numbers = switch ($verb) { 'scroll' { 3 } 'drag' { 4 } default { 2 } }
            $usage = switch ($verb) {
                'click' { 'wintainer click [VM] <X> <Y> [--right] [--double] [--window HWND]' }
                'move' { 'wintainer move [VM] <X> <Y>' }
                'scroll' { (L 'wintainer scroll [VM] <X> <Y> <칸수> [--horizontal]' 'wintainer scroll [VM] <X> <Y> <NOTCHES> [--horizontal]') }
                default { 'wintainer drag [VM] <X1> <Y1> <X2> <Y2>' }
            }
            if ($positional.Count -lt $numbers -or $positional.Count -gt $numbers + 1) { throw $usage }
            $values = @()
            foreach ($word in @($positional | Select-Object -Last $numbers)) {
                $value = 0
                if (-not [int]::TryParse([string]$word, [ref]$value)) { throw $usage }
                $values += $value
            }
            $r.Command = $verb
            $r.Targets = @($positional | Select-Object -First ($positional.Count - $numbers))
            if ($verb -eq 'scroll') { $r.Named.Point = [int[]]@($values[0], $values[1]); $r.Named.Delta = $values[2] }
            else { $r.Named.Point = [int[]]$values }
        }
        { $_ -in 'type' } {
            if ($positional.Count -lt 2) { throw (L 'wintainer type [--window HWND] <VM> <글...>' 'wintainer type [--window HWND] <VM> <TEXT...>') }
            $r.Command = 'type'; $r.Targets = @($positional[0]); $r.Named.Text = (@($positional | Select-Object -Skip 1) -join ' ')
        }
        { $_ -in 'key', 'keys' } {
            if ($positional.Count -lt 1 -or $positional.Count -gt 2) { throw (L 'wintainer key [VM] <키> (예: enter, ctrl+s, alt+f4, win+r) [--window HWND]' 'wintainer key [VM] <KEY> (for example enter, ctrl+s, alt+f4, win+r) [--window HWND]') }
            $r.Command = 'key'; $r.Named.Keys = [string]$positional[-1]
            $r.Targets = @($positional | Select-Object -First ($positional.Count - 1))
        }
        { $_ -in 'windows', 'wins' } {
            if ($positional.Count -gt 1) { throw 'wintainer windows [VM]' }
            $r.Command = 'windows'; $r.Targets = $positional
        }
        { $_ -in 'clipboard', 'clip' } {
            # clipboard [VM] get | clipboard [VM] set <text...>
            $usage = (L 'wintainer clipboard [VM] get  /  wintainer clipboard [VM] set <글...>' 'wintainer clipboard [VM] get  /  wintainer clipboard [VM] set <TEXT...>')
            $at = [Array]::IndexOf([string[]]@($positional | ForEach-Object { [string]$_ }), 'set')
            if ($at -lt 0) { $at = [Array]::IndexOf([string[]]@($positional | ForEach-Object { [string]$_ }), 'get') }
            if ($at -lt 0 -or $at -gt 1) { throw $usage }
            $r.Command = 'clipboard'; $r.Targets = @($positional | Select-Object -First $at)
            $r.Named.ClipboardAction = [string]$positional[$at]
            $after = @($positional | Select-Object -Skip ($at + 1))
            if ($positional[$at] -eq 'set') { if (-not $after.Count) { throw $usage }; $r.Named.Text = ($after -join ' ') }
            elseif ($after.Count) { throw $usage }
        }
        { $_ -in 'view', 'viewer', 'attach', 'open', 'screenshot', 'shot', 'logs', 'inspect', 'desktop', 'status' } {
            if ($positional.Count -gt 1) { throw (L "wintainer $verb [VM] (VM은 하나)" "wintainer $verb [VM] (one VM)") }
            $r.Command = switch ($verb) { { $_ -in 'view', 'viewer', 'attach', 'open' } { 'viewer' } 'shot' { 'screenshot' } default { $verb } }
            $r.Targets = $positional
        }
        { $_ -in 'qualify' } { $r.Command = 'qualify' }
        # prepare (2026-11-13): what a Windows update needs, ahead of the next run (the overview runs it by itself).
        { $_ -in 'prepare' } {
            if ($positional.Count) { throw (L "prepare 는 VM을 받지 않습니다: $($positional -join ' ')" "prepare takes no VM: $($positional -join ' ')") }
            $r.Command = 'prepare'
        }
        # resolution [VM] WxH (D-20261110-02): the last word is the size; without a VM, the last VM started.
        { $_ -in 'resolution', 'res', 'resize' } {
            $words = @($positional)
            if (-not $words.Count -or $words.Count -gt 2 -or "$($words[-1])" -notmatch '^[0-9]{3,4}[xX][0-9]{3,4}$') {
                throw (L 'wintainer resolution [VM] <가로x세로> (예: wintainer resolution 보고서 1920x1080)' 'wintainer resolution [VM] <WIDTHxHEIGHT> (for example wintainer resolution report 1920x1080)')
            }
            $r.Command = 'resolution'
            $r.Named.Resolution = ([string]$words[-1]).ToLowerInvariant()
            $r.Targets = @($words | Select-Object -First ($words.Count - 1))
        }
        { $_ -in 'mount' } {
            # mount <VM> <path>..., or mount <path>... for the last VM (a first word that is a full path is a path).
            $specs = @($positional)
            $vm = @()
            if ($specs.Count -and $specs[0] -notmatch '^([A-Za-z]:\\|\\\\)') { $vm = @($specs[0]); $specs = @($specs | Select-Object -Skip 1) }
            foreach ($spec in $specs) { $v = Split-Volume $spec; if ($v.Writable) { $rw += $v.Path } else { $ro += $v.Path } }
            if ($ro.Count) { $r.Named.Share = $ro }
            if ($rw.Count) { $r.Named.ShareWritable = $rw }
            if (-not ($ro.Count + $rw.Count) -and -not @($r.Named.App | Where-Object { $_ }).Count) { throw (L 'wintainer mount [VM] <경로>[:ro|:rw]... [--app notepad]' 'wintainer mount [VM] <PATH>[:ro|:rw]... [--app notepad]') }
            $r.Command = 'mount'; $r.Targets = $vm
        }
        { $_ -in 'gui', 'hub' } { $r.Command = 'hub' }
        { $_ -in 'images', 'cleanup' } { $r.Command = 'cleanup' }
        # yield (2026-11-15, I-180): out of a waiting Windows cumulative update's way. Alone it only shows; -Execute
        # (the old form, handed to the core as it is) deletes after the same confirmation as cleanup.
        { $_ -in 'yield' } {
            if ($positional.Count) { throw (L "yield 는 VM을 받지 않습니다: $($positional -join ' ')" "yield takes no VM: $($positional -join ' ')") }
            $r.Command = 'yield'
        }
        { $_ -in 'config' } {
            $trialForm = $positional.Count -eq 2 -and $positional[0] -eq 'trial' -and $positional[1] -in 'on', 'off'
            $languageForm = $positional.Count -eq 2 -and $positional[0] -eq 'language' -and $positional[1] -in 'ko', 'en', 'auto'
            $autocleanForm = $positional.Count -eq 2 -and $positional[0] -eq 'autoclean' -and $positional[1] -in 'on', 'off'
            if (-not ($trialForm -or $languageForm -or $autocleanForm)) { throw 'wintainer config trial on|off / wintainer config language ko|en|auto / wintainer config autoclean on|off' }
            $r.Command = 'config'; $r.Targets = @($positional | ForEach-Object { ([string]$_).ToLowerInvariant() })
        }
        default { throw (L "모르는 명령입니다: $verb (wintainer help)" "Unknown command: $verb (wintainer help)") }
    }
    return $r
}

# The consent to trial builds lives beside this root's launcher folder (cli.json). Installing Wintainer - using this
# package - is the consent (D-20261105-05): no record means yes, and the first use that needs it records that.
# 'config trial off' withdraws it; WINTAINER_TRIAL=1/0 decides for one shell. dbictl still takes the consent per
# request (--trial-unverified-build); this front end sends it.
function Get-CliConfigPath {
    $rootFile = Join-Path $here 'wintainer.json'
    $root = if (Test-Path -LiteralPath $rootFile) { [string](Get-Content -LiteralPath $rootFile -Raw -Encoding UTF8 | ConvertFrom-Json).root }
            else { Join-Path (Split-Path $here -Parent) 'tmp\l0-product-b' }
    # The same expansion as the core: a release's wintainer.json may say %LOCALAPPDATA%\Wintainer\root.
    return ([IO.Path]::GetFullPath([Environment]::ExpandEnvironmentVariables($root)).TrimEnd('\') + '.launcher\cli.json')
}
# The display language setting, next to the consent (Wintainer.exe and DbiView read the same file).
function Get-SettingsPath { return (Join-Path (Split-Path (Get-CliConfigPath) -Parent) 'settings.json') }
function Test-TrialConsent {
    if ($env:WINTAINER_TRIAL -eq '1') { return $true }
    if ($env:WINTAINER_TRIAL -eq '0') { return $false }
    $p = Get-CliConfigPath
    if (-not (Test-Path -LiteralPath $p)) { return $true }
    # A record that cannot be read may be a withdrawn consent: no.
    try { return [bool](Get-Content -LiteralPath $p -Raw -Encoding UTF8 | ConvertFrom-Json).trial } catch { return $false }
}
# The first use under the install consent leaves its record and says so, once. A shell-only WINTAINER_TRIAL records
# nothing; a record that cannot be written changes nothing (the consent stays the install default).
function Save-InstallConsent {
    if ($env:WINTAINER_TRIAL -in '0', '1') { return }
    $p = Get-CliConfigPath
    if (Test-Path -LiteralPath $p) { return }
    try {
        New-Item -ItemType Directory -Force -Path (Split-Path $p -Parent) | Out-Null
        [IO.File]::WriteAllText($p, (@{ trial = $true; source = 'install'; at = (Get-Date).ToString('o') } | ConvertTo-Json), (New-Object Text.UTF8Encoding($false)))
        Write-Host (L '시험 단계 Windows 빌드에서도 실행합니다. Wintainer 설치를 그 동의로 봅니다(끄기: wintainer config trial off).' 'Wintainer also runs on trial Windows builds. Installing Wintainer counts as that consent (turn it off: wintainer config trial off).')
    } catch { }
}
# stop: the stop of the last VM may run the layer policy's delete, which needs the trial consent on a trial build.
$trialCommands = 'start', 'hub', 'qualify', 'cleanup', 'yield', 'prepare', 'stop', 'rm'
# Whether the old (PowerShell-style) form gets -Trial added by itself: the command takes it, the form did not say it,
# and it does not set the layer policy. Turning that policy on for trial builds takes an explicit -Trial (host-safety
# review F1, 2026-11-15 F5b): the install's run consent does not cover deleting layers by itself. (Since 2026-12-03
# the core also takes a person's typed 'yes' to its one-time question after a run, which names the trial and the
# build: Request-LayerPolicy. That is a consent of its own, not this command's.) Both names are
# looked for in every spelling PowerShell accepts - a prefix that names one parameter (-AutoC, -Tr), the colon form
# (-AutoClean:on) and the dashes it takes for a hyphen (en dash, em dash, horizontal bar: seen to bind on Windows
# PowerShell 5.1, 2026-11-15), second and third review.
function Test-ForwardAddsTrial([string]$command, [string[]]$arguments) {
    if ($command -notin $trialCommands) { return $false }
    foreach ($a in @($arguments)) {
        if ($a -notmatch '^[-\u2013\u2014\u2015]([A-Za-z]+)(:.*)?$') { continue }
        $name = $Matches[1]
        if (($name.Length -ge 2 -and 'Trial'.StartsWith($name, [StringComparison]::OrdinalIgnoreCase)) -or
            ($name.Length -ge 5 -and 'AutoClean'.StartsWith($name, [StringComparison]::OrdinalIgnoreCase))) { return $false }
    }
    return $true
}

# A message for this (elevated) console without control characters and without characters that reorder text: an error
# text can carry text that came from a VM.
function Get-CleanText([string]$text) {
    return ([string]$text) -replace '[\x00-\x08\x0b\x0c\x0e-\x1f\x7f-\x9f\u061c\u200e\u200f\u202a-\u202e\u2066-\u2069]', ''
}
# A result as one line of JSON in ASCII (every other character as \uXXXX), the core's way (--json).
function ConvertTo-AsciiJson($value) {
    $text = $value | ConvertTo-Json -Depth 8 -Compress
    return [regex]::Replace($text, '[^\x20-\x7e]', { param($m) '\u{0:x4}' -f [int][char]$m.Value })
}
# Runs the core in this process. Its output flows on unchanged (ps -q ids, inspect JSON); its exit code (exit N) or
# success is left in $script:coreExit, never in the output. The core (and what it starts) gets this language and
# theme through WINTAINER_LANG / WINTAINER_THEME for the call only.
# Whether a word names a kept VM of the work folder (D-20261209-03): its record file is there. Read only.
function Test-KeptVmName([string]$word, [string]$root = '') {
    $n = ([string]$word).Trim().ToLowerInvariant()
    if ($n -cnotmatch '^[a-z0-9][a-z0-9_-]{0,31}$') { return $false }
    if (-not $root) {
        # The work folder as Get-CliConfigPath finds it: <root>.launcher\cli.json.
        $launcherFolder = try { Split-Path (Get-CliConfigPath) -Parent } catch { '' }
        if (-not $launcherFolder -or -not $launcherFolder.EndsWith('.launcher')) { return $false }
        $root = $launcherFolder.Substring(0, $launcherFolder.Length - '.launcher'.Length)
    }
    return (Test-Path -LiteralPath (Join-Path $root "kept\vm-$n.json") -PathType Leaf)
}
function Invoke-Core([hashtable]$named) {
    $before = Set-ChildSettings
    try {
        $global:LASTEXITCODE = 0
        & $core @named
        $script:coreExit = if ($?) { 0 } elseif ($LASTEXITCODE) { $LASTEXITCODE } else { 1 }
    } finally { Restore-ChildSettings $before }
}

# Only when run as a script (tests dot-source the functions from the AST).
if ($MyInvocation.InvocationName -ne '.') {
    $settingsFile = try { Get-SettingsPath } catch { '' }
    $script:WintainerLang = Get-WintainerLanguage $settingsFile
    $script:WintainerTheme = Get-WintainerTheme $settingsFile
    try {
        $cli = ConvertFrom-CliArgs @($args | ForEach-Object { [string]$_ })
        if ($cli.Help) { Show-Usage; exit 0 }
        if ($cli.Forward) {
            # The old form gets the same consent: -Trial is added when it is given and the form did not say it.
            # @args itself is passed on (it keeps -Name etc. as parameter names; a copied array would not).
            # Not with -AutoClean, in any spelling (Test-ForwardAddsTrial).
            $addTrial = (Test-ForwardAddsTrial $cli.Command @($args | ForEach-Object { [string]$_ })) -and (Test-TrialConsent)
            if ($addTrial -and $cli.Command -ne 'stop') { Save-InstallConsent }
            $before = Set-ChildSettings
            try {
                $global:LASTEXITCODE = 0
                if ($addTrial) { & $core @args -Trial } else { & $core @args }
                $forwardExit = if ($?) { 0 } elseif ($LASTEXITCODE) { $LASTEXITCODE } else { 1 }
            } finally { Restore-ChildSettings $before }
            exit $forwardExit
        }
        if ($cli.Command -eq 'config' -and $cli.Targets[0] -eq 'language') {
            $choice = $cli.Targets[1]
            $settingsPath = Get-SettingsPath
            Set-LanguageSetting $settingsPath $choice
            # Said in the language chosen (auto: the one that now applies).
            $script:WintainerLang = if ($choice -in 'ko', 'en') { $choice } else { Get-WintainerLanguage $settingsPath }
            Write-Host $(switch ($choice) {
                'ko' { L '표시 언어를 한국어로 정했습니다(바꾸기: wintainer config language en|auto).' '' }
                'en' { L '' 'The display language is now English (change it: wintainer config language ko|auto).' }
                default { L '표시 언어가 Windows 표시 언어를 따릅니다(지금: 한국어). 바꾸기: wintainer config language ko|en' 'The display language follows the Windows display language (now: English). Change it: wintainer config language ko|en' }
            })
            $shellLang = ([string]$env:WINTAINER_LANG).Trim().ToLowerInvariant()
            if ($shellLang -in 'ko', 'en') { Write-Host (L "이 창의 WINTAINER_LANG=$shellLang 이 이 설정보다 먼저 적용됩니다." "WINTAINER_LANG=$shellLang in this window comes before this setting.") }
            exit 0
        }
        # The layer policy is the core's (layer-policy.json next to the disk policy): set there, and the old layers it
        # would delete are shown (cleanup without -Execute deletes nothing).
        if ($cli.Command -eq 'config' -and $cli.Targets[0] -eq 'autoclean') {
            $named = @{ Command = 'cleanup'; AutoClean = $cli.Targets[1] }
            # Deleting layers on a trial build (one where Wintainer has not observed it) is not covered by the install's
            # run consent: only an explicit --trial on this command turns it on for such builds (host-safety review F1).
            if ($cli.Trial) { $named.Trial = $true }
            Invoke-Core $named
            exit $script:coreExit
        }
        if ($cli.Command -eq 'config') {
            $p = Get-CliConfigPath
            New-Item -ItemType Directory -Force -Path (Split-Path $p -Parent) | Out-Null
            [IO.File]::WriteAllText($p, (@{ trial = ($cli.Targets[1] -eq 'on'); at = (Get-Date).ToString('o') } | ConvertTo-Json), (New-Object Text.UTF8Encoding($false)))
            Write-Host $(if ($cli.Targets[1] -eq 'on') { L '시험 단계 빌드 동의를 켰습니다. --trial 없이 run·gui 를 씁니다(끄기: wintainer config trial off).' 'Trial consent is on. run and gui work without --trial (turn it off: wintainer config trial off).' }
                         else { L '시험 단계 동의를 껐습니다. 시험 단계 빌드에서는 --trial 을 붙여야 합니다(다시 켜기: wintainer config trial on).' 'Trial consent is off. On a trial build, add --trial (turn it back on: wintainer config trial on).' })
            exit 0
        }
        $named = $cli.Named
        $named.Command = $cli.Command
        if ($cli.Command -in $trialCommands -and ($cli.Trial -or (Test-TrialConsent))) {
            $named.Trial = $true
            # stop only passes the consent on (for the layer policy); it is not a first use that records it.
            if (-not $cli.Trial -and $cli.Command -ne 'stop') { Save-InstallConsent }
        }
        if (-not $cli.Targets.Count) { Invoke-Core $named; exit $script:coreExit }
        # Several VMs (stop a b c): each one is tried, one that fails does not keep the others from being tried, and
        # the worst exit code is the result.
        $worst = 0
        foreach ($t in $cli.Targets) {
            $one = $named.Clone()
            $one.Id = $t
            # rm: a word that names a kept VM deletes that kept VM (it must be stopped; the core says so otherwise).
            # Any other word is a VM to stop, as rm always was.
            if ($cli.Remove -and (Test-KeptVmName $t)) { $one.Command = 'rm' }
            try { Invoke-Core $one }
            catch {
                if ($named.Json) { ConvertTo-AsciiJson ([ordered]@{ ok = $false; vm = $t; error = [string]$_.Exception.Message }) }
                else { Write-Host (Get-CleanText ((L '오류({0}): {1}' 'Error ({0}): {1}') -f $t, $_.Exception.Message)) -ForegroundColor Red }
                $script:coreExit = 1
            }
            # exec passes the program's own exit code on, and Windows codes above 0x7FFFFFFF arrive negative: any
            # code that is not 0 counts, the largest of several.
            if ($script:coreExit -ne 0 -and ($worst -eq 0 -or $script:coreExit -gt $worst)) { $worst = $script:coreExit }
        }
        exit $worst
    } catch {
        if (@($args | Where-Object { "$_" -ceq '--json' }).Count) { ConvertTo-AsciiJson ([ordered]@{ ok = $false; error = [string]$_.Exception.Message }) }
        else { Write-Host (Get-CleanText ((L '오류: {0}' 'Error: {0}') -f $_.Exception.Message)) -ForegroundColor Red }
        exit 1
    }
}
