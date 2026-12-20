# Offline check of the launcher's Start-GuestProgram (the program start behind `wintainer exec` / core `run -Exe`),
# extracted from its AST, with a mocked agent (Control) and clock: a quick start, a refused or failed one, a pending
# start whose outcome is read back from info.runs by run_id and agent pid, the agent's own wait failing (run_wait),
# a restarted agent, and no outcome by the deadline (not a success). No VM, no dbictl.
$ErrorActionPreference = 'Stop'
$path = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\scripts\dbi-workspace.ps1'))
$tokens = $null; $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$tokens, [ref]$errors)
foreach ($name in 'L', 'Start-GuestProgram', 'Release-DesktopHolder', 'Get-DesktopHolder') {
    $f = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true)
    if (-not $f) { throw "missing $name" }
    . ([scriptblock]::Create($f.Extent.Text))
}
$fail = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "ok   $what" } else { "FAIL $what"; $script:fail++ } }
$script:clock = [datetime]'2026-11-04T18:00:00'
function Get-Date { return $script:clock }
function Start-Sleep([int]$Seconds) { $script:clock = $script:clock.AddSeconds($Seconds) }
function Say([string]$m) { }
# Control answers from a list: the run reply first, then info replies (the last one repeats). Each entry is
# @{ ack = $true|$false; reply = <object> } or 'throw'.
$script:answers = @()
$script:asked = @()
function Control($wid, $action, $tag) {
    $script:asked += $action.cmd
    $a = $script:answers[[Math]::Min($script:asked.Count - 1, $script:answers.Count - 1)]
    if ($a -eq 'throw') { throw 'control failed' }
    return [pscustomobject]@{ acknowledged = $a.ack; reply = $a.reply }
}
function Answer($ack, $reply) { @{ ack = $ack; reply = $reply } }
function Info([int]$agentPid, $runs) { Answer $true ([pscustomobject]@{ pid = $agentPid; runs = @($runs) }) }
function Run([int]$id, [bool]$pending, $procId = $null, $err = $null) {
    $o = [ordered]@{ run_id = $id; pending = $pending }
    if ($procId) { $o.pid = $procId }
    if ($err) { $o.error = $err; $o.win32 = 2 }
    [pscustomobject]$o
}
function Reset($answers) { $script:answers = $answers; $script:asked = @(); $script:clock = [datetime]'2026-11-04T18:00:00' }

Reset @((Answer $true ([pscustomobject]@{ ok = $true; pid = 4321; started = $true; run_id = 1 })))
$r = Start-GuestProgram 'w' 'notepad.exe'
Check ($r.Outcome -eq 'started' -and $r.Pid -eq 4321 -and -not $r.Waited -and $script:asked.Count -eq 1) 'a quick start: its pid, no info read'

Reset @((Answer $false ([pscustomobject]@{ ok = $false; error = 'create_process'; win32 = 2; run_id = 1 })))
$r = Start-GuestProgram 'w' 'missing.exe'
Check ($r.Outcome -eq 'failed' -and $r.Error -eq 'create_process' -and $r.Win32 -eq 2) 'a failed start is failed with the code'

Reset @((Answer $false ([pscustomobject]@{ ok = $false; error = 'run_in_progress'; win32 = 170; run_id = 3; pending_ms = 4000 })))
$r = Start-GuestProgram 'w' 'notepad.exe'
Check ($r.Outcome -eq 'refused' -and $r.Reply.error -eq 'run_in_progress') 'a refused start (another one under way) is refused'

# Pending: info first shows it still starting, then another client's newer run on top, then ours finished.
$pending = Answer $true ([pscustomobject]@{ ok = $true; pending = $true; outcome_unknown = $true; run_id = 7; agent_pid = 900 })
Reset @($pending, (Info 900 @((Run 7 $true))), (Info 900 @((Run 8 $false 55), (Run 7 $false 1234))))
$r = Start-GuestProgram 'w' 'Z:\Code.exe'
Check ($r.Outcome -eq 'started' -and $r.Pid -eq 1234 -and $r.Waited) "a pending start is read back by its run_id, not the newest: $($r | ConvertTo-Json -Compress)"
Check (($script:asked | Where-Object { $_ -eq 'info' }).Count -eq 2) 'info is read until the start finished'

Reset @($pending, (Info 900 @((Run 7 $false $null 'create_process'))))
$r = Start-GuestProgram 'w' 'Z:\Code.exe'
Check ($r.Outcome -eq 'failed' -and $r.Error -eq 'create_process' -and $r.Win32 -eq 2) 'a pending start that then failed is failed'

