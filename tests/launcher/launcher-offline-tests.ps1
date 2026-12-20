# Offline check of the launcher's Test-DesktopHold, Get-QualifiedDesktop, Stop-Workspace -AcceptEnded and Get-PlanAdvice,
# extracted from its AST, with a mocked agent (Control), state (Get-State), dbictl and clock. No VM, no dbictl.
$ErrorActionPreference = 'Stop'
$path = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\scripts\dbi-workspace.ps1'))
$tokens = $null; $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$tokens, [ref]$errors)
foreach ($name in 'L', 'Test-DesktopHold', 'Get-DesktopHoldSeconds', 'Test-PartUnverified', 'Test-DesktopMissing', 'Get-QualifiedDesktop', 'Get-DesktopRefusalHint', 'Stop-Workspace', 'Test-ScopeFits', 'Get-QualifyNeed', 'Get-FileSha256', 'Test-DesktopTestable', 'Get-LayerOutlook', 'Test-ImageLayerGone', 'Get-SandboxPresence', 'Assert-SandboxClear', 'Assert-NoUserSandbox', 'Test-ServicingActive', 'Get-PlanAdvice', 'Test-HostFile', 'Get-ProgramRequest', 'Test-ShareCovers', 'Get-GuestProgramPath', 'Get-ProgramCommand', 'Clear-FileCopies', 'Get-WorkspaceRecord', 'Get-MemoryRequestProblem') {
    $f = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true)
    if (-not $f) { throw "missing $name" }
    . ([scriptblock]::Create($f.Extent.Text))
}
# Files go under the build's test-output folder (ctest sets DBI_TEST_OUTPUT) or the product tmp folder, never %TEMP%.
# Full path: the program-request checks compare paths, and a '..\..' left in it failed six of them when this file was
# run by hand instead of through ctest (2026-11-07).
$testArea = [IO.Path]::GetFullPath((Join-Path $(if ($env:DBI_TEST_OUTPUT) { $env:DBI_TEST_OUTPUT } else { Join-Path $PSScriptRoot '..\..\tmp\test-output' }) ('launcher-' + [guid]::NewGuid().ToString('N').Substring(0, 8))))
New-Item -ItemType Directory -Force -Path $testArea | Out-Null
try {
$script:clock = [datetime]'2026-11-02T23:00:00'
function Get-Date { return $script:clock }
function Start-Sleep([int]$Seconds) { $script:clock = $script:clock.AddSeconds($Seconds) }
$script:messages = @()
function Say([string]$m) { $script:messages += $m }
$script:replies = @()
$script:calls = 0
function Control($wid, $action, $tag) {
    $r = $script:replies[[Math]::Min($script:calls, $script:replies.Count - 1)]
    $script:calls++
    if ($r -eq 'throw') { throw 'control failed' }
    return [pscustomobject]@{ reply = $r }
}
function Reply([int]$procId, [uint64]$up, $file = $false, $reg = $false) {
    [pscustomobject]@{ pid = $procId; uptime_ms = $up; viewer_preparation = [pscustomobject]@{ monitor_task = [pscustomobject]@{ file = $file; registry = $reg } } }
}
function Steady([int]$count, [uint64]$from = 31000) { @(for ($k = 0; $k -lt $count; $k++) { Reply 100 ($from + 30000 * $k) }) }
$fail = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "ok   $what" } else { "FAIL $what"; $script:fail++ } }
function Run($first, $replies) { $script:replies = $replies; $script:calls = 0; return Test-DesktopHold 'w' $first }

# --- Test-DesktopHold (210 s, a sample every 30 s) ---
$first = Reply 100 1000
$script:WintainerLang = 'ko'
$r = Run $first (Steady 8)
Check ($r.ok -and $r.samples -eq 7 -and $r.seconds -eq 210 -and $null -eq $r.reason) "steady guest passes after 7 samples ($($r.samples))"
Check ($script:messages.Count -eq 7 -and $script:messages[0] -match '검증용 VM.*00:30 / 03:30' -and
       $script:messages[-1] -match '03:30 / 03:30') 'the short check reports time for the temporary VM in Korean'
$script:messages = @()
$r = Run $first @((Reply 100 31000), (Reply 200 5000))
Check (-not $r.ok -and $r.reason -eq 'guest_restarted') 'a new agent pid is a restart'
Check ($script:messages.Count -eq 1 -and $script:messages[0] -match '00:30 / 03:30') 'a failed sample reports no progress'
$r = Run $first @((Reply 100 31000), (Reply 100 2000))
Check (-not $r.ok -and $r.reason -eq 'guest_restarted') 'falling uptime is a restart'
$r = Run $first @((Reply 100 31000), (Reply 100 61000 $false $true))
Check (-not $r.ok -and $r.reason -eq 'oobe_monitor_task_registered') 'a registered monitor task fails the hold'
$r = Run $first @((Reply 100 31000), 'throw')
Check (-not $r.ok -and $r.reason -eq 'agent_unreachable') 'an unreachable agent fails the hold'
$r = Run $null (@(Reply 100 1000) + (Steady 8))
Check ($r.ok -and $r.pid -eq 100) 'without a first reply the hold reads its own baseline'
$r = Run ([pscustomobject]@{ ok = $false }) (@(Reply 100 1000) + (Steady 8))
Check ($r.ok -and $r.pid -eq 100) 'a first reply without a pid is replaced by a fresh baseline'
$r = Run $first @((Reply 100 31000 ([pscustomobject]@{ error = 5 }) $false))
Check (-not $r.ok -and $r.reason -eq 'oobe_monitor_task_unknown') 'an unreadable task file is not a pass'
$r = Run $first @([pscustomobject]@{ pid = 100; uptime_ms = 31000; viewer_preparation = [pscustomobject]@{} })
Check (-not $r.ok -and $r.reason -eq 'oobe_monitor_task_unknown') 'an agent that does not report the task is not a pass'
# The VM's refusal of an unverified Windows part, in the shapes a desktop result carries it (D-20261129-01).
Check (Test-PartUnverified ([pscustomobject]@{ ok = $false; logon = [pscustomobject]@{ ok = $false; error = 'viewer_part_unverified'; win32 = 1306 } })) "the VM's own logon refused the part"
Check (Test-PartUnverified ([pscustomobject]@{ ok = $false; logon = [pscustomobject]@{ error = 'console_logon_part_unverified' } })) 'the desktop it was to report had gone'
Check (Test-PartUnverified ([pscustomobject]@{ ok = $false; error = [pscustomobject]@{ code = 'viewer_credential_failed'; message = 'guest_error="viewer_part_unverified" win32=1306' } })) 'the viewer way carries it in the message'
Check (Test-PartUnverified ([pscustomobject]@{ ok = $false; error = 'viewer_part_unverified' })) 'a plain string error'
Check (-not (Test-PartUnverified ([pscustomobject]@{ ok = $false; logon = [pscustomobject]@{ error = 'viewer_initialization_failed'; win32 = 1306 } })) -and
       -not (Test-PartUnverified ([pscustomobject]@{ ok = $true; console_attached = $true; logon = [pscustomobject]@{ logged_on = $true } })) -and
       -not (Test-PartUnverified $null) -and -not (Test-PartUnverified ([pscustomobject]@{ skipped = 'user_sandbox_running' }))) 'another refusal, a desktop that came, no result and a skipped one are not it'
