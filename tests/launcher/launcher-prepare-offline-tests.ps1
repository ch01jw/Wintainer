# Offline check of the launcher's Windows-update handling (2026-11-13): prepare (Invoke-Prepare and its holds), the
# layer policy (Get/Set/Test-LayerPolicy, trial builds), the image origins (Save-ImageOrigin, Test-UpdateLeftover), the
# old-image list and what the policy may take (Get-InUseImage, Get-OldImageKeys, Get-AutoCleanCandidates), the policy's
# delete wrapper (Invoke-AutoClean, Get-AutoCleanHold), the consent and back-off (Test-TrialConsentNow,
# Get-PrepareBackoff, Get-RecentQualifyFailure), the lock start holds (Open-QualifyLock, Wait-PrepareLock -Hold,
# Invoke-Qualify -FromStart) and the state the overview reads (Set-PrepareState). Functions come from
# scripts/dbi-workspace.ps1's AST; the plan, qualify, cleanup and Sandbox checks are stand-ins. No VM, no dbictl. Files
# only under the test output folder.
$ErrorActionPreference = 'Stop'
$path = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\scripts\dbi-workspace.ps1'))
$tokens = $null; $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$tokens, [ref]$errors)
if ($errors.Count) { throw "parse errors: $($errors[0].Message)" }
foreach ($name in 'L', 'Get-ImageKeys', 'Get-InUseImage', 'Get-OldImageKeys', 'Test-ImageLayerGone', 'Get-LayerPolicy', 'Test-LayerPolicy', 'Set-LayerPolicy', 'Get-ImageOrigins',
                  'Save-ImageOrigin', 'Test-UpdateLeftover', 'Get-AutoCleanCandidates', 'Invoke-AutoClean', 'Get-KeptPins', 'Test-KeptPinned', 'Get-AutoCleanHold', 'Get-RecentQualifyFailure',
                  'Test-TrialConsentNow', 'Get-PrepareState', 'Get-PrepareBackoff', 'Set-PrepareState', 'Invoke-Prepare', 'Open-QualifyLock', 'Wait-PrepareLock',
                  'Invoke-Qualify', 'Wait-ServicingIdle') {
    $f = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true)
    if (-not $f) { throw "missing $name" }
    . ([scriptblock]::Create($f.Extent.Text))
}
$testArea = [IO.Path]::GetFullPath((Join-Path $(if ($env:DBI_TEST_OUTPUT) { $env:DBI_TEST_OUTPUT } else { Join-Path $PSScriptRoot '..\..\tmp\test-output' }) ('launcher-prepare-' + [guid]::NewGuid().ToString('N').Substring(0, 8))))
New-Item -ItemType Directory -Force -Path $testArea | Out-Null
$fail = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "ok   $what" } else { "FAIL $what"; $script:fail++ } }
$script:WintainerLang = 'ko'
$script:said = @()
function Say([string]$m) { $script:said += $m }
try {
$Root = Join-Path $testArea 'root'
$logDir = "$Root.launcher"
New-Item -ItemType Directory -Force -Path (Join-Path $Root 'images'), $logDir | Out-Null
$layerPolicyPath = Join-Path $logDir 'layer-policy.json'
$prepareStatePath = Join-Path $logDir 'prepare-state.json'
$imageOriginsPath = Join-Path $logDir 'image-origins.json'
$layerStore = Join-Path $testArea 'layers'
New-Item -ItemType Directory -Force -Path $layerStore | Out-Null
$localQualifications = Join-Path $testArea 'qualifications.local'
$hardBlockers = 'administrator_required', 'servicing_reboot_pending'
$TimeoutMinutes = 75
$v = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$thisBuild = "$($v.CurrentBuildNumber).$($v.UBR)"
function Get-OsId { 'windows-test' }
# No Windows cumulative update waits in these tests (launcher-update-offline-tests covers that order of prepare).
function Get-UpdateBlock { $null }
# Nor is this work folder at the image limit (launcher-update-offline-tests covers that wait).
function Get-ImageLimitHold { $null }
function Image([string]$key, [string]$built = $thisBuild, [switch]$Retired, [switch]$NotReady) {
    $dir = Join-Path $Root "images\$key"
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    if (-not $NotReady) { [IO.File]::WriteAllText((Join-Path $dir 'ready.json'), '{}') }
    if ($Retired) { [IO.File]::WriteAllText((Join-Path $dir 'retirement.json'), '{}') }
    [IO.File]::WriteAllText((Join-Path $dir 'r.imagerecord.json'), (@{ host_build = $built } | ConvertTo-Json))
}
$k1 = 'a' * 64; $k2 = 'b' * 64; $k3 = 'c' * 64; $k4 = 'd' * 64; $k5 = 'e' * 64; $k6 = 'f' * 64

# ---- layer policy ----
Check ($null -eq (Get-LayerPolicy) -and -not (Test-LayerPolicy)) 'no policy file: off'
Set-LayerPolicy 'on' 'option'
Check ((Test-LayerPolicy) -and (Get-LayerPolicy).by -eq 'option' -and (Get-LayerPolicy).trial_builds -eq $false) 'on without the trial consent: not for trial builds'
Check ($script:said[-1] -match '관측한 Windows 빌드에서만') 'and says so'
Set-LayerPolicy 'on' 'option' $true
Check ((Get-LayerPolicy).trial_builds -eq $true -and $script:said[-1] -match '관측하지 않은') 'on with the trial consent: trial builds too, said'
Set-LayerPolicy 'off' 'option' $true
Check (-not (Test-LayerPolicy) -and (Get-LayerPolicy).trial_builds -eq $false) 'off clears trial builds'
[IO.File]::WriteAllText($layerPolicyPath, '{"kind":"wintainer.layer-policy","auto_clean":"yes"}')
Check (-not (Test-LayerPolicy) -and $null -eq (Get-LayerPolicy)) 'a policy that is not a boolean counts as none'
[IO.File]::WriteAllText($layerPolicyPath, '{broken')
Check (-not (Test-LayerPolicy)) 'an unreadable policy is off'
Set-LayerPolicy 'off' 'safety'
Check ($script:said[-1] -match '껐습니다') 'a safety stop says the policy is now off'

# ---- the image in use, old ones, origins and what the policy may take ----
Image $k1 '26100.1'; Image $k2; Image $k3 -Retired; Image $k4 -NotReady; Image $k5; Image $k6
$plan = [pscustomobject]@{ execution_image_keys = [pscustomobject]@{ current = $k2; legacy = $k1 }; image_key = 'sha256:host-now'; host_fingerprint = 'sha256:fp'; automation_scope_viewer_sha256 = 'auto' }
Check ((Get-InUseImage $plan) -eq $k2) 'the current key when it is ready'
$p2 = [pscustomobject]@{ execution_image_keys = [pscustomobject]@{ current = $k4; legacy = $k1 } }
Check ((Get-InUseImage $p2) -eq $k1) 'else the legacy key when that is ready'
$p3 = [pscustomobject]@{ execution_image_keys = [pscustomobject]@{ current = $k3; legacy = $null } }
Check ((Get-InUseImage $p3) -eq '') 'a retired image is not in use; none ready: empty'
$old = @(Get-OldImageKeys $k2 | Sort-Object)
Check (($old -join ',') -eq (@($k1, $k5, $k6) -join ',')) "old images: ready, not retired, not in use ($($old.Count))"
Check (@(Get-OldImageKeys '').Count -eq 0) 'nothing is old before the image in use is ready'
# A record whose layer folder is gone while the layer store is there (the Windows Sandbox feature was turned off and
# on) is a record only: not an old layer any more (2026-11-17).
$goneLayer = 'aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee'
[IO.File]::WriteAllText((Join-Path $Root "images\$k5\r.imagerecord.json"), (@{ host_build = $thisBuild; layer_id = $goneLayer } | ConvertTo-Json))
Check ((@(Get-OldImageKeys $k2 | Sort-Object) -join ',') -eq (@($k1, $k6) -join ',')) 'an image whose layer folder is gone is not old'
$layerStore = Join-Path $testArea 'no-such-store'
Check ((@(Get-OldImageKeys $k2 | Sort-Object) -join ',') -eq (@($k1, $k5, $k6) -join ',')) 'a layer store that cannot be seen counts it as before'
$layerStore = Join-Path $testArea 'layers'
New-Item -ItemType Directory -Force -Path (Join-Path $layerStore $goneLayer) | Out-Null
Check ((@(Get-OldImageKeys $k2 | Sort-Object) -join ',') -eq (@($k1, $k5, $k6) -join ',')) 'with its layer folder there it is old'
Save-ImageOrigin $plan
$o = Get-ImageOrigins
Check ($o.ContainsKey($k2) -and $o[$k2].host_image_key -eq 'sha256:host-now') 'the origin of the image in use is recorded'
$later = [pscustomobject]@{ execution_image_keys = [pscustomobject]@{ current = $k2; legacy = $null }; image_key = 'sha256:other' }
Save-ImageOrigin $later
Check ((Get-ImageOrigins)[$k2].host_image_key -eq 'sha256:host-now') 'a recorded origin is never rewritten'
# k5 was made under an earlier host key (an update), k6 has no origin.
$map = Get-ImageOrigins
$map[$k5] = [pscustomobject]@{ host_image_key = 'sha256:host-before' }
$images = [ordered]@{}; foreach ($k in $map.Keys) { $images[$k] = $map[$k] }
[IO.File]::WriteAllText($imageOriginsPath, ([ordered]@{ kind = 'wintainer.image-origins'; images = $images } | ConvertTo-Json -Depth 5))
$o = Get-ImageOrigins
Check ((Test-UpdateLeftover $k5 $plan $o) -and -not (Test-UpdateLeftover $k6 $plan $o) -and -not (Test-UpdateLeftover $k2 $plan $o)) 'an update leftover: recorded under another host key; no origin or the same key is not'
$c = Get-AutoCleanCandidates $plan @($k1, $k5, $k6)
Check ((@($c.Candidates | Sort-Object) -join ',') -eq (@($k1, $k5) -join ',') -and $c.Left -eq 1) "candidates: another build's and the update leftover; one left to a person"

# ---- Invoke-AutoClean ----
$script:cleanupCalls = 0
$script:cleanupResult = $null
$script:cleanupThrows = ''
function Invoke-Cleanup([switch]$Auto) {
    $script:cleanupCalls++
    if (-not $Auto) { throw 'not auto' }
    $script:autoCleanResult = $script:cleanupResult
    if ($script:cleanupThrows) { throw $script:cleanupThrows }
}
Set-LayerPolicy 'off' 'option'
$line = Invoke-AutoClean $plan
Check ($line -match '옛 레이어 3개' -and $line -match '그중 2개는' -and $script:cleanupCalls -eq 0 -and -not $script:autoCleanNotice) 'policy off: the old layers are named, with how many autoclean would take; nothing deleted, no notice'
# A kept VM (D-20261209-03) holds the image it was made on: that one is no old layer to delete or to tell about.
$keptDir = Join-Path $Root 'kept'
New-Item -ItemType Directory -Force -Path $keptDir | Out-Null
[IO.File]::WriteAllText((Join-Path $keptDir 'vm-dev.json'), (@{ kind = 'dbi.kept-vm'; name = 'dev'; state = 'stopped'; image_key = $k1 } | ConvertTo-Json))
$line = Invoke-AutoClean $plan
Check ($line -match '옛 레이어 2개' -and $line -match '그중 1개는' -and $script:cleanupCalls -eq 0) "an old image a kept VM was made on is not counted among the old layers ($line)"
[IO.File]::WriteAllText((Join-Path $keptDir 'vm-bad.json'), '{ not json')
Check ((Invoke-AutoClean $plan) -eq '' -and $script:cleanupCalls -eq 0) 'while a kept record cannot be read every image counts as held'
Remove-Item -LiteralPath $keptDir -Recurse -Force
Check ((Invoke-AutoClean $p3) -eq '' -and $script:cleanupCalls -eq 0) 'no image in use: nothing to say'
Set-LayerPolicy 'on' 'option'
$script:cleanupResult = [ordered]@{ deleted = @('layer-1', 'layer-2'); deferred = 0; left = 1; reason = ''; record = 'C:\r.json' }
$line = Invoke-AutoClean $plan
Check ($script:cleanupCalls -eq 1 -and $line -match '2개를 지웠습니다' -and $line -match '1개는 묶음을 바꿔' -and $script:autoCleanNotice) "policy on: deleted, the one left named, a notice ($line)"
$script:cleanupResult = [ordered]@{ deleted = @(); deferred = 0; left = 0; reason = 'vm_running'; record = '' }
$line = Invoke-AutoClean $plan
Check ($line -match '켜진 VM' -and -not $script:autoCleanNotice) 'a running VM defers it without a notice'
$script:cleanupResult = [ordered]@{ deleted = @(); deferred = 0; left = 0; reason = 'sandbox'; record = '' }
$line = Invoke-AutoClean $plan
Check ($line -notmatch '켜진 VM' -and -not $script:autoCleanNotice) "the user's Sandbox defers it quietly"
$script:cleanupResult = [ordered]@{ deleted = @(); deferred = 1; left = 0; reason = ''; record = '' }
$line = Invoke-AutoClean $plan
Check ($line -match '다음 정리' -and -not $script:autoCleanNotice) 'a refused layer waits for the next run'
$script:cleanupResult = [ordered]@{ deleted = @(); deferred = 0; left = 0; reason = ''; record = '' }
$script:cleanupThrows = 'unexpected vanish'
$line = Invoke-AutoClean $plan
Check ($line -match '멈췄습니다' -and $line -match 'unexpected vanish' -and $script:autoCleanNotice) 'a stop inside the delete is reported, never thrown'
$script:cleanupThrows = ''
# Only the image without an origin left: the broker is not even asked.
Remove-Item -LiteralPath (Join-Path $Root "images\$k1"), (Join-Path $Root "images\$k5") -Recurse -Force
$calls = $script:cleanupCalls
$line = Invoke-AutoClean $plan
Check ($script:cleanupCalls -eq $calls -and $line -match '1개는 묶음을 바꿔' -and -not $script:autoCleanNotice) 'nothing the policy may take: cleanup is not run, the image left is named'
Set-LayerPolicy 'off' 'option'
$line = Invoke-AutoClean $plan
Check ($line -match 'cleanup -Execute' -and $line -match '자동 정리 대상은 아닙니다' -and $line -notmatch 'autoclean on') 'policy off and only an image without origin: autoclean is not suggested'
Set-LayerPolicy 'on' 'option'

# ---- Get-AutoCleanHold ----
function Get-PlanAdvice($p) { 'restart first' }
$script:servicing = $false
function Test-ServicingActive { $script:servicing }
Check ($null -eq (Get-AutoCleanHold ([pscustomobject]@{ blockers = @() }) $false)) 'no hold on a quiet PC'
Check ((Get-AutoCleanHold ([pscustomobject]@{ blockers = @([pscustomobject]@{ code = 'servicing_reboot_pending' }) }) $false) -eq 'restart first') 'a restart pending holds it'
Check ((Get-AutoCleanHold ([pscustomobject]@{ blockers = @() }) $true) -match 'TiWorker') 'servicing at work (sampled before the plan) holds it'
# Wait-ServicingIdle: no TiWorker, or an idle one (what a host check leaves behind), is idle; one at work for 3 minutes is not.
$script:clock2 = [datetime]'2026-11-13T02:00:00'
function Get-Date { $script:clock2 }
function Start-Sleep([int]$Seconds) { $script:clock2 = $script:clock2.AddSeconds($Seconds) }
function Get-ServicingCpu { $null }
Check ((Wait-ServicingIdle) -and $script:clock2 -eq [datetime]'2026-11-13T02:00:00') 'no TiWorker: idle at once'
$script:cpu = @(9.13, 9.13)
$script:cpuAt = 0
function Get-ServicingCpu { $v = $script:cpu[[Math]::Min($script:cpuAt, $script:cpu.Count - 1)]; $script:cpuAt++; $v }
Check ((Wait-ServicingIdle) -and ($script:clock2 - [datetime]'2026-11-13T02:00:00').TotalSeconds -eq 15) 'a TiWorker with flat CPU time (left by a host check): idle after one 15 s sample'
$script:cpu = @(1.0, 3.0, 5.0, 5.2); $script:cpuAt = 0; $script:clock2 = [datetime]'2026-11-13T02:00:00'
Check ((Wait-ServicingIdle) -and ($script:clock2 - [datetime]'2026-11-13T02:00:00').TotalSeconds -eq 45) 'one that works, then rests: idle once it rests'
$script:cpu = @(1.0, 3.0, 5.0, 7.0, 9.0, 11.0, 13.0, 15.0, 17.0, 19.0, 21.0, 23.0, 25.0, 27.0); $script:cpuAt = 0; $script:clock2 = [datetime]'2026-11-13T02:00:00'
Check (-not (Wait-ServicingIdle) -and ($script:clock2 - [datetime]'2026-11-13T02:00:00').TotalSeconds -ge 180) 'one at work for 3 minutes: servicing'
$script:cpu = @(1.0, 3.0, $null); $script:cpuAt = 0; $script:clock2 = [datetime]'2026-11-13T02:00:00'
Check (Wait-ServicingIdle) 'one that ends: idle'
Remove-Item Function:\Get-Date, Function:\Start-Sleep

# ---- consent now ----
$Trial = $false
Check (-not (Test-TrialConsentNow)) 'no -Trial: no consent'
$Trial = $true
Check (Test-TrialConsentNow) '-Trial and no record: the install consent'
[IO.File]::WriteAllText((Join-Path $logDir 'cli.json'), '{"trial":false}')
Check (-not (Test-TrialConsentNow)) "withdrawn since (config trial off): no consent, whatever the overview passed"
$env:WINTAINER_TRIAL = '1'
Check (Test-TrialConsentNow) 'WINTAINER_TRIAL=1 decides for the shell'
$env:WINTAINER_TRIAL = ''
Remove-Item -LiteralPath (Join-Path $logDir 'cli.json')

# ---- back-off ----
$now = Get-Date
Check ($null -eq (Get-PrepareBackoff $null) -and $null -eq (Get-PrepareBackoff ([pscustomobject]@{ failures = 0; failed_at = '' }))) 'no failure: no back-off'
Check ($null -ne (Get-PrepareBackoff ([pscustomobject]@{ failures = 1; failed_at = $now.AddHours(-1).ToString('o') }))) 'one failure an hour ago: waits (2 h)'
Check ($null -eq (Get-PrepareBackoff ([pscustomobject]@{ failures = 1; failed_at = $now.AddHours(-3).ToString('o') }))) 'one failure 3 hours ago: runs'
Check ($null -ne (Get-PrepareBackoff ([pscustomobject]@{ failures = 3; failed_at = $now.AddHours(-7).ToString('o') }))) 'three failures 7 hours ago: waits (8 h)'
$until = Get-PrepareBackoff ([pscustomobject]@{ failures = 10; failed_at = $now.ToString('o') })
Check ($until -and ($until - $now).TotalHours -le 24.01 -and ($until - $now).TotalHours -ge 23.99) 'at most 24 hours'

# ---- Get-RecentQualifyFailure ----
New-Item -ItemType Directory -Force -Path $localQualifications | Out-Null
$qfile = Join-Path $localQualifications 'windows-test.json'
[IO.File]::WriteAllText($qfile, (@{ result = 'failed'; finished_at = (Get-Date).AddMinutes(-30).ToString('o') } | ConvertTo-Json))
Check ($null -ne (Get-RecentQualifyFailure)) 'a failure 30 minutes ago holds the background retry'
[IO.File]::WriteAllText($qfile, (@{ result = 'failed'; finished_at = (Get-Date).AddHours(-3).ToString('o') } | ConvertTo-Json))
Check ($null -eq (Get-RecentQualifyFailure)) 'one 3 hours ago does not'
[IO.File]::WriteAllText($qfile, (@{ result = 'passed'; finished_at = (Get-Date).ToString('o') } | ConvertTo-Json))
Check ($null -eq (Get-RecentQualifyFailure)) 'a pass does not'
Remove-Item -LiteralPath $qfile

# ---- Set-PrepareState ----
$script:prepareFailures = 2; $script:prepareFailedAt = 'then'
Set-PrepareState 'qualifying' '검증 중'
$s = Get-Content -LiteralPath $prepareStatePath -Raw -Encoding UTF8 | ConvertFrom-Json
$created = (Get-Process -Id $PID).StartTime.ToFileTimeUtc()
Check ($s.kind -eq 'wintainer.prepare-state' -and $s.phase -eq 'qualifying' -and $s.message -eq '검증 중' -and $s.notice -eq $false -and $s.pid -eq $PID -and
       [Math]::Abs([double]$s.created - [double]$created) -lt 1e7 -and $s.failures -eq 2 -and $s.failed_at -eq 'then' -and
       [IO.File]::ReadAllBytes($prepareStatePath)[0] -ne 0xEF) 'the state names this process and the failures, UTF-8 without BOM'
Check ((Get-PrepareState).failures -eq 2) 'and is read back'
Remove-Item -LiteralPath $prepareStatePath

# ---- Invoke-Prepare ----
$script:plan = $null; $script:need = $null; $script:qualifyCalls = 0; $script:qualifyThrows = ''; $script:sandboxThrows = ''; $script:recent = $null
$script:autoLine = ''; $script:autoNotice = $false; $script:autoCalls = 0; $script:bgHold = $null; $script:needDesktop = $null
function Get-Plan { $script:plan }
function Get-QualifyNeed([bool]$WantDesktop, $Plan = $null) { $script:needDesktop = $WantDesktop; $script:need }
function Assert-SandboxClear { if ($script:sandboxThrows) { throw $script:sandboxThrows } }
function Invoke-QualifyCore([switch]$FromStart) { $script:qualifyCalls++; if ($script:qualifyThrows) { throw $script:qualifyThrows } }
function Get-RecentQualifyFailure { $script:recent }
function Get-BackgroundHold { $script:bgHold }
function Invoke-AutoClean($p) { $script:autoCalls++; $script:autoCleanNotice = $script:autoNotice; return $script:autoLine }
function Wait-ServicingIdle { -not $script:servicing }
function State { Get-Content -LiteralPath $prepareStatePath -Raw -Encoding UTF8 | ConvertFrom-Json }
$okPlan = [pscustomobject]@{ blockers = @(); execution_image_keys = [pscustomobject]@{ current = $k2; legacy = $null } }
$Trial = $true; $Background = $true

$realRoot = $Root
$Root = Join-Path $testArea 'no-root-yet'
Invoke-Prepare
Check ((State).phase -eq 'waiting' -and (State).message -match '첫 run' -and $script:qualifyCalls -eq 0) 'no work folder yet: nothing is prepared in the background'
$Root = $realRoot

$script:plan = [pscustomobject]@{ blockers = @([pscustomobject]@{ code = 'servicing_reboot_pending' }); execution_image_keys = $null }
Invoke-Prepare
Check ((State).phase -eq 'waiting' -and (State).message -eq 'restart first' -and -not (State).notice -and $script:qualifyCalls -eq 0 -and $script:autoCalls -eq 0) 'a restart pending: waits, says why, no notice'

$script:plan = $okPlan; $script:need = 'environment_drift'
$Trial = $false
Invoke-Prepare
Check ((State).phase -eq 'waiting' -and (State).message -match 'config trial on' -and $script:qualifyCalls -eq 0) 'a check needed without the trial consent: waits'
Check ($script:needDesktop -eq $false) 'prepare never asks for the desktop check (that is start''s)'
$Trial = $true
$script:servicing = $true
Invoke-Prepare
Check ((State).phase -eq 'waiting' -and (State).message -match 'TiWorker' -and $script:qualifyCalls -eq 0) 'servicing at work: waits'
$script:servicing = $false
$script:bgHold = '배터리로 동작 중입니다'
Invoke-Prepare
Check ((State).phase -eq 'waiting' -and (State).message -match '배터리' -and $script:qualifyCalls -eq 0) 'in the background on battery: waits'
$Background = $false
Invoke-Prepare
Check ($script:qualifyCalls -eq 1 -and (State).phase -eq 'done') 'a person''s prepare is not held by the battery'
$Background = $true; $script:bgHold = $null
$script:recent = Get-Date
Invoke-Prepare
Check ((State).phase -eq 'waiting' -and (State).message -match '2시간' -and $script:qualifyCalls -eq 1) 'a recent failure: no background retry'
$script:recent = $null
$script:sandboxThrows = '사용자 Windows Sandbox가 실행 중입니다'
Invoke-Prepare
Check ((State).phase -eq 'waiting' -and (State).message -match 'Sandbox' -and $script:qualifyCalls -eq 1) "the user's Sandbox: waits"
$script:sandboxThrows = ''
$script:autoLine = '옛 레이어 1개(…)가 남아 있습니다.'
Invoke-Prepare
Check ($script:qualifyCalls -eq 2 -and (State).phase -eq 'done' -and (State).notice -and (State).message -match '반영했습니다' -and (State).message -match '남아 있습니다' -and
       (State).failures -eq 0 -and -not $script:prepareExit) 'needed: qualified, then the old layers named, with a notice'
$script:qualifyThrows = 'self-test failed'
Invoke-Prepare
Check ($script:qualifyCalls -eq 3 -and (State).phase -eq 'done' -and (State).notice -and (State).message -match 'self-test failed' -and $script:prepareExit -eq 1 -and
       (State).failures -eq 1 -and (State).failed_at) 'a failed check: reported with a notice, exit 1, counted'
Invoke-Prepare
Check ($script:qualifyCalls -eq 3 -and (State).phase -eq 'waiting' -and (State).message -match '1번 실패' -and (State).failures -eq 1) 'the background backs off after it'
$Background = $false
Invoke-Prepare
Check ($script:qualifyCalls -eq 4 -and (State).failures -eq 2) 'a person''s prepare tries anyway; a second failure is counted'
$script:qualifyThrows = ''
Invoke-Prepare
Check ($script:qualifyCalls -eq 5 -and (State).failures -eq 0 -and -not (State).failed_at) 'a pass clears the count'
$Background = $true
$script:need = $null; $script:autoLine = ''
$calls = $script:autoCalls
Invoke-Prepare
Check ($script:qualifyCalls -eq 5 -and (State).phase -eq 'done' -and -not (State).notice -and (State).message -eq '' -and $script:said[-1] -match '할 일이 없습니다' -and $script:autoCalls -eq $calls + 1) 'nothing to do: a quiet done'
$script:servicing = $true
$calls = $script:autoCalls
Invoke-Prepare
Check ($script:autoCalls -eq $calls) 'servicing at work: no layer delete either'
$script:servicing = $false
$script:autoLine = '옛 레이어 1개(…)가 남아 있습니다.'
Invoke-Prepare
Check (-not (State).notice -and (State).message -match '남아 있습니다') 'a reminder alone is no notice (not every 30 minutes)'
$script:autoLine = '옛 레이어 2개를 지웠습니다.'; $script:autoNotice = $true
Invoke-Prepare
Check ((State).notice -and (State).message -match '지웠습니다') 'a delete is a notice'
$script:autoNotice = $false
# The lock: another prepare, qualify, start or cleanup holds it.
$held = [IO.File]::Open((Join-Path $logDir 'qualify-lock'), 'OpenOrCreate', 'ReadWrite', 'None')
try {
    $before = (State).at; $calls = $script:autoCalls
    Invoke-Prepare
    Check ((State).at -eq $before -and $script:autoCalls -eq $calls -and $script:said[-1] -match '진행 중') 'the lock held elsewhere: prepare leaves it to that one'
    Check ($null -eq (Open-QualifyLock)) 'the lock cannot be opened twice'
    # Wait-PrepareLock gives up after its minutes (a stand-in clock).
    $script:clock = [datetime]'2026-11-13T01:00:00'
    function Get-Date { $script:clock }
    function Start-Sleep([int]$Seconds) { $script:clock = $script:clock.AddSeconds($Seconds) }
    $m = try { Wait-PrepareLock -Minutes 2; '' } catch { $_.Exception.Message }
    Check ($m -match '2 분' -and ($script:clock - [datetime]'2026-11-13T01:00:00').TotalSeconds -ge 120) "start's wait ends at its limit: $m"
    # Invoke-Qualify -FromStart waits, then looks again: a prepare that qualified leaves nothing to do.
    function Wait-PrepareLock { $script:waited = $true }
    $script:waited = $false; $script:need = $null; $calls = $script:qualifyCalls
    Invoke-Qualify -FromStart
    Check ($script:waited -and $script:qualifyCalls -eq $calls) 'start that finds the lock taken waits and does not qualify twice'
    $m = try { Invoke-Qualify; '' } catch { $_.Exception.Message }
    Check ($m -match '진행 중') 'a qualify by hand beside another still refuses'
} finally { $held.Dispose() }
Remove-Item Function:\Get-Date, Function:\Start-Sleep, Function:\Wait-PrepareLock
. ([scriptblock]::Create($ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'Wait-PrepareLock' }, $true).Extent.Text))
$lock = Wait-PrepareLock -Hold
Check ($null -ne $lock -and $null -eq (Open-QualifyLock)) 'start''s -Hold keeps the lock open for the caller'
$lock.Dispose()
$lock = Open-QualifyLock
Check ($null -ne $lock) 'free again once released'
$lock.Dispose()
} finally {
    $env:WINTAINER_TRIAL = ''
    Remove-Item -LiteralPath $testArea -Recurse -Force -ErrorAction SilentlyContinue
}
"failures: $fail"
exit $fail