# The agent's own bounded wait failed (run_wait): not acknowledged, but the start may still run: read back too.
$waitFailed = Answer $false ([pscustomobject]@{ ok = $false; error = 'run_wait'; win32 = 6; pending = $true; outcome_unknown = $true; run_id = 2; agent_pid = 900 })
Reset @($waitFailed, (Info 900 @((Run 2 $false 77))))
$r = Start-GuestProgram 'w' 'Z:\Code.exe'
Check ($r.Outcome -eq 'started' -and $r.Pid -eq 77) 'run_wait is not reported as a refusal; its outcome is read back'

# Another agent process answers info (the agent restarted): its run_id 7 is not ours.
Reset @($pending, (Info 901 @((Run 7 $false 5))))
$r = Start-GuestProgram 'w' 'Z:\Code.exe'
Check ($r.Outcome -eq 'unknown' -and $r.Reason -eq 'agent_restarted') 'a run_id from a restarted agent is not taken as ours'

# Still pending at the deadline (and info failing in between): unknown, after about the wait and no longer.
Reset @($pending, 'throw', (Info 900 @((Run 7 $true))))
$r = Start-GuestProgram 'w' 'Z:\Code.exe' -waitSeconds 10 -pollSeconds 2
$elapsed = ($script:clock - [datetime]'2026-11-04T18:00:00').TotalSeconds
Check ($r.Outcome -eq 'unknown' -and $r.Reason -match 'no_outcome' -and $elapsed -ge 10 -and $elapsed -le 12) "no outcome by the deadline is unknown (waited $elapsed s on the clock)"

# ---- Release-DesktopHolder (D-20261104-04): console_logoff asked until gone; the broker's release confirmed ----
$script:holderSession = $null
function Invoke-Dbictl([string[]]$a) { [pscustomobject]@{ Json = [pscustomobject]@{ ok = $true; result = [pscustomobject]@{ viewer_session = $script:holderSession } }; Text = '' } }
function Logoff($gone, $released = $false) { Answer $true ([pscustomobject]@{ ok = $true; gone = $gone }) | ForEach-Object { $_.released = $released; $_ } }
# Control returns the broker result: desktop_released sits next to reply.
function Control($wid, $action, $tag) {
    $script:asked += $action.cmd
    $a = $script:answers[[Math]::Min($script:asked.Count - 1, $script:answers.Count - 1)]
    if ($a -is [string]) { throw $a }
    return [pscustomobject]@{ acknowledged = $a.ack; reply = $a.reply; desktop_released = $a.released }
}
Reset @((Logoff $false), 'control console-logoff 실패: no matching guest connection', (Logoff $true $true))
$r = Release-DesktopHolder 'a'
Check ($r.Released -and $script:asked.Count -eq 3 -and ($script:asked | Select-Object -Unique) -eq 'console_logoff') "released after logging off and the agent's restart: $($r | ConvertTo-Json -Compress)"
Reset @((Logoff $true $false)); $script:holderSession = $null
$r = Release-DesktopHolder 'a'
Check ($r.Released) 'gone with the claim already cleared counts as released'
Reset @((Logoff $true $false)); $script:holderSession = [pscustomobject]@{ console = $true; kept = $true }
$r = Release-DesktopHolder 'a'
Check (-not $r.Released -and $r.Reason -match '자리') 'gone but the claim still held is not released'
Reset @('control console-logoff 실패: {"error":{"code":"viewer_busy"}}')
$r = Release-DesktopHolder 'a'
Check (-not $r.Released -and $script:asked.Count -eq 1 -and $r.Reason -match '창') 'a viewer window open on the holder stops at once'
Reset @('control console-logoff 실패: {"ok":false,"result":{"acknowledged":false,"reply":{"ok":false,"error":"console_logoff_refused","win32":5}}}')
$r = Release-DesktopHolder 'a'
Check (-not $r.Released -and $r.Reason -match 'console_logoff_refused' -and $r.Reason -match '5' -and $script:asked.Count -eq 1) "a guest refusal stops at once with its code: $($r.Reason)"
Reset @('control console-logoff 실패: {"ok":false,"error":{"code":"workspace_not_running","message":"x"}}')
$r = Release-DesktopHolder 'a'
Check (-not $r.Released -and $r.Reason -match 'workspace_not_running') "a broker refusal stops with its code: $($r.Reason)"
Reset @((Logoff $false)); $script:holderSession = $null
$r = Release-DesktopHolder 'a' -waitSeconds 9 -pollSeconds 3
Check (-not $r.Released -and $r.Reason -match '시간' -and $script:asked.Count -le 4) "still logging off at the deadline is not released: $($r.Reason)"