# The long hold (D-20261129-01): everything but an explicit "analyzed" from the VM.
Check ((Get-DesktopHoldSeconds ([pscustomobject]@{ monitor_analyzed = 1 })) -eq 210) 'a part the VM calls analyzed is held 210 s'
Check ((Get-DesktopHoldSeconds ([pscustomobject]@{ monitor_analyzed = 0 })) -eq 720) 'a part without an analyzed row is held 720 s'
Check ((Get-DesktopHoldSeconds ([pscustomobject]@{ monitor_analyzed = $null })) -eq 720 -and (Get-DesktopHoldSeconds ([pscustomobject]@{})) -eq 720 -and
       (Get-DesktopHoldSeconds $null) -eq 720) 'a VM that does not say (no value, no key, no answer) is held 720 s'
Check ((Get-DesktopHoldSeconds ([pscustomobject]@{ monitor_analyzed = [pscustomobject]@{ read_error = 5 } })) -eq 720 -and
       (Get-DesktopHoldSeconds ([pscustomobject]@{ monitor_analyzed = 2 })) -eq 720) 'an unreadable or unexpected value is held 720 s'
$script:replies = (Steady 25); $script:calls = 0
$script:messages = @()
$script:WintainerLang = 'en'
$r = Test-DesktopHold 'w' $first 720
Check ($r.ok -and $r.samples -eq 24 -and $r.seconds -eq 720 -and $null -eq $r.reason) "the long hold passes after 24 samples ($($r.samples))"
Check ($script:messages.Count -eq 24 -and $script:messages[0] -match 'temporary VM.*00:30 / 12:00' -and
       $script:messages[-1] -match '12:00 / 12:00') 'the long check reports the 12 minute interval in English'
$script:WintainerLang = $null
$script:replies = (Steady 12) + @(Reply 200 5000); $script:calls = 0
$r = Test-DesktopHold 'w' $first 720
Check (-not $r.ok -and $r.reason -eq 'guest_restarted' -and $r.samples -eq 13) "a restart after 6 minutes fails the long hold ($($r.samples))"
$script:replies = (Steady 20) + @(Reply 100 631000 $false $true); $script:calls = 0
$r = Test-DesktopHold 'w' $first 720
Check (-not $r.ok -and $r.reason -eq 'oobe_monitor_task_registered' -and $r.samples -eq 21) "a task registered after 10 minutes fails the long hold ($($r.samples))"