# ---- Get-DesktopHolder: live holders only (a NeedsReconcile record from before a restart holds nothing) ----
$script:list = @()
function Invoke-Dbictl([string[]]$a) { [pscustomobject]@{ Json = [pscustomobject]@{ ok = $true; result = [pscustomobject]@{ workspaces = $script:list } }; Text = '' } }
$claim = [pscustomobject]@{ console = $true; kept = $true }
$script:list = @([pscustomobject]@{ id = 'me'; state = 'Running'; viewer_session = $null },
                 [pscustomobject]@{ id = 'old'; state = 'NeedsReconcile'; viewer_session = $claim },
                 [pscustomobject]@{ id = 'gone'; state = 'Stopped'; viewer_session = $claim })
Check ($null -eq (Get-DesktopHolder 'me')) 'a NeedsReconcile or stopped record is not a holder'
$script:list += [pscustomobject]@{ id = 'live'; state = 'Running'; viewer_session = $claim }
Check ((Get-DesktopHolder 'me') -eq 'live') 'a running workspace with a claim is the holder'
Check ($null -eq (Get-DesktopHolder 'live')) 'the asking workspace is never its own holder'

# ---- 2026-11-17 (found while using it on the user PC): one name for one running VM, the agent's refusal in plain
# words, what a kernel debug VM leaves behind, and the picture of a VM without a logged-on desktop ----
foreach ($name in 'Clear-StaleActionFiles', 'Control', 'Get-Win32Text', 'Get-NameLabel', 'Assert-NameFree', 'Get-WorkspaceRecord', 'Get-StaleKernelDebug', 'Save-WindowsView', 'Find-KernelDebugger',
                  'Test-MicrosoftSigned', 'Get-SafeText', 'Get-PngSize', 'Get-CaptureSizeLabel', 'Test-FrameFile', 'Read-VmScreen') {
    $f = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true)
    if (-not $f) { throw "missing $name" }
    . ([scriptblock]::Create($f.Extent.Text))
}
$testArea = [IO.Path]::GetFullPath((Join-Path $(if ($env:DBI_TEST_OUTPUT) { $env:DBI_TEST_OUTPUT } else { Join-Path $PSScriptRoot '..\..\tmp\test-output' }) ('launcher-run-' + [guid]::NewGuid().ToString('N').Substring(0, 8))))
$Root = Join-Path $testArea 'root'
$logDir = "$Root.launcher"
New-Item -ItemType Directory -Force -Path (Join-Path $Root 'workspaces'), $logDir | Out-Null
$frontEnd = '.\wintainer.ps1'
try {
$script:rows = @([pscustomobject]@{ id = 'aaaaaaaa-1111-2222-3333-444444444444'; label = 'Bug1'; state = 'Running' },
                 [pscustomobject]@{ id = 'bbbbbbbb-1111-2222-3333-444444444444'; label = 'old'; state = 'Stopped' },
                 [pscustomobject]@{ id = 'cccccccc-1111-2222-3333-444444444444'; label = 'left'; state = 'NeedsReconcile' })
function Get-Workspaces { return , @($script:rows) }
$refusal = $(try { Assert-NameFree 'bug1'; '' } catch { $_.Exception.Message })
Check ($refusal -match 'bug1' -and $refusal -match 'aaaaaaaa-111') 'a running VM of that name (letter case aside) refuses a second one and names it'
Check ($(try { Assert-NameFree 'old'; 'free' } catch { 'refused' }) -eq 'free') 'a stopped VM leaves its name free'
Check ($(try { Assert-NameFree 'left'; 'free' } catch { 'refused' }) -eq 'free') 'so does a record a restart left (NeedsReconcile)'
Check ($(try { Assert-NameFree 'new'; 'free' } catch { 'refused' }) -eq 'free') 'an unused name is free'
function Get-Workspaces { return $null }
Check ($(try { Assert-NameFree 'bug1'; 'free' } catch { 'refused' }) -eq 'free') 'no broker: nothing runs, so every name is free'
Check ((Get-NameLabel "  a`tb`"c  ") -eq "a b'c" -and (Get-NameLabel ('x' * 80)).Length -eq 64) 'a label: control characters and double quotes out, 64 at most'

$script:dbictl = $null
function Invoke-Dbictl([string[]]$a) { return $script:dbictl }
$refused = [pscustomobject]@{ ok = $false; result = [pscustomobject]@{ acknowledged = $false; reply = [pscustomobject]@{ ok = $false; error = 'create_process'; win32 = 2 } } }
$script:dbictl = [pscustomobject]@{ Json = $refused; Text = 'raw reply' }
$r = Control 'w' @{ cmd = 'run'; exe = 'x' } 'run' -AllowRefusal
Check ($r.reply.error -eq 'create_process' -and -not $r.acknowledged) "the agent's refusal comes back with -AllowRefusal"
Check ($(try { $null = Control 'w' @{ cmd = 'run' } 'run'; 'returned' } catch { 'threw' }) -eq 'threw') 'and is an error without it'
$s = Start-GuestProgram 'w' 'nosuch.exe'
Check ($s.Outcome -eq 'failed' -and $s.Win32 -eq 2) 'a program the VM cannot start is a failed start with its Windows error, not a failed request'
$script:dbictl = [pscustomobject]@{ Json = [pscustomobject]@{ ok = $false; error = [pscustomobject]@{ code = 'broker_unavailable' } }; Text = 'x' }
Check ($(try { $null = Control 'w' @{ cmd = 'run' } 'run' -AllowRefusal; 'returned' } catch { 'threw' }) -eq 'threw') 'a request no agent answered is an error also with -AllowRefusal'
$script:dbictl = [pscustomobject]@{ Json = [pscustomobject]@{ ok = $true; result = [pscustomobject]@{ acknowledged = $true; reply = [pscustomobject]@{ pid = 7 } } }; Text = '' }
Check ((Control 'w' @{ cmd = 'run' } 'run' -AllowRefusal).reply.pid -eq 7) 'an accepted request is returned as before'
Check ((Get-Win32Text 2) -match '^2: .+' -and (Get-Win32Text $null) -eq '' -and (Get-Win32Text 'x') -eq 'x') 'a Windows error number comes with its text'

$kdId = '788947d1-ac7e-4df8-833f-f50e6a744831'; $plainId = '0477fc18-b363-4914-9b4f-b4da58324561'
[IO.File]::WriteAllText((Join-Path $Root "workspaces\$kdId.json"), (@{ kind = 'dbi.workspace'; id = $kdId; state = 'NeedsReconcile'; kernel_debug = @{ pipe = 'p' } } | ConvertTo-Json))
[IO.File]::WriteAllText((Join-Path $Root "workspaces\$plainId.json"), (@{ kind = 'dbi.workspace'; id = $plainId; state = 'NeedsReconcile' } | ConvertTo-Json))
$stale = @([pscustomobject]@{ id = $kdId }, [pscustomobject]@{ id = $plainId }, [pscustomobject]@{ id = 'ffffffff-0000-0000-0000-000000000000' })
Check ((@(Get-StaleKernelDebug $stale) -join ',') -eq $kdId) 'of the ended VMs only the one started with the kernel debugger is named'
Check (@(Get-StaleKernelDebug @()).Count -eq 0) 'no ended VM: none named'

# run --kd opens the kd window itself where it finds a kd.exe that Microsoft signed; WINTAINER_KD=off turns that off.
$savedKd = $env:WINTAINER_KD
try {
    $env:WINTAINER_KD = 'off'
    Check ((Find-KernelDebugger) -eq '') 'WINTAINER_KD=off: no kernel debugger is looked for'
    $fakeKd = Join-Path $testArea 'kd.exe'
    [IO.File]::WriteAllText($fakeKd, '')
    $env:WINTAINER_KD = $fakeKd
    Check ((Find-KernelDebugger) -ne $fakeKd) 'WINTAINER_KD cannot point the elevated launcher at a file to run'
    Check (-not (Test-MicrosoftSigned $fakeKd) -and -not (Test-MicrosoftSigned (Join-Path $testArea 'missing.exe')) -and (Test-MicrosoftSigned (Join-Path $env:windir 'System32\kernel32.dll'))) 'only a file with a valid Microsoft signature counts'
} finally { $env:WINTAINER_KD = $savedKd }

Add-Type -AssemblyName System.Drawing
function New-Png([string]$file, [int]$w, [int]$h, [System.Drawing.Color]$color) {
    $b = New-Object System.Drawing.Bitmap $w, $h
    $g = [System.Drawing.Graphics]::FromImage($b); $g.Clear($color); $g.Dispose()
    $b.Save($file, [System.Drawing.Imaging.ImageFormat]::Png); $b.Dispose()
}
# Frames are where dbictl puts them: <root>\workspaces\<id>\<guid>.png. Each capture makes a new file (the launcher
# removes the ones it used).
$vm = 'w'
$frames = Join-Path $Root "workspaces\$vm"
New-Item -ItemType Directory -Force -Path $frames | Out-Null
$script:captured = @()
function New-Frame([scriptblock]$make) { $f = Join-Path $frames ([guid]::NewGuid().ToString() + '.png'); & $make $f; $script:captured += $f; return $f }
$script:makers = @{
    11 = { param($f) New-Png $f 100 80 ([System.Drawing.Color]::Red) }
    22 = { param($f) New-Png $f 300 200 ([System.Drawing.Color]::Blue) }
    66 = { param($f) [IO.File]::WriteAllBytes($f, [Text.Encoding]::ASCII.GetBytes('this is not a picture, it only has the name')) }
    # A PNG whose header asks for 20000 x 20000: refused before it is decoded.
    77 = { param($f) [IO.File]::WriteAllBytes($f, [byte[]](0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 13, 0x49, 0x48, 0x44, 0x52, 0, 0, 0x4E, 0x20, 0, 0, 0x4E, 0x20, 8, 6, 0, 0, 0)) }
}
function Control($wid, $action, $tag) {
    switch ($action.cmd) {
        'windows' { return [pscustomobject]@{ reply = [pscustomobject]@{ windows = $script:windows } } }
        'info' { return [pscustomobject]@{ reply = [pscustomobject]@{ width = 640; height = 480 } } }
        'capture' {
            $script:asked += [int]$action.hwnd
            if ($script:makers.ContainsKey([int]$action.hwnd)) { return [pscustomobject]@{ frame = (New-Frame $script:makers[[int]$action.hwnd]) } }
            if ([int]$action.hwnd -eq 88) { return [pscustomobject]@{ frame = (Join-Path $testArea 'outside.png') } }
            throw 'capture failed'
        }
    }
}
function Win($hwnd, $title, $class, $l, $t, $r, $b) { [pscustomobject]@{ hwnd = $hwnd; pid = $hwnd; title = $title; class = $class; left = $l; top = $t; right = $r; bottom = $b } }
New-Png (Join-Path $testArea 'outside.png') 50 50 ([System.Drawing.Color]::Green)
$esc = [string][char]27
$script:windows = @((Win 11 ("Fr" + $esc + "[31mont" + [char]0x202E) 'A' 50 40 150 120), (Win 22 '' 'BackClass' 10 10 310 210), (Win 33 'Uncapturable' 'C' 0 0 200 200),
                    (Win 44 'Tiny' 'D' 0 0 8 8), (Win 55 'Minimized' 'E' -32000 -32000 -31840 -31972), (Win 66 'NotPng' 'F' 0 300 100 400),
                    (Win 77 'HugeHeader' 'G' 0 300 100 400), (Win 88 'OutsideFolder' 'H' 0 300 50 350), (Win 99 'BadNumbers' 'I' 'left' 0 100 100))
$script:asked = @()
$shot = Join-Path $testArea 'view.png'
$v = Save-WindowsView $vm $shot
Check ((Get-CaptureSizeLabel $shot) -eq ' (640x480)') 'show the saved canvas size even if a different size was requested'
$tiny = Join-Path $testArea 'tiny.png'
[IO.File]::WriteAllBytes($tiny, [byte[]](137, 80, 78, 71))
Check ((Get-CaptureSizeLabel $tiny) -eq '') 'a short header produces no misleading size'
[IO.File]::WriteAllBytes($tiny, (New-Object byte[] 24))
Check ((Get-CaptureSizeLabel $tiny) -eq '') 'a non-PNG file produces no size'
Remove-Item -LiteralPath $tiny
Check ((Get-CaptureSizeLabel $tiny) -eq '') 'an unavailable file does not fail the status message'
$img = [System.Drawing.Bitmap]::FromFile($shot)
try {
    Check ($v.Count -eq 2 -and ($v.Titles -join '|') -eq 'Fr[31mont|BackClass') 'the windows that could be captured are drawn and named, front first; a title loses its control characters, one without a title goes by its class'
    Check ($img.Width -eq 640 -and $img.Height -eq 480) "the picture has the VM's screen size"
    Check ($img.GetPixel(60, 50).ToArgb() -eq [System.Drawing.Color]::Red.ToArgb()) 'the window in front is drawn over the one behind it'
    Check ($img.GetPixel(20, 20).ToArgb() -eq [System.Drawing.Color]::Blue.ToArgb()) 'the window behind shows where the front one does not cover it'
    Check ($img.GetPixel(500, 400).ToArgb() -eq [System.Drawing.Color]::FromArgb(45, 45, 48).ToArgb()) 'the rest is the dark background'
    Check ($img.GetPixel(20, 320).ToArgb() -eq [System.Drawing.Color]::FromArgb(45, 45, 48).ToArgb()) 'a file that is no PNG, a PNG whose header is too large and a file outside the VM folder are not drawn'
} finally { $img.Dispose() }
Check (($script:asked -join ',') -notmatch '44|55|99') 'a tiny or minimized window, or one whose position is not a number, is not even captured'
Check (-not @($script:captured | Where-Object { Test-Path -LiteralPath $_ }).Count) 'the capture files of the call are removed again'
Check (Test-Path -LiteralPath (Join-Path $testArea 'outside.png')) 'a file outside the VM folder is left alone'
# Many windows and far positions: 12 at most, and never a canvas beyond 7680x4320.
$script:windows = @(1..15 | ForEach-Object { Win 11 "W$_" 'A' (20000 + $_) 9000 (20100 + $_) 9080 })
$script:asked = @()
$far = Join-Path $testArea 'far.png'
$v = Save-WindowsView $vm $far
Check ((Get-CaptureSizeLabel $far) -eq ' (7680x4320)') 'report the saved size for a large composite too'
$img = [System.Drawing.Bitmap]::FromFile($far)
try { Check ($script:asked.Count -eq 12 -and $v.Count -eq 12 -and $img.Width -eq 7680 -and $img.Height -eq 4320) '15 windows far outside: 12 are captured and the picture stops at 7680x4320' } finally { $img.Dispose() }
$script:windows = @((Win 44 'Tiny' 'D' 0 0 8 8), (Win 33 'Uncapturable' 'C' 0 0 200 200))
$none = Join-Path $testArea 'none.png'
Check ($null -eq (Save-WindowsView $vm $none) -and -not (Test-Path -LiteralPath $none)) 'no window that can be drawn: nothing is written'
Check ((Get-PngSize ([IO.File]::ReadAllBytes($far))).Width -eq 7680 -and $null -eq (Get-PngSize ([byte[]](1, 2, 3))) -and $null -eq (Get-PngSize $null)) 'the PNG header is read; anything else is no PNG'
Check ((Get-SafeText ('a' + [char]27 + ']52;c;x' + [char]7 + 'b' + [char]0x2066 + 'c')) -eq 'a]52;c;xbc' -and (Get-SafeText ('x' * 100) 10) -eq ('x' * 10 + '...')) 'text from a VM loses control and reordering characters and is cut'

# ---- the whole-screen capture and its wait (Read-VmScreen) ----
$script:slept = 0; $script:said = @()
function Start-Sleep([int]$Seconds) { $script:slept += $Seconds }
function Say([string]$m) { $script:said += $m }
$script:state = $null
function Get-State($wid) { return $script:state }
$script:captures = @()   # per attempt: an object, or the text of a refusal
$script:attempts = 0
function Control($wid, $action, $tag) {
    $a = $script:captures[[Math]::Min($script:attempts, $script:captures.Count - 1)]
    $script:attempts++
    if ($a -is [string]) { throw "control capture failed: $a" }
    return $a
}
function Screen($captures, $state) { $script:captures = $captures; $script:attempts = 0; $script:slept = 0; $script:said = @(); $script:state = $state; Read-VmScreen 'w' }
$frame = [pscustomobject]@{ frame = 'f.png' }
$r = Screen @($frame) $null
Check ($r.Capture.frame -eq 'f.png' -and -not $r.Waited -and $script:attempts -eq 1) 'a screen that is there is captured at once'
$r = Screen @('input_desktop_not_default') ([pscustomobject]@{ viewer_session = $null })
Check ($null -eq $r.Capture -and -not $r.Waited -and $script:attempts -eq 2 -and $script:slept -eq 3 -and -not $script:said.Count) 'no desktop is coming (no viewer_session): one more look 3 s later, then no screen - no 90 s wait'
$r = Screen @('input_desktop_not_default', 'input_desktop_not_default', $frame) ([pscustomobject]@{ viewer_session = [pscustomobject]@{ console = $true } })
Check ($r.Capture.frame -eq 'f.png' -and $r.Waited -and $script:attempts -eq 3 -and $script:said.Count -eq 1) 'a desktop on its way is waited for, said once'
$r = Screen @('input_desktop_not_default') ([pscustomobject]@{ viewer_session = [pscustomobject]@{ console = $true } })
Check ($null -eq $r.Capture -and $r.Waited -and $script:attempts -eq 30 -and $script:slept -eq 90) 'a desktop that does not come in 90 s: no screen (the windows are saved instead)'
Check ($(try { $null = Screen @('agent_unreachable') $null; 'returned' } catch { 'threw' }) -eq 'threw') 'another failure is an error, not "no desktop"'

# ---- which VM a name means, a kernel debug VM's leftovers, the kd window ----
foreach ($name in 'Test-Ended', 'Find-Workspace', 'Test-NoLimitValue', 'Get-KernelDebugLeftNote', 'Open-KernelDebugger', 'Close-KernelDebugger') {
    $f = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true)
    if (-not $f) { throw "missing $name" }
    . ([scriptblock]::Create($f.Extent.Text))
}
function Row($id, $state) { [pscustomobject]@{ id = $id; label = 'bugkd'; state = $state } }
$found = @(Find-Workspace 'bugkd' @((Row 'left-1' 'NeedsReconcile'), (Row 'run-1' 'Running'), (Row 'old-1' 'Stopped')))
Check ($found.Count -eq 1 -and $found[0].id -eq 'run-1') 'a name means the VM that runs, not a record a restart left under the same name'
$found = @(Find-Workspace 'bugkd' @((Row 'left-1' 'NeedsReconcile'), (Row 'old-1' 'Stopped')))
Check ($found.Count -eq 1 -and $found[0].id -eq 'left-1') 'with none running it means the record a restart left'
$found = @(Find-Workspace 'bugkd' @((Row 'old-1' 'Stopped'), (Row 'old-2' 'Failed')))
Check ($found.Count -eq 2) 'with only ended ones it means them all (the caller says so)'
$script:rows = @((Row 'aaaaaaaa-1111-2222-3333-444444444444' 'Preparing')); function Get-Workspaces { return , @($script:rows) }
Check ($(try { Assert-NameFree 'bugkd'; 'free' } catch { 'refused' }) -eq 'refused') 'a VM that is still being prepared holds its name too'
function Get-Workspaces { throw 'list unreadable' }
Check ($(try { Assert-NameFree 'bugkd'; 'free' } catch { [string]$_.Exception.Message }) -eq 'list unreadable') 'a VM list that cannot be read stops the run before anything is made'

Check ((Test-NoLimitValue ([uint32]::MaxValue)) -and (Test-NoLimitValue ([int]-1)) -and (Test-NoLimitValue '4294967295') -and -not (Test-NoLimitValue 0) -and
       -not (Test-NoLimitValue 0x7FFFFFFF) -and -not (Test-NoLimitValue $null) -and -not (Test-NoLimitValue 'abc')) '"no limit" is 0xFFFFFFFF in any number type; anything else is not, and never an error'
$kd = '788947d1-ac7e-4df8-833f-f50e6a744831'
$withDisk = @([pscustomobject]@{ id = $kd; outcome = [pscustomobject]@{ would_settle = $true; would_delete_storage = '55865757' } })
$noDisk = @([pscustomobject]@{ id = $kd; outcome = [pscustomobject]@{ would_settle = $true } })
Check ((Get-KernelDebugLeftNote @() $withDisk $false $true 'mb') -eq '' -and (Get-KernelDebugLeftNote @($kd) $withDisk $false $false 'mb') -eq '') 'no kernel debug VM among them, or the host values are fine: nothing is said'
$n = Get-KernelDebugLeftNote @($kd) $withDisk $false $true 'mb'
Check ($n -match '788947d1' -and $n -match 'mb cleanup -Execute' -and $n -match 'BridgeServerConnectTimeout') 'left with its disk: the cleanup is named as what turns the debug configuration off'
$n = Get-KernelDebugLeftNote @($kd) $noDisk $false $true 'mb'
Check ($n -match '788947d1' -and $n -notmatch 'cleanup -Execute' -and $n -match 'run --kd') 'left without a disk: a cleanup would not restore the values, and that is said with what does'
$n = Get-KernelDebugLeftNote @($kd) $withDisk $true $false 'mb'
Check ($n -match '788947d1' -and $n -notmatch 'run --kd') 'cleaned up and the values are back: said as done'
Check ((Get-KernelDebugLeftNote @($kd) $withDisk $true $true 'mb') -match 'run --kd') 'cleaned up but the values still read no limit: said, with what restores them'

$script:started = @()
function Start-Process { param($FilePath, $ArgumentList, [switch]$PassThru) $script:started += "$FilePath $ArgumentList"; return [pscustomobject]@{ Id = 1; HasExited = $false } }
function Find-KernelDebugger { return $script:kdExe }
function Test-CanAsk { return $script:canAsk }
$script:kdExe = 'C:\kits\kd.exe'; $script:canAsk = $true; $NoKdWindow = $false
Check ($null -ne (Open-KernelDebugger '-k x') -and $script:started[-1] -eq 'C:\kits\kd.exe -k x') 'a person at the console and a kd.exe: its window is opened with the arguments'
$script:started = @(); $script:canAsk = $false
Check ($null -eq (Open-KernelDebugger '-k x') -and -not $script:started.Count) 'nobody at the console (the overview, a script): nothing is started'
$script:canAsk = $true; $NoKdWindow = $true
Check ($null -eq (Open-KernelDebugger '-k x') -and -not $script:started.Count) '-NoKdWindow: nothing is started'
$NoKdWindow = $false; $script:kdExe = ''
Check ($null -eq (Open-KernelDebugger '-k x') -and -not $script:started.Count) 'no kd.exe that Microsoft signed: nothing is started'
$script:killed = 0; $script:said = @()
$script:kdWindow = [pscustomobject]@{ HasExited = $false } | Add-Member -MemberType ScriptMethod -Name Kill -Value { $script:killed++ } -PassThru
Close-KernelDebugger
Check ($script:killed -eq 1 -and $null -eq $script:kdWindow -and $script:said.Count -eq 1) 'the kd window of a VM that did not start is closed again, and that is said'
Close-KernelDebugger
Check ($script:killed -eq 1) 'no window: nothing to close'

# ---- 2026-12-05 (found in the lab): the question file of the two waits is there while they ask and gone afterwards,
# whether the agent answered or not. Before, one 'action-info-HHmmss.json' stayed behind for every VM start. ----
foreach ($name in 'Wait-Agent', 'Start-Resolution') {
    $f = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true)
    if (-not $f) { throw "missing $name" }
    . ([scriptblock]::Create($f.Extent.Text))
}
function Start-Sleep([int]$Seconds) { $script:clock = $script:clock.AddSeconds($Seconds) }
function Use-WintainerLanguage([scriptblock]$body) { & $body }
function Get-InfoFiles { return @(Get-ChildItem -LiteralPath $logDir -Filter 'action-info-*.json' -File -Force) }
$script:seen = @()
function Invoke-Dbictl([string[]]$a) {
    $file = $a[[Array]::IndexOf($a, '--action') + 1]
    $script:seen += [pscustomobject]@{ Name = (Split-Path $file -Leaf); Text = [IO.File]::ReadAllText($file) }
    return $script:dbictl
}
$answered = [pscustomobject]@{ Json = [pscustomobject]@{ ok = $true; result = [pscustomobject]@{ reply = [pscustomobject]@{ ok = $true; pid = 7 } } }; Text = '' }
$silent = [pscustomobject]@{ Json = $null; Text = 'no broker' }
$script:clock = [datetime]'2026-12-05T08:00:00'; $script:dbictl = $answered
$reply = Wait-Agent 'w'
Check ($reply.pid -eq 7 -and $script:seen.Count -eq 1 -and $script:seen[0].Name -match "^action-info-$PID-\d{6}\.json$" -and $script:seen[0].Text -eq '{"cmd":"info"}' -and
       -not (Get-InfoFiles).Count) "the agent answered: the question file was named after this process and is gone: $($script:seen[0].Name)"
$script:seen = @(); $script:dbictl = $silent
$threw = try { $null = Wait-Agent 'w' 9; '' } catch { $_.Exception.Message }
Check ($threw -match '9' -and $script:seen.Count -eq 3 -and -not (Get-InfoFiles).Count) "no answer in time: an error after $($script:seen.Count) questions, and the question file is gone"
$script:seen = @(); $script:dbictl = $answered; $script:duringWait = $null
function Wait-Resolution($wid, $size, $process, $report, $baseline, $file, $Seconds) { $script:duringWait = (Test-Path -LiteralPath $file); return "waited $size pid $($baseline.pid)" }
Check ((Start-Resolution 'w' '1280x720') -eq 'waited 1280x720 pid 7' -and $script:duringWait -eq $true -and $script:seen.Count -eq 1 -and -not (Get-InfoFiles).Count) 'a resolution change: the question file lasts through the wait and is gone afterwards'
function Wait-Resolution($wid, $size, $process, $report, $baseline, $file, $Seconds) { throw 'ended from inside' }
$threw = try { $null = Start-Resolution 'w' '1280x720'; '' } catch { $_.Exception.Message }
Check ($threw -eq 'ended from inside' -and -not (Get-InfoFiles).Count) 'a resolution change that ends with an error leaves no question file either'
} finally { Remove-Item -LiteralPath $testArea -Recurse -Force -ErrorAction SilentlyContinue }

"failures: $fail"
exit $fail