# --- Test-DesktopMissing ---
Check (Test-DesktopMissing $null) 'no result of a waited logon: the desktop is missing'
Check (-not (Test-DesktopMissing ([pscustomobject]@{ console_attached = $true }))) 'the console desktop came: not missing'
Check (-not (Test-DesktopMissing ([pscustomobject]@{ console_attached = $true; already_logged_on = $true }))) 'a VM that already had the desktop: not missing'
Check (Test-DesktopMissing ([pscustomobject]@{ console_attached = $true; hidden_logon_incomplete = $true })) 'a logon that did not end well: missing'
Check (Test-DesktopMissing ([pscustomobject]@{ console_attached = $false; logon = [pscustomobject]@{ error = 'console_logon_part_unverified' } })) 'a logon the VM refused for the part: missing'
Check (Test-DesktopMissing ([pscustomobject]@{ already_logged_on = $true })) 'logged on but not on the console: missing'
Check (-not (Test-DesktopMissing ([pscustomobject]@{ skipped = 'held_by_other_workspace' }))) 'not tried because another VM holds the desktop: not counted'
Check (-not (Test-DesktopMissing ([pscustomobject]@{ skipped = 'sandbox_running' }))) 'not tried because the user''s Sandbox runs: not counted'
# --- Get-QualifiedDesktop ---
$localQualifications = Join-Path $testArea ('qd-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $localQualifications | Out-Null
function Get-OsId { 'windows-test' }
$file = Join-Path $localQualifications 'windows-test.json'
function Write-Record($desktop) { [IO.File]::WriteAllText($file, (@{ steps = @{ desktop = $desktop } } | ConvertTo-Json -Depth 6)) }
$q = Get-QualifiedDesktop
Check (-not $q.Local -and $null -eq $q.Ok) 'no local record: not local, desktop tried as before'
Write-Record @{ ok = $true; hold = @{ ok = $true } }
Check ((Get-QualifiedDesktop).Ok -eq $true) 'desktop and hold passed: open it'
Write-Record @{ ok = $true }
$q = Get-QualifiedDesktop
Check ($q.Local -and $null -eq $q.Ok) 'an older record without the hold: not verified'
Write-Record @{ ok = $false; error = 'guest_stopped' }
$q = Get-QualifiedDesktop
Check ($q.Ok -eq $false -and $q.Reason -eq 'guest_stopped') 'a failed desktop: app-window view, with the reason'
Check ($q.Hint -eq '') 'a failure that says nothing about Windows parts carries no hint'
# The VM's own check refused the logon (1306): a Windows part changed, and only a newer Wintainer helps (user PC, I-189).
$refused = @{ error = 'viewer_initialization_failed'; win32 = 1306 }
Write-Record @{ ok = $false; error = 'hidden_logon_incomplete'; logon = $refused; viewer_preparation = @{ monitor_step = 'dll_hash' } }
$q = Get-QualifiedDesktop
Check ($q.Ok -eq $false -and $q.Hint -match 'UserOOBE' -and $q.Hint -match '1306') 'a logon the VM refused over a changed UserOOBE.dll says so and what helps'
Write-Record @{ ok = $false; error = 'hidden_logon_incomplete'; logon = $refused; viewer_preparation = @{ monitor_step = 'build_pin' } }
$q = Get-QualifiedDesktop
Check ($q.Hint -match '1306' -and $q.Hint -notmatch 'UserOOBE') 'one refused over the build family says that instead'
Write-Record @{ ok = $false; error = 'hidden_logon_incomplete'; logon = $refused; viewer_preparation = @{ monitor_step = 'publish_pin' } }
Check ((Get-QualifiedDesktop).Hint -eq '') 'a refusal at publish_pin (a known DLL) is not called a changed Windows part'
Write-Record @{ ok = $false; error = 'hidden_logon_incomplete'; logon = $refused }
Check ((Get-QualifiedDesktop).Hint -eq '') 'a record that does not name the step carries no hint'
Write-Record @{ ok = $false; error = 'hidden_logon_incomplete'; logon = @{ error = 'viewer_initialization_failed'; win32 = 5 }; viewer_preparation = @{ monitor_step = 'dll_hash' } }
Check ((Get-QualifiedDesktop).Hint -eq '') 'another Windows error carries no such hint'
Write-Record @{ ok = $true; hold = @{ ok = $true }; logon = $refused; viewer_preparation = @{ monitor_step = 'dll_hash' } }
Check ((Get-QualifiedDesktop).Hint -eq '') 'a desktop that passed carries no hint'
# A desktop whose hold passed with another UserOOBE.dll than the one of now counts as not checked (I-189: the VM's own
# check knows two DLLs of one build family, so it no longer stops that change).
$dllNow = try { [string](Get-FileSha256 (Join-Path $env:windir 'System32\oobe\UserOOBE.dll')) } catch { '' }
if ($dllNow) {
    # -Guest: the DLL hash the VM of that check reported (upper case, as the agent writes it); -Analyzed: its answer
    # (1, 0, or '' for a record from before that answer existed); -Hold: the seconds the desktop was held.
    function Write-Platform([string]$hash, [string]$Guest = $hash.ToUpper(), [string]$Analyzed = '1', [int]$Hold = 210) {
        $vp = @{ monitor_step = 'task_absent_user_oobe_off' }
        if ($Guest) { $vp.monitor_dll = $Guest }
        if ($Analyzed -ne '') { $vp.monitor_analyzed = [int]$Analyzed }
        [IO.File]::WriteAllText($file, (@{ result = 'passed'; platform = @{ files = @{ 'oobe\UserOOBE.dll' = @{ sha256 = $hash } } }
            steps = @{ desktop = @{ ok = $true; hold = @{ ok = $true; seconds = $Hold }; viewer_preparation = $vp } } } | ConvertTo-Json -Depth 6)) }
    Write-Platform $dllNow
    Check ((Get-QualifiedDesktop).Ok -eq $true) 'the hold passed with the UserOOBE.dll of now: open it'
    Check ((Get-QualifiedDesktop).DllMatched -eq $true) 'and the record names that DLL, as the VM saw it: a start may give the VM its word for an unverified part'
    Write-Platform $dllNow -Analyzed ''
    Check ((Get-QualifiedDesktop).DllMatched -eq $true) 'a record from before the VM said "analyzed" (it refused every other DLL then) gives the word too'
    Write-Platform $dllNow -Analyzed '0' -Hold 720
    Check ((Get-QualifiedDesktop).DllMatched -eq $true) 'a part the VM had no row for, held the long time: the word is given'
    Write-Platform $dllNow -Analyzed '0' -Hold 210
    $q = Get-QualifiedDesktop
    Check ($q.Ok -eq $true -and $q.DllMatched -eq $false) 'a part the VM had no row for, held only the short time: no word'
    Write-Platform $dllNow -Guest ('1' * 64)
    $q = Get-QualifiedDesktop
    Check ($q.Ok -eq $true -and $q.DllMatched -eq $false) 'the VM of that check saw another DLL than this PC''s file: no word'
    Write-Platform $dllNow -Guest ''
    $q = Get-QualifiedDesktop
    Check ($q.Ok -eq $true -and $q.DllMatched -eq $false) 'a record that does not say which DLL the VM saw: no word'
    Write-Platform 'unreadable'
    $q = Get-QualifiedDesktop
    Check ($q.Ok -eq $true -and $q.DllMatched -eq $false) 'a record whose DLL could not be read opens the desktop as before but gives no word'
    Write-Platform ''
    $q = Get-QualifiedDesktop
    Check ($q.Ok -eq $true -and $q.DllMatched -eq $false) 'a record that does not name the DLL gives no word either'
    Write-Platform ('0' * 64)
    $q = Get-QualifiedDesktop
    Check ($null -eq $q.Ok -and $q.Skipped -eq 'windows_part_changed' -and $q.Passed) 'the hold passed with another UserOOBE.dll: not checked, so a start that wants the desktop qualifies again'
    Write-Platform 'unreadable'
    Check ((Get-QualifiedDesktop).Ok -eq $true) 'a record that could not read the DLL changes nothing'
} else { 'ok   (no UserOOBE.dll on this PC: the DLL comparison is not run)' }
# A desktop that failed with another agent payload than the one of now counts as not checked (user PC 2026-11-20: the
# replaced package kept the app-window view until qualify was run by hand, though the hint promised a new check).
function Write-Failed([string]$payload) {
    [IO.File]::WriteAllText($file, (@{ result = 'passed'; payload_sha256 = $payload
        steps = @{ desktop = @{ ok = $false; error = 'hidden_logon_incomplete'; logon = $refused; viewer_preparation = @{ monitor_step = 'dll_hash' } } } } | ConvertTo-Json -Depth 6))
}
Write-Failed 'p1'
$script:payloadNow = $null
Check ((Get-QualifiedDesktop).Ok -eq $false) 'a failed desktop stays failed while the payload of now is not known'
$script:payloadNow = 'p1'
$q = Get-QualifiedDesktop
Check ($q.Ok -eq $false -and $q.Hint -match '1306') 'a desktop that failed with this payload stays failed, with its hint'
$script:payloadNow = 'p2'
$q = Get-QualifiedDesktop
Check ($null -eq $q.Ok -and $q.Skipped -eq 'wintainer_updated' -and $q.Passed) 'a desktop that failed with another payload: not checked, so a start that wants the desktop qualifies again'
Write-Failed ''
Check ((Get-QualifiedDesktop).Ok -eq $false) 'a failed record that does not name its payload changes nothing'
[IO.File]::WriteAllText($file, (@{ result = 'passed'; payload_sha256 = 'p1'; steps = @{ desktop = @{ ok = $true; hold = @{ ok = $true } } } } | ConvertTo-Json -Depth 6))
Check ((Get-QualifiedDesktop).Ok -eq $true) 'a desktop that passed with another payload stays passed'
$script:payloadNow = $null
Write-Record @{ ok = $null; skipped = $true; reason = 'no_desktop_option' }
$q = Get-QualifiedDesktop
Check ($q.Local -and $null -eq $q.Ok -and $q.Skipped -eq 'no_desktop_option') 'a skipped desktop: not verified, with why'
Check (-not $q.Passed) 'a record without a result is not a passed qualification'
[IO.File]::WriteAllText($file, (@{ result = 'passed'; steps = @{ desktop = @{ ok = $true; hold = @{ ok = $true } } } } | ConvertTo-Json -Depth 6))
Check ((Get-QualifiedDesktop).Passed) 'a passed qualification says so'
Remove-Item -LiteralPath $localQualifications -Recurse -Force

# --- Get-MemoryRequestProblem (asked MB, this PC's MB, free MB) ---
$m = Get-MemoryRequestProblem 4096 16000 9000
Check ($m.Refuse -eq '' -and $m.Note -eq '') '4 GB on a 16 GB PC with 9 GB free: nothing to say'
$m = Get-MemoryRequestProblem 12288 16000 14000
Check ($m.Refuse -eq '' -and $m.Note -eq '') 'above the old 8 GB limit is taken'
$m = Get-MemoryRequestProblem 16384 16000 9000
Check ($m.Refuse -match '16 GB' -and $m.Refuse -match '15\.6 GB') 'more than this PC has is refused, with both sizes'
Check ((Get-MemoryRequestProblem 511 16000 9000).Refuse -match '511') 'below 512 MB is refused'
Check ((Get-MemoryRequestProblem 131073 200000 150000).Refuse -match '131073') 'above 128 GB is refused'
$m = Get-MemoryRequestProblem 12288 16000 9000
Check ($m.Refuse -eq '' -and $m.Note -match '12 GB' -and $m.Note -match '8\.8 GB') 'more than what is free now is a note, not a refusal'
$m = Get-MemoryRequestProblem 12288 0 0
Check ($m.Refuse -eq '' -and $m.Note -eq '') 'a PC whose memory could not be read is not refused here'
# Sizes that would show the same GB number are given in MB (lab 2026-11-29: "4 GB is more than ... free now (4 GB)").
$m = Get-MemoryRequestProblem 4096 16000 4050
Check ($m.Note -match '4096 MB' -and $m.Note -match '4050 MB' -and $m.Note -notmatch ' GB') 'a note whose two sizes round to the same GB number names them in MB'
$m = Get-MemoryRequestProblem 8200 8192 4000
Check ($m.Refuse -match '8200 MB' -and $m.Refuse -match '8192 MB') 'so does a refusal'

# --- Stop-Workspace -AcceptEnded ---
$Root = 'C:\nowhere'
function Invoke-Dbictl($arguments) { [pscustomobject]@{ Code = 0; Text = '{"ok":true}'; Json = [pscustomobject]@{ ok = $true } } }
$script:state = $null
function Get-State($wid) { return $script:state }
$script:state = [pscustomobject]@{ state = 'Failed'; cleanup_confirmed = $true }
Check ((Stop-Workspace 'w' -AcceptEnded) -eq $true) 'an ended VM with confirmed cleanup counts as stopped when accepted'
Check ((Stop-Workspace 'w') -eq $false) 'without -AcceptEnded a Failed VM is not a stop'
$script:state = [pscustomobject]@{ state = 'NeedsReconcile'; cleanup_confirmed = $false }
Check ((Stop-Workspace 'w' -AcceptEnded) -eq $false) 'unconfirmed cleanup is never accepted'
$script:state = [pscustomobject]@{ state = 'Stopped'; cleanup_confirmed = $true }
Check ((Stop-Workspace 'w') -eq $true) 'a normal stop still passes'
Check ($script:lastStopState.state -eq 'Stopped' -and $script:lastStopState.cleanup_confirmed) 'the last state a stop saw is kept for the record (the broker may be gone after it)'
# No broker for the root (it ended with the last VM): the stop returns at once, not after 30 state polls of 10 s each.
function Invoke-Dbictl($arguments) { $t = '{"ok":false,"error":{"code":"broker_unavailable","message":"x"}}'; [pscustomobject]@{ Code = 3; Text = $t; Json = ($t | ConvertFrom-Json) } }
$script:statePolls = 0
function Get-State($wid) { $script:statePolls++; return $null }
$script:lastStopState = 'unchanged'
Check ((Stop-Workspace 'w') -eq $false -and $script:statePolls -eq 0 -and $null -eq $script:lastStopState) 'no broker: the stop is not waited for and is not a confirmed stop'
function Invoke-Dbictl($arguments) { [pscustomobject]@{ Code = 0; Text = '{"ok":true}'; Json = [pscustomobject]@{ ok = $true } } }
function Get-State($wid) { return $script:state }
# --- Test-ScopeFits (v3 pins the package, v4 approves the build for any package version) ---
function Plan($scope, [bool]$applies = $true) { [pscustomobject]@{ contract = [pscustomobject]@{ applies = $applies; execution_scope = $scope }; automation_scope_viewer_sha256 = 'a1'; payload_sha256 = 'p1' } }
Check (Test-ScopeFits (Plan ([pscustomobject]@{ version = 4; viewer_listener = $true; host_execution_context = 'administrator_high' }))) 'v4 fits any package'
Check (-not (Test-ScopeFits (Plan ([pscustomobject]@{ version = 4; viewer_listener = $true }) $false))) 'a record that does not apply never fits'
Check (-not (Test-ScopeFits (Plan ([pscustomobject]@{ version = 4; viewer_listener = $false })))) 'v4 without the viewer does not fit'
Check (Test-ScopeFits (Plan ([pscustomobject]@{ version = 3; viewer_listener = $true; automation_inputs_sha256 = 'a1'; payload_sha256 = 'p1' }))) 'v3 fits its own package'
Check (-not (Test-ScopeFits (Plan ([pscustomobject]@{ version = 3; viewer_listener = $true; automation_inputs_sha256 = 'a1'; payload_sha256 = 'p2' })))) 'v3 refuses another agent payload'
Check (-not (Test-ScopeFits (Plan $null))) 'no scope does not fit'

# --- Get-SandboxPresence / Assert-NoUserSandbox ---
$script:procs = @()
function Get-Process { param([string[]]$Name, $ErrorAction) return $script:procs }
$script:list = [pscustomobject]@{ Json = [pscustomobject]@{ ok = $true; result = [pscustomobject]@{ workspaces = @() } } }
$script:sbx = $null
function Invoke-Dbictl($arguments) {
    if ($arguments[0] -eq 'sandbox') { return [pscustomobject]@{ Code = 0; Text = ''; Json = $script:sbx } }
    return $script:list
}
function Status($processes = @(), $systems = @(), [string]$hcs = 'ok') {
    $kinds = @($systems | ForEach-Object { $_.kind })
    [pscustomobject]@{ kind = 'dbi.sandbox-status'; running = [bool](@($processes).Count -or ($kinds -contains 'user_sandbox'))
        platform_busy = [bool]($kinds -contains 'platform_busy'); processes = @($processes); systems = @($systems)
        hcs = [pscustomobject]@{ status = $hcs; hresult = '0x00000000' } }
}
function Vm([string]$kind, [string]$id = '9b0425aa-63a6-4e6d-844f-3ce7e192ab66') { [pscustomobject]@{ id = $id; owner = 'x'; state = 'Running'; kind = $kind } }
function Throws($block) { try { & $block; return $null } catch { return $_.Exception.Message } }
$script:sbx = Status
$s = Get-SandboxPresence
Check (-not $s.Running -and -not $s.Session -and -not $s.PlatformBusy -and $s.Hcs -eq 'ok') 'nothing running: the user Sandbox is absent, HCS answered'
Check ($null -eq (Throws { Assert-NoUserSandbox })) 'a delete may go ahead when nothing runs and HCS answered'
$script:sbx = Status @() @([pscustomobject]@{ id = 'abcdef0123'; owner = ''; state = 'Running'; kind = 'user_sandbox'; basis = 'template_clone'; template_owner = 'CmService' })
Check ((Get-SandboxPresence).Detail -match '템플릿 복제 VM abcdef01\(owner 없음, 템플릿 owner CmService, Running\)') 'a template clone is named as one, with its owners'
$script:sbx = Status @() @(Vm 'user_sandbox')
$s = Get-SandboxPresence
Check ($s.Running -and $s.Session -and $s.Detail -match 'Sandbox VM 9b0425aa') 'the Sandbox VM alone (its processes renamed) still counts as the user Sandbox'
Check ((Throws { Assert-NoUserSandbox }) -match '실행 중') 'a delete is refused while the Sandbox VM runs'
$script:sbx = Status @('WindowsSandboxClient.exe')
$s = Get-SandboxPresence
Check ($s.Running -and -not $s.Session) 'a viewer client alone is running but not the user Sandbox itself (it may be Wintainer own)'
Check ((Throws { Assert-NoUserSandbox }) -match '클라이언트 창') 'a client alone still waits, said as a client window'
$script:sbx = Status @('WindowsSandboxRemoteSession.exe')
Check ((Get-SandboxPresence).Session) 'the Sandbox app process is the user Sandbox itself'
$script:sbx = Status @() @(Vm 'platform_busy' '7183ed3f-edc8-412c-9f9a-be858d2b8c2b')
$s = Get-SandboxPresence
Check (-not $s.Running -and $s.PlatformBusy) 'CmService preparing a template is busy, not a running Sandbox'
Check ((Throws { Assert-NoUserSandbox }) -match '템플릿') 'a delete is refused while CmService prepares a template'
$script:sbx = Status @() @() 'unavailable'
Check ((Throws { Assert-NoUserSandbox }) -match 'HCS unavailable') 'a delete is refused when the compute systems could not be listed'
$script:sbx = $null
$script:procs = @([pscustomobject]@{ Name = 'WindowsSandboxRemoteSession' })
$s = Get-SandboxPresence
Check ($s.Running -and $s.Session -and $s.Hcs -eq 'unknown') 'without an answer from dbictl the process names still decide'
Check ((Throws { Assert-NoUserSandbox }) -match '실행 중') 'and a delete is refused'
$script:procs = @()
Check ((Throws { Assert-NoUserSandbox }) -match 'HCS unknown') 'without an answer and without processes a delete is still refused (not confirmed)'
$script:procs = @([pscustomobject]@{ Name = 'WindowsSandboxClient' })
$s = Get-SandboxPresence
Check ($s.Running -and -not $s.Session) 'the fallback also tells the client alone from the Sandbox itself'
$script:procs = @()
$script:sbx = Status

# --- Test-DesktopTestable ---
Check (Test-DesktopTestable) 'nothing running: the desktop can be tested'
$script:sbx = Status @() @(Vm 'user_sandbox')
Check (-not (Test-DesktopTestable)) 'the Sandbox VM alone makes the desktop untestable now'
$script:sbx = Status @() @() 'unavailable'
Check (-not (Test-DesktopTestable)) 'the desktop is not tested when the compute systems cannot be listed'
$script:sbx = Status
$script:sbx = $null
$script:procs = @([pscustomobject]@{ Name = 'WindowsSandboxRemoteSession' })
Check (-not (Test-DesktopTestable)) 'the user Sandbox runs: not testable now'
$script:procs = @()
$script:sbx = Status
$script:list.Json.result.workspaces = @([pscustomobject]@{ id = 'a'; state = 'Running'; viewer_session = 2 })
Check (-not (Test-DesktopTestable)) 'another workspace holds the desktop: not testable now'
$script:list.Json.result.workspaces = @([pscustomobject]@{ id = 'a'; state = 'Stopped'; viewer_session = 2 })
Check (Test-DesktopTestable) 'a stopped holder does not count'
Remove-Item function:Get-Process
$script:testable = $true
function Test-DesktopTestable { return $script:testable }

# --- Get-QualifyNeed ---
$hardBlockers = 'administrator_required', 'servicing_reboot_pending'
$profileCodes = 'profile_stale', 'environment_drift'
$work = Join-Path $testArea ('qn-' + [guid]::NewGuid())
$localContracts = Join-Path $work 'contracts.local'; $localQualifications = Join-Path $work 'qualifications.local'; $localProfiles = Join-Path $work 'profiles.local'
New-Item -ItemType Directory -Path $localContracts, $localQualifications, $localProfiles | Out-Null
$v4 = [pscustomobject]@{ version = 4; viewer_listener = $true; host_execution_context = 'administrator_high' }
$script:plan = $null
function Get-Plan { return $script:plan }
function Blocked([string[]]$codes, $scope = $v4) { $p = Plan $scope; $p | Add-Member -NotePropertyName blockers -NotePropertyValue @($codes | ForEach-Object { [pscustomobject]@{ code = $_ } }); $p }
$script:plan = Blocked @('servicing_reboot_pending', 'profile_stale')
Check ($null -eq (Get-QualifyNeed)) 'a hard blocker is not something qualify fixes'
$script:plan = Blocked @('profile_stale')
Check ((Get-QualifyNeed) -eq 'profile_stale') 'a new Windows build needs qualify'
$script:plan = Blocked @() ([pscustomobject]@{ version = 3; viewer_listener = $true; automation_inputs_sha256 = 'a1'; payload_sha256 = 'old' })
Check ((Get-QualifyNeed) -eq 'no_contract_for_this_package') 'a v3 record for another payload needs qualify'
$script:plan = Blocked @()
Check ($null -eq (Get-QualifyNeed)) 'a fitting shipped record needs nothing'
$contractFile = Join-Path $localContracts 'windows-test.json'
[IO.File]::WriteAllText($contractFile, '{"local":true}')
Check ((Get-QualifyNeed) -eq 'self_test_not_passed') 'a local record without a passed self-test needs qualify'
[IO.File]::WriteAllText((Join-Path $localQualifications 'windows-test.json'), (@{ result = 'passed'; contract_sha256 = (Get-FileSha256 $contractFile); profile_sha256 = $null } | ConvertTo-Json))
Check ($null -eq (Get-QualifyNeed)) 'a local record whose self-test passed needs nothing'
Check ((Get-QualifyNeed -WantDesktop $true) -eq 'desktop_not_verified') 'a start that wants the desktop the record never tested qualifies again'
$sha = Get-FileSha256 $contractFile
[IO.File]::WriteAllText((Join-Path $localQualifications 'windows-test.json'), (@{ result = 'passed'; contract_sha256 = $sha; profile_sha256 = $null; steps = @{ desktop = @{ ok = $true; hold = @{ ok = $true } } } } | ConvertTo-Json -Depth 5))
Check ($null -eq (Get-QualifyNeed -WantDesktop $true)) 'a desktop that passed with its hold needs nothing'
[IO.File]::WriteAllText((Join-Path $localQualifications 'windows-test.json'), (@{ result = 'passed'; contract_sha256 = $sha; profile_sha256 = $null; steps = @{ desktop = @{ ok = $false; error = 'guest_stopped' } } } | ConvertTo-Json -Depth 5))
Check ($null -eq (Get-QualifyNeed -WantDesktop $true)) 'a desktop that failed is not retried at every start'
# The plan's payload is p1. A failure recorded with it stays; one recorded with another payload is checked again.
function Write-FailedNeed([string]$payload) {
    [IO.File]::WriteAllText((Join-Path $localQualifications 'windows-test.json'), (@{ result = 'passed'; contract_sha256 = $sha; profile_sha256 = $null; payload_sha256 = $payload
        steps = @{ desktop = @{ ok = $false; error = 'guest_stopped' } } } | ConvertTo-Json -Depth 5))
}
Write-FailedNeed 'p1'
Check ($null -eq (Get-QualifyNeed -WantDesktop $true)) 'a desktop that failed with this payload is not retried'
Write-FailedNeed 'p0'
Check ((Get-QualifyNeed -WantDesktop $true) -eq 'desktop_not_verified') 'a desktop that failed with another payload is checked again by a start that wants it'
Check ($null -eq (Get-QualifyNeed)) 'and not by a start that does not want the desktop'
$script:testable = $false
Check ($null -eq (Get-QualifyNeed -WantDesktop $true)) 'nor while the desktop cannot be tested now'
$script:testable = $true
[IO.File]::WriteAllText($contractFile, '{"local":true,"changed":1}')
Check ((Get-QualifyNeed) -eq 'self_test_not_passed') 'a changed local record needs qualify again'
# Under a shipped record (no local contract): a passed local qualification that skipped the desktop.
Remove-Item -LiteralPath $contractFile
$qualFile = Join-Path $localQualifications 'windows-test.json'
[IO.File]::WriteAllText($qualFile, (@{ result = 'passed'; steps = @{ desktop = @{ ok = $null; skipped = $true; reason = 'no_desktop_option' } } } | ConvertTo-Json -Depth 5))
Check ((Get-QualifyNeed -WantDesktop $true) -eq 'desktop_not_verified') 'under a shipped record a skipped desktop is tested when start wants it'
Check ($null -eq (Get-QualifyNeed)) 'under a shipped record nothing is needed without the desktop'
$script:testable = $false
Check ($null -eq (Get-QualifyNeed -WantDesktop $true)) 'not while the desktop cannot be tested now: start uses the app-window view'
$script:testable = $true
[IO.File]::WriteAllText($qualFile, (@{ result = 'failed'; steps = @{ start = @{ ok = $false } } } | ConvertTo-Json -Depth 5))
Check ($null -eq (Get-QualifyNeed -WantDesktop $true)) 'a failed qualification under a shipped record does not make every start qualify'
Remove-Item -LiteralPath $qualFile
Check ($null -eq (Get-QualifyNeed -WantDesktop $true)) 'no local qualification under a shipped record: the desktop is tried as before'
Remove-Item -LiteralPath $work -Recurse -Force

# --- Get-LayerOutlook ---
$Root = Join-Path $testArea ('lo-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path (Join-Path $Root 'images\K1'), (Join-Path $Root 'images\OLD') | Out-Null
$script:plan = [pscustomobject]@{ execution_image_keys = [pscustomobject]@{ current = 'K1'; legacy = 'L1' } }
function Get-ImageKeys { @('K1', 'OLD') }
$o = Get-LayerOutlook
Check ($o -and $o.Key -eq 'K1' -and $o.OtherReady -eq 0) 'no ready image for this package: a new layer is announced'
[IO.File]::WriteAllText((Join-Path $Root 'images\K1\ready.json'), '{}')
Check ($null -eq (Get-LayerOutlook)) 'a ready image: no notice'
[IO.File]::WriteAllText((Join-Path $Root 'images\K1\retirement.json'), '{}')
Check ($null -ne (Get-LayerOutlook)) 'a retired image is prepared again: the notice comes back'
[IO.File]::WriteAllText((Join-Path $Root 'images\OLD\ready.json'), '{}')
Check ((Get-LayerOutlook).OtherReady -eq 1) 'another ready image in the folder is counted'
# An image record whose layer folder is gone while the layer store is there is a record only (2026-11-17: turning the
# Windows Sandbox feature off and on removes every layer, and the notices kept counting such images).
$layerStore = Join-Path $testArea 'layers-lo'
New-Item -ItemType Directory -Force -Path $layerStore | Out-Null
[IO.File]::WriteAllText((Join-Path $Root 'images\OLD\x.imagerecord.json'), '{"layer_id":"11111111-2222-3333-4444-555555555555"}')
Check ((Get-LayerOutlook).OtherReady -eq 0) 'a ready image whose layer folder is gone is not counted'
New-Item -ItemType Directory -Path (Join-Path $layerStore '11111111-2222-3333-4444-555555555555') | Out-Null
Check ((Get-LayerOutlook).OtherReady -eq 1) 'with its layer folder there it is counted'
$layerStore = Join-Path $testArea 'no-such-store'
Check ((Get-LayerOutlook).OtherReady -eq 1) 'a layer store that cannot be seen counts the image as before'
$layerStore = Join-Path $testArea 'layers-lo'
[IO.File]::WriteAllText((Join-Path $Root 'images\OLD\x.imagerecord.json'), '{"layer_id":"not-a-layer-id"}')
Check ((Get-LayerOutlook).OtherReady -eq 1) 'a record that names no layer counts the image as before'
[IO.File]::WriteAllText((Join-Path $Root 'images\OLD\retirement.json'), '{}')
Check ((Get-LayerOutlook).OtherReady -eq 0) 'a retired other image is not counted'
Remove-Item -LiteralPath $Root -Recurse -Force
# --- Test-ServicingActive / Get-PlanAdvice: a reboot-pending flag while Windows servicing (TiWorker) works ---
$script:procs = @()
function Get-Process { param([string[]]$Name, $ErrorAction) return @($script:procs | Where-Object { -not $Name -or $_.Name -in $Name }) }
Check (-not (Test-ServicingActive)) 'no TiWorker: servicing is not active'
$script:procs = @([pscustomobject]@{ Name = 'WindowsSandboxClient' })
Check (-not (Test-ServicingActive)) 'another process is not servicing'
$script:procs = @([pscustomobject]@{ Name = 'TiWorker' })
Check (Test-ServicingActive) 'TiWorker runs: servicing is active'
$pending = Blocked @('servicing_reboot_pending')
$a = Get-PlanAdvice $pending
Check ($a -match '설치하는 중' -and $a -match '몇 분 뒤 다시 start' -and $a -match 'PC를 다시 시작한 뒤 start') 'reboot pending while TiWorker runs: try again in a few minutes, restart only if it stays'
Check ($a -notmatch '재부팅을 기다리고 있습니다') 'and not the restart-first wording'
$a = Get-PlanAdvice (Blocked @('servicing_reboot_pending', 'profile_stale'))
Check ($a -match '몇 분 뒤 다시 start') 'the reboot-pending advice still comes before a new-build notice'
$script:procs = @()
$a = Get-PlanAdvice $pending
Check ($a -match '재부팅을 기다리고 있습니다' -and $a -match 'PC를 다시 시작한 뒤 start 하세요') 'reboot pending without servicing: restart first (unchanged)'
$script:procs = @([pscustomobject]@{ Name = 'TiWorker' })
Check ((Get-PlanAdvice (Blocked @('administrator_required'))) -match '실행할 수 없습니다') 'another hard blocker is unaffected by servicing'
Check ((Get-PlanAdvice (Blocked @('profile_stale'))) -match '자동으로 다시 검증') 'a new build still says start -Trial qualifies first'
# --- Get-PlanAdvice: a trial build asked without the consent (the overview opened without --trial, 2026-11-05) ---
function TrialOnly([bool]$eligible = $true) {
    $p = Blocked @('generation_contract_unverified', 'independent_boot_unverified')
    $p | Add-Member -NotePropertyName can_execute -NotePropertyValue $false
    $p | Add-Member -NotePropertyName trial -NotePropertyValue ([pscustomobject]@{ eligible = $eligible; accepted = $false })
    $p
}
$Trial = $false
$a = Get-PlanAdvice (TrialOnly)
Check ($a -match '시험 단계라 동의가 필요' -and $a -match 'config trial on' -and $a -match '--trial' -and $a -notmatch '막힌 이유') 'a trial build without the consent says how to consent'
Check ((Get-PlanAdvice (TrialOnly $false)) -match '막힌 이유') 'a build not open to trial keeps the blocker list'
$Trial = $true
Check ((Get-PlanAdvice (TrialOnly)) -match '막힌 이유') 'with the consent given the trial notice is not the reason'
$Trial = $false
Check ((Get-PlanAdvice (Blocked @('profile_stale'))) -match '자동으로 다시 검증') 'a new build without the consent still says start -Trial qualifies first'
# --- -Program (D-20261105-06): what it asks for, and the VM path through the shares that arrived ---
$pw = Join-Path $testArea 'prog'
$fakeWin = Join-Path $pw 'Windows'
New-Item -ItemType Directory -Force -Path (Join-Path $fakeWin 'System32'), (Join-Path $pw 'Apps\My App\bin') | Out-Null
foreach ($f in 'Windows\System32\cmd.exe', 'Windows\System32\notepad.exe', 'Apps\My App\bin\tool.exe', 'Apps\My App\msedge.exe') { [IO.File]::WriteAllText((Join-Path $pw $f), '') }
$hostExe = Join-Path $pw 'Apps\My App\bin\tool.exe'
$r = Get-ProgramRequest $hostExe $fakeWin
Check ($r.Kind -eq 'host' -and $r.Host -eq $hostExe -and $r.Folder -eq (Join-Path $pw 'Apps\My App\bin')) 'a program on this PC: run from its folder'
Check ((Get-ProgramRequest "  `"$hostExe`"  " $fakeWin).Kind -eq 'host') 'quotes and spaces around the path are taken off'
$r = Get-ProgramRequest (Join-Path $fakeWin 'System32\cmd.exe') $fakeWin
Check ($r.Kind -eq 'guest' -and $r.Command -eq (Join-Path $fakeWin 'System32\cmd.exe')) "Windows' own program: the same path in the VM"
$r = Get-ProgramRequest (Join-Path $fakeWin 'System32\notepad.exe') $fakeWin
Check ($r.Kind -eq 'app' -and $r.App -eq 'notepad') "this PC's notepad comes as -App notepad"
$r = Get-ProgramRequest 'cmd.exe /k echo hi' $fakeWin
Check ($r.Kind -eq 'guest' -and $r.Command -eq 'cmd.exe /k echo hi') 'text that is not a file here runs in the VM as it is'
Check ((Get-ProgramRequest 'D:\nowhere\x.exe' $fakeWin).Kind -eq 'guest') 'a path that does not exist here is a VM path'
Check ((Get-ProgramRequest $pw $fakeWin).Kind -eq 'guest') 'a folder is not a program'
$asked = @([pscustomobject]@{ Path = (Join-Path $pw 'Apps') })
Check (Test-ShareCovers (Join-Path $pw 'Apps\My App\bin') $asked) 'a folder above it already asked: not shared again'
Check (-not (Test-ShareCovers (Join-Path $pw 'Apps\My App\bin') @([pscustomobject]@{ Path = (Join-Path $pw 'App') }))) 'a name that only starts the same does not cover it'
Check (-not (Test-ShareCovers (Join-Path $pw 'x') @())) 'nothing asked: shared'
$items = @([pscustomobject]@{ Path = (Join-Path $pw 'Apps'); Drive = 'Y:' }, [pscustomobject]@{ Path = (Join-Path $pw 'Apps\My App\bin'); Drive = 'Z:' },
           [pscustomobject]@{ Path = (Join-Path $pw 'Apps\My App'); Drive = $null })
Check ((Get-GuestProgramPath $hostExe $items) -eq 'Z:\tool.exe') 'the longest shared folder with a letter wins'
Check ((Get-GuestProgramPath (Join-Path $pw 'Apps\My App\msedge.exe') $items) -eq 'Y:\My App\msedge.exe') 'a folder without a letter is skipped'
Check ($null -eq (Get-GuestProgramPath 'C:\elsewhere\a.exe' $items)) 'no share holds it: none'
Check ((Get-ProgramCommand 'Z:\tool.exe') -eq 'Z:\tool.exe' -and (Get-ProgramCommand 'Y:\My App\tool.exe') -eq '"Y:\My App\tool.exe"') 'quoted only with spaces'
$edge = Get-ProgramCommand 'Y:\My App\msedge.exe'
Check ($edge.StartsWith('"Y:\My App\msedge.exe" ') -and $edge -match '--allow-run-as-system' -and $edge -match '--do-not-de-elevate' -and $edge.Contains('--user-data-dir=C:\edge-profile')) 'Edge gets its switches (I-152)'
$spaced = Join-Path $pw 'Apps\My App\msedge.exe'
$r = Get-ProgramRequest "$spaced https://example.com" $fakeWin
Check ($r.Kind -eq 'host' -and $r.Host -eq $spaced -and $r.Arguments -eq 'https://example.com') 'a path with spaces and arguments after it: the path up to .exe, the rest as arguments'
$r = Get-ProgramRequest "`"$hostExe`" --flag `"a b`"" $fakeWin
Check ($r.Kind -eq 'host' -and $r.Host -eq $hostExe -and $r.Arguments -eq '--flag "a b"') 'a quoted path and its arguments'
$r = Get-ProgramRequest "$(Join-Path $fakeWin 'System32\cmd.exe') /k dir" $fakeWin
Check ($r.Kind -eq 'guest' -and $r.Command -eq "$(Join-Path $fakeWin 'System32\cmd.exe') /k dir") "Windows' own program with arguments keeps them"
$r = Get-ProgramRequest "$(Join-Path $fakeWin 'System32\notepad.exe') C:\a.txt" $fakeWin
Check ($r.Kind -eq 'app' -and $r.Arguments -eq 'C:\a.txt') 'notepad with a file keeps the file as its argument'
Check ((Get-ProgramRequest "$pw\nothing.exe x" $fakeWin).Kind -eq 'guest') 'a path that is not here, with arguments: a VM command'
# Notepad by its bare name (the VM image has none): this PC's notepad, with its arguments.
foreach ($bare in 'notepad', 'Notepad.exe', '"notepad.exe"') {
    $r = Get-ProgramRequest $bare $fakeWin
    Check ($r.Kind -eq 'app' -and $r.App -eq 'notepad' -and $r.Arguments -eq '') "--program $bare is this PC's notepad (-App notepad)"
}
$r = Get-ProgramRequest 'notepad.exe C:\a b.txt' $fakeWin
Check ($r.Kind -eq 'app' -and $r.Arguments -eq 'C:\a b.txt') 'bare notepad keeps its arguments'
Check ((Get-ProgramRequest 'notepad++.exe' $fakeWin).Kind -eq 'guest' -and (Get-ProgramRequest 'notepadx' $fakeWin).Kind -eq 'guest') 'other names that start with notepad stay VM commands'
Check ((Get-ProgramCommand 'Z:\tool.exe' '-x 1') -eq 'Z:\tool.exe -x 1') 'arguments follow the path'
# Outside functions the launcher's variables are its parameters' too (names ignore case): only these are set on
# purpose there; a new one (2026-11-06: $command was the -Command parameter, whose ValidateSet refused a program).
$params = @($ast.ParamBlock.Parameters | ForEach-Object { $_.Name.VariablePath.UserPath.ToLowerInvariant() })
$topLevel = @($ast.FindAll({ param($n) $n -is [Management.Automation.Language.AssignmentStatementAst] -and $n.Left -is [Management.Automation.Language.VariableExpressionAst] }, $true) |
    Where-Object { $p = $_.Parent; while ($p -and -not ($p -is [Management.Automation.Language.FunctionDefinitionAst])) { $p = $p.Parent }; -not $p } |
    ForEach-Object { $_.Left.VariablePath.UserPath.ToLowerInvariant() } | Where-Object { $_ -in $params } | Sort-Object -Unique)
# name: a kept VM's name is its VM's name too (start -Resume <name>, D-20261209-03).
$meant = 'app', 'id', 'name', 'nodesktop', 'out', 'root', 'share'
Check (@($topLevel | Where-Object { $_ -notin $meant }).Count -eq 0) "outside functions only these parameters are set: $($topLevel -join ', ')"
$edge = Get-ProgramCommand 'Y:\My App\msedge.exe' 'https://example.com'
Check ($edge.StartsWith('"Y:\My App\msedge.exe" --allow-run-as-system') -and $edge.EndsWith(' https://example.com')) 'Edge: its switches, then the arguments'
Remove-Item function:Get-Process
Check ((Test-ServicingActive) -is [bool]) 'the real process query answers true or false without throwing'
# Invoke-Dbictl reads dbictl's UTF-8 whatever the console code page (2026-11-07, a teammate's Korean Windows: under
# code page 949 the name 보고서 swallowed its closing quote and the JSON did not parse). The real function, renamed
# (the mocks above keep the name), with cmd's type as the native program that prints the UTF-8 bytes.
$real = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'Invoke-Dbictl' }, $true)
. ([scriptblock]::Create(($real.Extent.Text -replace '^function Invoke-Dbictl', 'function Invoke-RealDbictl')))
$korean = [string][char]0xBCF4 + [char]0xACE0 + [char]0xC11C
$utf8File = Join-Path $testArea 'utf8.json'
[IO.File]::WriteAllText($utf8File, ('{"ok":true,"result":{"label":"' + $korean + '","state":"Running"}}'), (New-Object Text.UTF8Encoding($false)))
$dbictl = 'cmd.exe'
$savedEncoding = [Console]::OutputEncoding
$set949 = try { [Console]::OutputEncoding = [Text.Encoding]::GetEncoding(949); $true } catch { $false }
if ($set949) {
    try {
        $r = Invoke-RealDbictl @('/c', 'type', $utf8File)
        Check ($r.Json -and $r.Json.result.label -eq $korean -and $r.Json.result.state -eq 'Running') "dbictl's UTF-8 JSON with a Korean name parses under code page 949"
        Check ([Console]::OutputEncoding.CodePage -eq 949) 'the console code page is put back after the call'
    } finally { try { [Console]::OutputEncoding = $savedEncoding } catch {} }
} else { 'skip the code page check: this process has no console to set' }
# dbictl gets the launcher's language and theme (WINTAINER_LANG / WINTAINER_THEME), and the variables are put back after it.
$savedLang = $env:WINTAINER_LANG; $savedTheme = $env:WINTAINER_THEME
try {
    $env:WINTAINER_LANG = $null; $env:WINTAINER_THEME = 'light'
    $script:WintainerLang = 'en'; $script:WintainerTheme = 'dark'
    $r = Invoke-RealDbictl @('/c', 'echo', '[%WINTAINER_LANG%][%WINTAINER_THEME%]')
    Check ($r.Text -match '\[en\]\[dark\]') "dbictl sees the launcher's language and theme: $($r.Text.Trim())"
    Check ($null -eq $env:WINTAINER_LANG -and $env:WINTAINER_THEME -eq 'light') 'and the shell keeps its own values afterwards'
    $script:WintainerTheme = $null
    $r = Invoke-RealDbictl @('/c', 'echo', '[%WINTAINER_THEME%]')
    Check ($r.Text -match '\[light\]') 'no theme chosen: the shell value is left to the child as it is'
    # No broker on this PC: a request that never starts one answers broker_unavailable without running dbictl.
    $script:noBroker = $true
    function Test-NoBroker { $script:noBroker }
    $r = Invoke-RealDbictl @('workspace', 'status', '--root', 'C:\nowhere', '--id', 'x')
    Check ($r.Json -and $r.Json.ok -eq $false -and $r.Json.error.code -eq 'broker_unavailable') 'no broker: status answers broker_unavailable at once'
    $r = Invoke-RealDbictl @('/c', 'echo', 'ran')
    Check ($r.Text -match 'ran') 'requests other than workspace ones still run'
} finally { $env:WINTAINER_LANG = $savedLang; $env:WINTAINER_THEME = $savedTheme; $script:WintainerLang = $null; $script:WintainerTheme = $null }
# Clear-FileCopies: only copies of VMs known to have ended go (a busy broker or a failed call keeps them).
$logDir = Join-Path $testArea 'root.launcher'
$ids = @{ stopped = '11111111-0000-4000-8000-000000000001'; running = '11111111-0000-4000-8000-000000000002'; busy = '11111111-0000-4000-8000-000000000003'
          gone = '11111111-0000-4000-8000-000000000004'; nobroker = '11111111-0000-4000-8000-000000000005'; keep = '11111111-0000-4000-8000-000000000006' }
foreach ($id in $ids.Values) { New-Item -ItemType Directory -Force -Path (Join-Path $logDir "files\$id\copy") | Out-Null }
function Invoke-Dbictl($arguments) {
    $id = $arguments[-1]
    $answer = if ($id -eq $ids.stopped) { '{"ok":true,"result":{"state":"Stopped"}}' }
              elseif ($id -eq $ids.running) { '{"ok":true,"result":{"state":"Running"}}' }
              elseif ($id -eq $ids.busy) { '{"ok":false,"error":{"code":"broker_busy"}}' }
              elseif ($id -eq $ids.gone) { '{"ok":false,"error":{"code":"workspace_not_owned"}}' }
              elseif ($id -eq $ids.nobroker) { '{"ok":false,"error":{"code":"broker_unavailable"}}' }
              else { 'not json' }
    $json = try { $answer | ConvertFrom-Json } catch { $null }
    [pscustomobject]@{ Code = 0; Text = $answer; Json = $json }
}
Clear-FileCopies $ids.keep
$left = @(Get-ChildItem -LiteralPath (Join-Path $logDir 'files') -Directory | ForEach-Object Name | Sort-Object)
$expected = @($ids.running, $ids.busy, $ids.keep | Sort-Object)
Check (($left -join ',') -eq ($expected -join ',')) "file copies: ended / unknown to the broker / no broker go; running, busy and the starting VM stay ($($left.Count) left)"
# Get-WorkspaceRecord: the broker's last record file of a VM, read only.
$Root = Join-Path $testArea 'recroot'
New-Item -ItemType Directory -Force -Path (Join-Path $Root 'workspaces') | Out-Null
$rid = '22222222-0000-4000-8000-000000000001'
[IO.File]::WriteAllText((Join-Path $Root "workspaces\$rid.json"), (@{ kind = 'dbi.workspace'; id = $rid; state = 'Stopped' } | ConvertTo-Json))
Check ((Get-WorkspaceRecord $rid).state -eq 'Stopped') 'a record file is read back'
Check ($null -eq (Get-WorkspaceRecord '22222222-0000-4000-8000-000000000009') -and $null -eq (Get-WorkspaceRecord '..\x')) 'no file, or not an id: no record'
} finally {
    Remove-Item -LiteralPath $testArea -Recurse -Force -ErrorAction SilentlyContinue
}
"failures: $fail"
exit $fail
