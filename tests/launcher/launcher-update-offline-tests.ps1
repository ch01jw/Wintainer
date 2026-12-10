# Offline check of the launcher's handling of a Windows cumulative update that container layers keep from installing
# (2026-11-15, I-180) and of what came with it (I-181): the update agent's log (Read-LogTail, Get-UpdateAgentOutcome),
# the block's states (Get-UpdateBlock) and its words (Get-UpdateBlockLine, Get-UpdateBlockAdvice, Get-UpdateStartNotice),
# what the layer policy covers (Test-LayerPolicyCovers), when it may yield (Get-UpdateYieldHold, Get-UpdateActivityHold,
# the yield record) and the yield itself (Invoke-UpdateYield), cleanup's yielding (Invoke-Cleanup -Yield: the policy's
# is narrower than a person's, all or nothing, never with -All), prepare's order (Invoke-Prepare), the image limit
# (Get-ImageLimitAdvice, Get-ImageLimitHold), the advice after a failed image preparation (Get-FailedBuild,
# Get-FailedBuildAdvice), the front end's words (yield, --allow-extra-image) and its rule for adding the trial consent
# (Test-ForwardAddsTrial). Functions come from the scripts' ASTs;
# dbictl, the plan, the registry and the service are stand-ins. No VM, no dbictl, nothing deleted. Files only under the
# test output folder.
$ErrorActionPreference = 'Stop'
# The text of the named functions of a script, in order. Dot-sourced by the caller at script level, so the functions
# are this test's own.
function Get-FunctionText([string]$path, [string[]]$names) {
    $tokens = $null; $errors = $null
    $ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$tokens, [ref]$errors)
    if ($errors.Count) { throw "parse errors in ${path}: $($errors[0].Message)" }
    foreach ($name in $names) {
        $f = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true)
        if (-not $f) { throw "missing $name in $path" }
        $f.Extent.Text
    }
}
$corePath = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\scripts\dbi-workspace.ps1'))
$frontPath = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\scripts\wintainer.ps1'))
foreach ($text in @(Get-FunctionText $corePath @('L', 'Get-ImageKeys', 'Get-LayerPolicy', 'Test-LayerPolicy', 'Test-LayerPolicyCovers', 'Set-LayerPolicy',
    'Read-LogTail', 'Get-UpdateAgentOutcome', 'Get-StagedCumulativeUpdate', 'Get-UpdateBlock', 'Get-UpdateBlockLine', 'Get-UpdateYieldRecord',
    'Get-UpdateYieldTime', 'Save-UpdateYieldRecord', 'Get-UpdateActivityHold', 'Get-UpdateYieldBar', 'Get-UpdateYieldWait', 'Get-UpdateYieldHold',
    'Get-UpdateBlockAdvice', 'Get-UpdateStartNotice', 'Invoke-UpdateYield', 'Get-LayerOutlook',
    'Get-FailedBuild', 'Get-FailedBuildAdvice', 'Get-ImageLimitAdvice', 'Get-ImageLimitHold', 'Invoke-Cleanup', 'Get-KeptPins', 'Test-KeptPinned', 'Get-KeptStateText', 'Invoke-Prepare', 'Open-QualifyLock',
    'Get-PrepareState', 'Set-PrepareState', 'Get-InUseImage', 'Get-OldImageKeys', 'Test-ImageLayerGone', 'Get-ImageOrigins', 'Test-UpdateLeftover'))) { . ([scriptblock]::Create($text)) }
$testArea = [IO.Path]::GetFullPath((Join-Path $(if ($env:DBI_TEST_OUTPUT) { $env:DBI_TEST_OUTPUT } else { Join-Path $PSScriptRoot '..\..\tmp\test-output' }) ('launcher-update-' + [guid]::NewGuid().ToString('N').Substring(0, 8))))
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
$layerPolicyCovers = 'update_leftovers', 'update_yield'
$updateYieldPath = Join-Path $logDir 'update-yield.json'
$prepareStatePath = Join-Path $logDir 'prepare-state.json'
$imageOriginsPath = Join-Path $logDir 'image-origins.json'
$hardBlockers = 'administrator_required', 'servicing_reboot_pending'
$profileCodes = 'profile_stale', 'unsupported_host_profile', 'environment_drift', 'file_identity_mismatch', 'ambiguous_profile'
$frontEnd = '.\wintainer.ps1'
$Trial = $false; $All = $false; $Execute = $false; $ForUpdate = $false; $Background = $false; $AllowExtraImage = $false
$ExpectLayer = $null; $ExpectStorage = $null; $ExpectRemove = $null
$layerStore = Join-Path $testArea 'layers'
New-Item -ItemType Directory -Force -Path $layerStore | Out-Null

# ---- the update agent's log ----
$old = Join-Path $testArea 'UpdateAgent.Old.log'; $new = Join-Path $testArea 'UpdateAgent.log'
$updateAgentLogs = @($old, $new)
$bom = New-Object Text.UTF8Encoding($true)
$stamp = { param([datetime]$d) $d.ToString('yyyy-MM-dd HH:mm:ss') }
$failLine = { param($t) "$t, Error                        Only one layer is supported: E_UNEXPECTED" }
$okLine = { param($t) "$t, Info                         Container Servicing successful: Layer flags 0" }
# The logs of these tests were written long ago unless a test says otherwise (Get-UpdateActivityHold reads the time).
function Add-Log([string]$path, [string[]]$lines, [datetime]$written = (Get-Date).AddHours(-3)) {
    [IO.File]::AppendAllText($path, (($lines -join "`r`n") + "`r`n"), $bom)
    (Get-Item -LiteralPath $path).LastWriteTime = $written
}
Check ((Get-UpdateAgentOutcome).Outcome -eq 'none') 'no log: no outcome'
Add-Log $old @('2026-11-12 10:13:38, Info                         UpdateAgent logging starts.', (& $failLine '2026-11-12 10:16:19'),
    '2026-11-12 10:16:19, Error                        Failed to recreate container base images: E_UNEXPECTED', (& $failLine '2026-11-12 16:20:06'))
Add-Log $new @('2026-11-13 05:09:22, Info                         UpdateAgent logging starts.', (& $failLine '2026-11-13 05:11:33'),
    'no time, Error                        Only one layer is supported: E_UNEXPECTED')
$seen = Get-UpdateAgentOutcome
Check ($seen.Outcome -eq 'layers' -and $seen.Failures -eq 3 -and $seen.At -eq [datetime]'2026-11-13 05:11:33') "the last outcome over both logs: gave up over layers, three times in a row ($($seen.Failures))"
Add-Log $new @((& $okLine '2026-11-13 13:35:24'))
$seen = Get-UpdateAgentOutcome
Check ($seen.Outcome -eq 'ok' -and $seen.Failures -eq 0) 'a later success ends the failures'
$lastFailure = (Get-Date).AddHours(-5)
Add-Log $new @((& $failLine (& $stamp $lastFailure)))
$seen = Get-UpdateAgentOutcome
Check ($seen.Outcome -eq 'layers' -and $seen.Failures -eq 1) 'a failure after a success counts from one again'
Check ((Get-UpdateAgentOutcome @((Join-Path $testArea 'missing.log'))).Outcome -eq 'none') 'a missing log counts as none'
# The log stays writable, renamable and deletable while it is read (the update agent may be at work).
$held = New-Object IO.FileStream($new, [IO.FileMode]::Open, [IO.FileAccess]::Read, ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
try {
    $renamed = "$new.rotated"
    [IO.File]::Move($new, $renamed)
    $movedWhileOpen = (Test-Path -LiteralPath $renamed) -and -not (Test-Path -LiteralPath $new)
    [IO.File]::Move($renamed, $new)
} finally { $held.Dispose() }
Check ($movedWhileOpen -and (Read-LogTail $new).Length -gt 0 -and (Read-LogTail (Join-Path $testArea 'missing.log')) -eq '') 'the log is read with a share mode that lets its writer rotate it; a missing one reads as empty'
(Get-Item -LiteralPath $new).LastWriteTime = (Get-Date).AddHours(-3)
$real = Get-StagedCumulativeUpdate
Check ($null -eq $real -or $real -match '^\d+\.\d+\.\d+\.\d+$') "the staged update of this PC reads as nothing or a version ($real)"
# Windows may be at an update: the log was written a moment ago.
(Get-Item -LiteralPath $new).LastWriteTime = (Get-Date).AddMinutes(-2)
Check ((Get-UpdateActivityHold) -match '기록을 남겼습니다') 'a log written two minutes ago: Windows may be at the update'
(Get-Item -LiteralPath $new).LastWriteTime = (Get-Date).AddHours(-3)
$quiet = Get-UpdateActivityHold
Check ($null -eq $quiet -or $quiet -match '서비싱 작업') 'logs written hours ago: nothing but a running servicing worker holds'

# A log that is held open may keep its old file time: the time of its last line counts as well.
$probe = Join-Path $testArea 'UpdateAgent.probe.log'
$updateAgentLogs = @($probe)
Add-Log $probe @("$(& $stamp (Get-Date).AddHours(-6)), Info                         UpdateAgent logging starts.", "$(& $stamp (Get-Date).AddMinutes(-3)), Info                         Servicing container base images.")
Check ((Get-UpdateActivityHold) -match '기록을 남겼습니다') 'a last line three minutes old holds although the file time is hours old'
[IO.File]::WriteAllText($probe, "$(& $stamp (Get-Date).AddHours(-6)), Info                         UpdateAgent logging starts.`r`nno time here`r`n", $bom)
(Get-Item -LiteralPath $probe).LastWriteTime = (Get-Date).AddHours(-3)
$quiet = Get-UpdateActivityHold
Check ($null -eq $quiet -or $quiet -match '서비싱 작업') 'old lines and an old file time: the log holds nothing'
$updateAgentLogs = @($old, $new)

# ---- the block's states ----
function Census([int]$sandbox, [int]$mine, [int]$other) {
    $rows = @()
    for ($i = 0; $i -lt $sandbox; $i++) { $rows += [pscustomobject]@{ id = "5a5a5a5a-0000-4000-8000-00000000000$i"; role = 'sandbox_base'; current_build = $true; state = 3; build = '26300.9974'; first_boot_actions = 1 } }
    for ($i = 0; $i -lt $mine; $i++) { $rows += [pscustomobject]@{ id = "11111111-0000-4000-8000-00000000000$i"; role = 'this_root'; current_build = $true; state = 3; build = '26300.9974'; first_boot_actions = 2 } }
    for ($i = 0; $i -lt $other; $i++) { $rows += [pscustomobject]@{ id = "0e0e0e0e-0000-4000-8000-00000000000$i"; role = 'other'; current_build = $true; state = 3; build = '26300.9974'; first_boot_actions = 2 } }
    return [pscustomobject]@{ kind = 'dbi.layer-census'; layers = $rows; other_image_limit = 2
        this_build = [pscustomobject]@{ total = $rows.Count; sandbox_base = $sandbox; this_root = $mine; other = $other } }
}
$script:staged = '26100.9974.1.23'; $script:pc = Census 1 1 1
function Get-StagedCumulativeUpdate { $script:staged }
function Get-PcLayers { $script:pc }
$b = Get-UpdateBlock
Check ($b.State -eq 'blocked' -and $b.Target -eq '26100.9974.1.23' -and $b.Total -eq 3 -and $b.Mine -eq 1 -and $b.Sandbox -eq 1 -and $b.Others -eq 1 -and $b.Known) 'a staged update, the failure in the log and three layers: blocked, with the layers by owner'
$script:pc = Census 1 0 0
Check ((Get-UpdateBlock).State -eq 'cleared') 'the same with one layer left: cleared'
$script:pc = $null
$b = Get-UpdateBlock
Check ($b.State -eq 'blocked' -and -not $b.Known -and $b.Mine -eq 0) 'the layers unreadable: still blocked, and nothing counted as this work folder''s'
$script:staged = $null; $script:pc = Census 1 1 1
Check ($null -eq (Get-UpdateBlock)) 'no staged update: no block, whatever the log and the layers say'
$script:staged = '26100.9974.1.23'
Add-Log $new @((& $okLine (& $stamp (Get-Date).AddHours(-4))))
Check ((Get-UpdateBlock).State -eq 'suspected') 'a staged update and two or more layers without the failure in the log: suspected'
$script:pc = Census 1 0 0
Check ($null -eq (Get-UpdateBlock)) 'a staged update, no failure logged and one layer: nothing to say'
$lastFailure = (Get-Date).AddHours(-3.5)
Add-Log $new @((& $failLine (& $stamp $lastFailure)))
$script:pc = Census 1 1 2
$blocked = Get-UpdateBlock
$line = Get-UpdateBlockLine $blocked
Check ($line -match '26100\.9974\.1\.23' -and $line -match '0x8000ffff' -and $line -match '지금 4개' -and $line -match 'Wintainer 이미지 1' -and $line -match '그 밖 2' -and $line -match ('{0:MM-dd HH:mm}' -f $lastFailure)) 'the blocked line names the update, the error, the last failure and the layers by owner'
$script:pc = $null
Check ((Get-UpdateBlockLine (Get-UpdateBlock)) -match '확인하지 못했습니다') 'unreadable layers are said as such, not as zero'
$script:pc = Census 1 0 0
$clearedLine = Get-UpdateBlockLine (Get-UpdateBlock)
Check ($clearedLine -match '다시 시도' -and $clearedLine -match '통과할 것으로 보입니다' -and $clearedLine -match '확인 전') 'the cleared line says how to make Windows try again, and that passing is expected, not yet seen'

# ---- what the policy covers, and the advice ----
function Get-BackgroundHold { $script:earlyHold }
$script:earlyHold = $null
# $blocked: other layers stay in the way whatever this work folder does. $mineOnly: its image alone is in the way.
$script:pc = Census 1 1 0
$mineOnly = Get-UpdateBlock
Check (-not (Test-LayerPolicyCovers 'update_yield')) 'no policy: yielding is not covered'
$adv = Get-UpdateBlockAdvice $mineOnly
Check ($adv -match 'wintainer yield -Execute' -and $adv -match '확인을 받은 뒤' -and $adv -match 'config autoclean on' -and $adv -notmatch '여기서 지울 수 없습니다' -and $adv -match 'Windows Sandbox 기능과 그 기본 레이어는 그대로') 'policy off, ours alone in the way: the command, the policy hint, and what to leave alone'
$adv = Get-UpdateBlockAdvice $blocked
Check ($adv -match '이 작업 폴더의 이미지만 치워서는 풀리지 않습니다' -and $adv -match '3개 남습니다' -and $adv -notmatch '확인을 받은 뒤 치웁니다' -and $adv -notmatch 'config autoclean on') 'other layers in the way too: no yield is advised (it would only cost the image in use)'
Check ($adv -match '2개는 여기서 지울 수 없습니다' -and $adv -match '직접 지우지는 마세요' -and $adv -match 'Windows Sandbox 기능과 그 기본 레이어는 그대로') 'and the layers that are not ours are named, with what not to do'
$script:pc = Census 0 1 1
Check ((Get-UpdateBlockAdvice (Get-UpdateBlock)) -notmatch '여기서 지울 수 없습니다') 'one other layer may stay when ours going leaves it alone'
$script:pc = Census 2 1 0
$adv = Get-UpdateBlockAdvice (Get-UpdateBlock)
Check ($adv -match '풀리지 않습니다' -and $adv -match 'Windows Sandbox 기본 레이어가 2개' -and $adv -notmatch '여기서 지울 수 없습니다') 'two layers of the Sandbox base''s kind: said as that, with no yield advised and nothing of another work folder named'
[IO.File]::WriteAllText($layerPolicyPath, '{"kind":"wintainer.layer-policy","auto_clean":true,"trial_builds":true,"by":"option"}')
Check ((Test-LayerPolicy) -and -not (Test-LayerPolicyCovers 'update_yield')) 'a policy from before 2026-11-15 covers the leftovers only'
Check ((Get-UpdateBlockAdvice $mineOnly) -match '한 번 더') 'and the advice says to turn it on once more'
Set-LayerPolicy 'on' 'option' $true
Check ((Test-LayerPolicyCovers 'update_yield') -and (Test-LayerPolicyCovers 'update_leftovers') -and -not (Test-LayerPolicyCovers 'failed_builds')) 'a policy turned on now covers the leftovers and the yield, nothing else'
Check (@($script:said | Where-Object { $_ -match '0x8000ffff' -and $_ -match '지금 쓰는 이미지도' -and $_ -match '수 분' -and $_ -match '두 번까지만' }).Count -eq 1) 'turning it on says that the image in use may go for an update, what that costs and its limits'
Check ((Get-UpdateBlockAdvice $mineOnly) -match '스스로 치웁니다') 'covered and blocked: said to happen by itself'
Check ((Get-UpdateBlockAdvice $mineOnly 'the reason') -match '지금은 스스로 치우지 않습니다: the reason') 'covered but held: said with the reason, and the command'
Check ((Get-UpdateBlockAdvice $blocked) -notmatch '스스로 치웁니다') 'covered, but other layers stay in the way: nothing is promised'
$notice = Get-UpdateStartNotice $mineOnly
Check ($notice -match 'VM이 켜져 있는 동안' -and $notice -match '스스로 치웁니다') 'run, policy on: the update stays blocked while VMs run, and the images go by themselves after'
$stale = $mineOnly.PSObject.Copy(); $stale.FailedAt = (Get-Date).AddDays(-8)
$notice = Get-UpdateStartNotice $stale
Check ($notice -match '지금은 스스로 치우지 않습니다' -and $notice -match '일주일보다 오래' -and $notice -notmatch '스스로 치웁니다') 'run does not promise a yield the policy will not make (a failure more than a week old)'
Set-LayerPolicy 'off' 'option'
Check (-not (Test-LayerPolicyCovers 'update_yield') -and @((Get-LayerPolicy).covers).Count -eq 0) 'off covers nothing'
$notice = Get-UpdateStartNotice $mineOnly
Check ($notice -match 'VM이 켜져 있는 동안' -and $notice -match 'wintainer yield -Execute') 'run says the update stays blocked while VMs run, and what to do after'
$notice = Get-UpdateStartNotice $blocked
Check ($notice -match '풀리지 않습니다' -and $notice -notmatch 'VM이 켜져 있는 동안') 'with other layers in the way run does not say that stopping the VMs helps'
$script:pc = Census 1 0 0
Check ((Get-UpdateStartNotice (Get-UpdateBlock)) -match '또 막힙니다') 'run says a new image would block a cleared update again'

# ---- when the policy may yield ----
function Get-UpdateActivityHold([int]$Minutes = 10) { $script:activityHold }
$script:activityHold = $null
$script:pc = Census 1 1 0
$one = Get-UpdateBlock
Check ($null -eq (Get-UpdateYieldHold $one)) 'our image and the Sandbox base, nothing else in the way: the policy may yield'
$script:pc = Census 1 1 1
Check ((Get-UpdateYieldHold (Get-UpdateBlock)) -match '2개 남아') 'another work folder''s layer would keep the update blocked: no yield'
$script:earlyHold = 'the PC just started'
Check ((Get-UpdateYieldHold $one) -eq 'the PC just started' -and $null -eq (Get-UpdateYieldBar $one) -and (Get-UpdateYieldWait) -eq 'the PC just started') 'within 15 minutes of a boot, or on battery: no yield - a wait, not a lasting reason'
$script:earlyHold = $null; $script:activityHold = 'Windows is at it'
Check ((Get-UpdateYieldHold $one) -eq 'Windows is at it') 'while Windows may be at the update: no yield'
$script:activityHold = $null
$stale = $one.PSObject.Copy(); $stale.FailedAt = (Get-Date).AddDays(-8)
Check ((Get-UpdateYieldBar $stale) -match '일주일보다 오래') 'a failure more than a week old (updates paused, or given up): no yield for it'
$stale.FailedAt = $null
Check ((Get-UpdateYieldBar $stale) -match '일주일보다 오래') 'nor without a failure time'
Save-UpdateYieldRecord '26100.9974.1.23'
Check ((Get-UpdateYieldRecord).count -eq 1 -and (Get-UpdateYieldHold $one) -match '새 설치 실패 기록이 없습니다') 'after a yield: not again before the update agent logs a new failure'
Check (-not (Test-Path -LiteralPath "$updateYieldPath.tmp")) 'the record goes through a temporary file that does not stay'
$before = Get-UpdateYieldRecord
Start-Sleep -Milliseconds 30
Save-UpdateYieldRecord '26100.9974.1.23' -Touch
$after = Get-UpdateYieldRecord
Check ($after.count -eq 1 -and (Get-UpdateYieldTime $after) -gt (Get-UpdateYieldTime $before)) 'a touch moves the time of the yield on record (to the end of its deletes) and not its count'
Save-UpdateYieldRecord '26100.9999.9.9' -Touch
Check ((Get-UpdateYieldRecord).target -eq '26100.9974.1.23' -and (Get-UpdateYieldRecord).count -eq 1) 'and writes nothing for another update'
$later = $one.PSObject.Copy(); $later.FailedAt = (Get-Date).AddMinutes(5)
Check ($null -eq (Get-UpdateYieldHold $later)) 'a failure logged after the yield: it may yield once more'
Save-UpdateYieldRecord '26100.9974.1.23'
$later.FailedAt = (Get-Date).AddMinutes(10)
Check ((Get-UpdateYieldRecord).count -eq 2 -and (Get-UpdateYieldHold $later) -match '이미 두 번') 'twice for one update is the end: a person looks'
$other = $one.PSObject.Copy(); $other.Target = '26100.9999.1.1'
Check ($null -eq (Get-UpdateYieldHold $other)) 'another update starts its own count'
Save-UpdateYieldRecord '26100.9999.1.1'
Check ((Get-UpdateYieldRecord).count -eq 1 -and (Get-UpdateYieldRecord).target -eq '26100.9999.1.1') 'and its record replaces the old one'
# The time of the last yield, however the JSON reader hands it back (PowerShell 7 makes it a date).
$asText = Get-UpdateYieldTime ([pscustomobject]@{ last_at = '2026-11-15T10:00:00.0000000+09:00' })
$asDate = Get-UpdateYieldTime ([pscustomobject]@{ last_at = [datetime]::new(2026, 11, 15, 1, 0, 0, [DateTimeKind]::Utc) })
Check ($asText -eq $asDate -and $asText.Kind -eq 'Local' -and $null -eq (Get-UpdateYieldTime ([pscustomobject]@{ last_at = 'soon' })) -and $null -eq (Get-UpdateYieldTime $null)) 'the last yield reads the same from text and from a date; garbage reads as unknown'
# A record that is there but cannot be read is not "no yield yet".
[IO.File]::WriteAllText($updateYieldPath, '{"kind":"wintainer.update-yield","target":"26100.9974.1.23","cou')
Check ((Get-UpdateYieldRecord).unreadable -and (Get-UpdateYieldBar $one) -match '기록을 읽지 못했습니다') 'a record cut short reads as unreadable and holds the policy'
$threw = $false; try { Save-UpdateYieldRecord '26100.9974.1.23' } catch { $threw = $true }
Check ($threw -and -not (Test-Path -LiteralPath "$updateYieldPath.tmp")) 'and no new record is written over it'
[IO.File]::WriteAllText($updateYieldPath, '{"kind":"something-else","target":"x","count":1}')
Check ([bool](Get-UpdateYieldRecord).unreadable) 'a file that is not such a record reads as unreadable too'
Remove-Item -LiteralPath $updateYieldPath
Check ($null -eq (Get-UpdateYieldRecord)) 'no file: no yield yet'

# ---- the policy's yield ----
$script:cleanupCalls = @()
# What the cleanup stand-in does when it deletes: the yield goes on record first, under the update Invoke-UpdateYield
# named (Invoke-Cleanup itself does that before its first delete).
$deleted = { Save-UpdateYieldRecord $script:updateYieldTarget; $script:autoCleanResult = [ordered]@{ deleted = @('layer-1'); deferred = 0; left = 0; unlisted = 0; reason = ''; record = 'cleanup.json'; trial_needed = $false; trial_reason = '' }; $script:pc = Census 1 0 0 }
# ... and when it deletes nothing: the reason, and what it left.
$none = { param([string]$reason, [int]$deferred = 0, [int]$left = 0, [int]$unlisted = 0, [string]$trial = '') $script:autoCleanResult = [ordered]@{ deleted = @(); deferred = $deferred; left = $left; unlisted = $unlisted; reason = $reason; record = ''; trial_needed = [bool]$trial; trial_reason = $trial } }
$script:cleanupOutcome = $deleted
function Invoke-Cleanup([switch]$Auto, [switch]$Yield) { $script:cleanupCalls += "auto=$([bool]$Auto) yield=$([bool]$Yield) target=$script:updateYieldTarget"; & $script:cleanupOutcome }
$script:pc = Census 1 1 0
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check (-not $script:cleanupCalls.Count -and $script:autoCleanNotice -and $m -match 'wintainer yield -Execute' -and -not $script:updateYielded) 'policy off: nothing is deleted, the person is told (shown in the overview)'
Set-LayerPolicy 'on' 'option' $true
$script:pc = Census 1 0 2
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check (-not $script:cleanupCalls.Count -and $m -match '지울 수 없습니다') 'covered, but none of the layers is this work folder''s: nothing is deleted'
$script:pc = Census 1 1 1
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check (-not $script:cleanupCalls.Count -and $script:autoCleanNotice -and $m -match '풀리지 않습니다' -and $m -match '2개 남습니다' -and $m -notmatch '스스로 치웁니다') 'covered, but deleting ours would not unblock the update: nothing is deleted and no yield is advised'
$script:pc = Census 1 1 0
$suspected = Get-UpdateBlock; $suspected.State = 'suspected'
$m = Invoke-UpdateYield $suspected
Check (-not $script:cleanupCalls.Count -and $m -match '실패 기록이 아직 없어') 'covered, but the failure is not in the log: nothing is deleted by itself'
$cleared = Get-UpdateBlock; $cleared.State = 'cleared'
$m = Invoke-UpdateYield $cleared
Check (-not $script:cleanupCalls.Count -and -not $script:autoCleanNotice) 'cleared: nothing to do and nothing to show'
$script:earlyHold = 'PC가 켜진 지 15분이 지나지 않았습니다.'
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check (-not $script:cleanupCalls.Count -and $m -match '15분' -and -not $script:autoCleanNotice) 'right after a boot nothing is deleted, and a wait that passes by itself is not shown in the overview'
$script:earlyHold = $null
$stale = Get-UpdateBlock; $stale.FailedAt = (Get-Date).AddDays(-8)
$m = Invoke-UpdateYield $stale
Check (-not $script:cleanupCalls.Count -and $m -match '일주일보다 오래' -and $script:autoCleanNotice) 'a failure more than a week old: nothing is deleted for it, and the person is told'
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check ($script:cleanupCalls.Count -eq 1 -and $script:cleanupCalls[0] -eq 'auto=True yield=True target=26100.9974.1.23' -and $script:updateYielded -and -not $script:updateYieldTarget) 'covered, blocked, ours alone in the way, a quiet moment: cleanup runs once, as the policy, yielding to the update named'
Check ($script:autoCleanNotice -and $m -match '1개를 치웠습니다' -and $m -match 'cleanup\.json' -and $m -match '다시 시도' -and -not $script:updateYieldFailed) 'the result names what was deleted, its record and how to make Windows try again'
Check (-not @($script:said | Where-Object { $_ -match '개를 치웁니다' }).Count) 'nothing is announced before the cleanup has looked at the VMs'
Check ((Get-UpdateYieldRecord).count -eq 1 -and (Get-UpdateYieldRecord).target -eq '26100.9974.1.23') 'and the yield is on record'
$script:cleanupCalls = @(); $script:pc = Census 1 1 0
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check (-not $script:cleanupCalls.Count -and $m -match '새 설치 실패 기록이 없습니다') 'the image came back and no new failure was logged (updates paused): it is not deleted again'
Remove-Item -LiteralPath $updateYieldPath
$script:cleanupOutcome = { & $none 'vm_running' }
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check ($m -match 'VM을 모두 끈 뒤' -and -not $script:autoCleanNotice -and -not $script:updateYielded -and -not (Test-Path -LiteralPath $updateYieldPath)) 'running VMs: waits, says so without a notice every 30 minutes, and records no yield'
$script:cleanupOutcome = { & $none 'state_unreadable' }
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check ($m -match '읽지 못해 이번에는 스스로 치우지 않았습니다' -and -not $script:autoCleanNotice) 'the plan or the layer list unreadable: waits for the next check'
$script:cleanupOutcome = { & $none 'not_all_deletable' 0 2 }
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check ($m -match '스스로 치우지 않았습니다' -and $m -match '스스로 지우지 않는 이미지 2개' -and $m -match 'wintainer yield -Execute' -and $script:autoCleanNotice) 'an interrupted, failed or unrecorded image of ours in the way: nothing is deleted, a person is asked'
$script:cleanupOutcome = { & $none 'not_all_deletable' 1 0 0 'policy' }
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check ($m -match 'config autoclean on --trial' -and $m -notmatch 'config trial on') 'a trial build without the consent in the policy: said with how to give it'
$script:cleanupOutcome = { & $none 'not_all_deletable' 1 0 0 'command' }
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check ($m -match 'config trial on' -and $m -notmatch 'autoclean on --trial') 'a trial build with the trial consent off: said as that, not as the policy''s'
$script:cleanupOutcome = { & $none 'not_all_deletable' 0 0 1 }
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check ($m -match '레이어 1개가 지울 수 있는 목록에 없어' -and $m -match "'wintainer cleanup'" -and $m -notmatch 'yield -Execute') 'a layer of ours that cannot be deleted here (registered, its folder gone): nothing is deleted and no yield is advised'
$script:cleanupOutcome = { & $none 'not_all_deletable' 1 }
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check ($m -match '1개를 지금은 지울 수 없습니다') 'a layer the service refuses: nothing is deleted'
$script:cleanupOutcome = { Save-UpdateYieldRecord $script:updateYieldTarget; $script:autoCleanResult = [ordered]@{ deleted = @('layer-1'); deferred = 1; left = 0; unlisted = 0; reason = ''; record = 'c.json'; trial_needed = $false; trial_reason = '' } }
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check ($m -match '1개를 치웠습니다' -and $m -match '1개는 치우는 도중' -and $script:autoCleanNotice) 'Windows started on the update midway: what went and what was left are both said'
Remove-Item -LiteralPath $updateYieldPath
$script:cleanupOutcome = { & $none '' 2 }
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check ($m -match '2개는 치우는 도중' -and -not $script:autoCleanNotice -and -not $script:updateYielded) 'Windows started on the update before the first delete: nothing went, and that is a wait'
$script:cleanupOutcome = { throw 'the service said no' }
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check ($m -match '멈췄습니다' -and $m -match 'the service said no' -and $script:autoCleanNotice -and $script:updateYieldFailed -and -not $script:updateYieldTarget) 'a stopped delete is reported as a failure, not swallowed'
# A record that is there but cannot be read is never "no yield yet": the policy holds, and stays on.
$script:cleanupOutcome = $deleted; $script:pc = Census 1 1 0; $script:cleanupCalls = @()
[IO.File]::WriteAllText($updateYieldPath, '{"kind":"wintainer.update-yield","target":"26100.9974.1.23","cou')
$m = Invoke-UpdateYield (Get-UpdateBlock)
Check (-not $script:cleanupCalls.Count -and $m -match '기록을 읽지 못했습니다' -and (Test-LayerPolicy) -and $script:autoCleanNotice) 'a yield record that cannot be read holds the policy: nothing is deleted'
Remove-Item -LiteralPath $updateYieldPath

# ---- prepare: the order while such an update waits ----
function Wait-ServicingIdle([int]$Seconds = 180) { -not $script:servicingBusy }
function Get-Plan { [pscustomobject]@{ blockers = @(); execution_image_keys = [pscustomobject]@{ current = $null; legacy = $null } } }
function Get-PlanAdvice($plan) { 'advice' }
function Get-AutoCleanHold($plan, [bool]$servicing) { 'held for the test' }
function Test-TrialConsentNow { $false }
$script:qualifyAsked = 0
function Get-QualifyNeed([bool]$WantDesktop, $Plan = $null) { $script:qualifyAsked++; 'profile_stale' }
$script:autoCleanAsked = 0
function Invoke-AutoClean($plan) { $script:autoCleanAsked++; $script:autoCleanNotice = $false; '' }
$script:servicingBusy = $false; $script:cleanupCalls = @(); $script:cleanupOutcome = $deleted; $script:pc = Census 1 1 0
Invoke-Prepare
$state = Get-Content -LiteralPath $prepareStatePath -Raw -Encoding UTF8 | ConvertFrom-Json
Check ($script:qualifyAsked -eq 0 -and $script:cleanupCalls.Count -eq 1 -and $state.phase -eq 'done' -and $state.notice -eq $true -and $state.message -match '치웠습니다') 'prepare yields first and does not qualify (no new layer for the build the update replaces)'
Check ($script:prepareExit -eq 0) 'and that is not a failed check'
Remove-Item -LiteralPath $updateYieldPath
$script:pc = Census 1 1 0; $script:cleanupCalls = @(); $script:cleanupOutcome = { throw 'safety stop' }
Invoke-Prepare
Check ($script:prepareExit -eq 1 -and (Get-Content -LiteralPath $prepareStatePath -Raw -Encoding UTF8 | ConvertFrom-Json).message -match 'safety stop') 'a yield that stopped makes prepare a failed run'
$script:cleanupOutcome = $deleted; $script:pc = Census 1 1 0; $script:servicingBusy = $true; $script:cleanupCalls = @()
Invoke-Prepare
$state = Get-Content -LiteralPath $prepareStatePath -Raw -Encoding UTF8 | ConvertFrom-Json
Check ($script:cleanupCalls.Count -eq 0 -and $script:qualifyAsked -eq 0 -and $state.message -match 'TiWorker' -and $state.notice -eq $false -and $script:prepareExit -eq 0) 'while Windows installs something, prepare neither deletes nor qualifies'
$script:servicingBusy = $false
# The layers an earlier update left go first, with the plain policy.
$kNow = '1' * 64; $kOld = '2' * 64
foreach ($k in $kNow, $kOld) { New-Item -ItemType Directory -Force -Path (Join-Path $Root "images\$k") | Out-Null; [IO.File]::WriteAllText((Join-Path $Root "images\$k\ready.json"), '{}') }
function Get-Plan { [pscustomobject]@{ blockers = @(); execution_image_keys = [pscustomobject]@{ current = $kNow; legacy = $null } } }
$script:pc = Census 1 2 0; $script:autoCleanAsked = 0; $script:cleanupCalls = @()
Invoke-Prepare
Check ($script:autoCleanAsked -eq 1 -and $script:cleanupCalls.Count -eq 1 -and $script:qualifyAsked -eq 0) 'old layers of this work folder go first (the plain policy), then the yield'
Remove-Item -LiteralPath $updateYieldPath
$script:activityHold = 'Windows is at it'; $script:autoCleanAsked = 0; $script:cleanupCalls = @(); $script:pc = Census 1 2 0
Invoke-Prepare
Check ($script:autoCleanAsked -eq 0 -and $script:cleanupCalls.Count -eq 0) 'while Windows may be at the update neither runs'
$script:activityHold = $null
Remove-Item -LiteralPath (Join-Path $Root 'images') -Recurse -Force; New-Item -ItemType Directory -Force -Path (Join-Path $Root 'images') | Out-Null
# Cleared a moment ago: Windows is expected to try again soon, so no new layer is made.
$script:pc = Census 1 0 0; $script:cleanupCalls = @()
Invoke-Prepare
Check ($script:qualifyAsked -eq 0 -and (Get-Content -LiteralPath $prepareStatePath -Raw -Encoding UTF8 | ConvertFrom-Json).notice -eq $false) 'cleared since less than a week: prepare waits for Windows and makes no new layer'
# Suspected (no failure in the log), or cleared long ago: said, and prepare goes on.
Add-Log $new @((& $okLine (& $stamp (Get-Date).AddHours(-2))))
$script:pc = Census 1 1 1
Invoke-Prepare
Check ($script:qualifyAsked -eq 1) 'suspected: prepare goes on to its usual check'
[IO.File]::WriteAllText($new, '', $bom); [IO.File]::WriteAllText($old, '', $bom)
Add-Log $new @((& $failLine (& $stamp (Get-Date).AddDays(-30))))
$script:pc = Census 1 0 0
Invoke-Prepare
Check ($script:qualifyAsked -eq 2) 'cleared a month ago: the wait is over and prepare goes on'
$script:staged = $null
Invoke-Prepare
Check ($script:qualifyAsked -eq 3) 'without a waiting update prepare goes on to its usual check'
$script:staged = '26100.9974.1.23'
# Blocked, but by a failure a month old (updates paused, or that update given up): no yield, and prepare goes on.
$script:pc = Census 1 1 0
Invoke-Prepare
Check ($script:qualifyAsked -eq 4 -and $script:cleanupCalls.Count -eq 0) 'blocked by a failure a month old: nothing is deleted for it and prepare goes on to its usual check'
Add-Log $new @((& $failLine (& $stamp (Get-Date).AddHours(-3.2))))
# A reason that lasts is shown by the overview once, not at every check.
Save-UpdateYieldRecord '26100.9974.1.23'; Save-UpdateYieldRecord '26100.9974.1.23'
$script:pc = Census 1 1 0; $script:cleanupCalls = @()
Invoke-Prepare
$first = Get-Content -LiteralPath $prepareStatePath -Raw -Encoding UTF8 | ConvertFrom-Json
Invoke-Prepare
$second = Get-Content -LiteralPath $prepareStatePath -Raw -Encoding UTF8 | ConvertFrom-Json
Check ($first.message -match '이미 두 번' -and $first.notice -eq $true -and $second.message -eq $first.message -and $second.notice -eq $false -and $script:cleanupCalls.Count -eq 0) 'a reason that lasts (yielded twice already) is shown once; the same words at the next check are no news'
Remove-Item -LiteralPath $updateYieldPath

# ---- the image limit ----
$limit = Get-ImageLimitAdvice (Census 1 0 3)
Check ($limit -match '이미 3개' -and $limit -match '0e0e0e0e' -and $limit -match '--allow-extra-image' -and $limit -match 'wintainer images' -and $limit -match '직접 지우지는 마세요') 'at the image limit: how many, which, the two ways on, and what not to do'
# The check's VM prepares a layer when none of this build is ours, or when the image the plan names is not ready here.
$script:pc = Census 1 0 2
Check ((Get-ImageLimitHold) -match '이미 2개') 'a check that would prepare this work folder''s first image beside two others waits'
$script:pc = Census 1 1 2
Check ((Get-ImageLimitHold) -match '이미 2개') 'so does one in a folder whose own layer is not the image the plan needs (a changed package, an interrupted image)'
$unsettled = [pscustomobject]@{ blockers = @([pscustomobject]@{ code = 'environment_drift' }); execution_image_keys = $null }
Check ((Get-ImageLimitHold $unsettled) -match '이미 2개') 'so does one whose plan still waits for this PC''s profile (it names no image yet; the check that settles it prepares one)'
New-Item -ItemType Directory -Force -Path (Join-Path $Root "images\$kNow") | Out-Null
[IO.File]::WriteAllText((Join-Path $Root "images\$kNow\ready.json"), '{}')
Check ($null -eq (Get-ImageLimitHold) -and $null -eq (Get-ImageLimitHold (Get-Plan))) 'not when the image the plan needs is ready here'
Remove-Item -LiteralPath (Join-Path $Root "images\$kNow") -Recurse -Force
$script:pc = Census 1 0 1
Check ($null -eq (Get-ImageLimitHold)) 'nor beside one other layer'
$script:pc = Census 1 0 2; $AllowExtraImage = $true
Check ($null -eq (Get-ImageLimitHold)) 'nor when the person allowed one more'
$AllowExtraImage = $false; $script:pc = $null
Check ($null -eq (Get-ImageLimitHold)) 'nor when the layers cannot be counted (dbictl decides then)'

# ---- cleanup's yielding ----
foreach ($text in @(Get-FunctionText $corePath @('Invoke-Cleanup'))) { . ([scriptblock]::Create($text)) }
$kCur = '1' * 64; $kOld = '2' * 64; $kOther = '3' * 64; $kHalf = '4' * 64; $kGone = '5' * 64; $kPlain = '6' * 64
$allImages = @(
    [pscustomobject]@{ Key = $kCur; Layer = 'layer-current'; Build = 'now'; State = 'current'; Marker = ''; Error = '' },
    [pscustomobject]@{ Key = $kOld; Layer = 'layer-old'; Build = 'now'; State = 'superseded'; Marker = ''; Error = '' },
    [pscustomobject]@{ Key = $kOther; Layer = 'layer-other-build'; Build = 'before'; State = 'other_build'; Marker = ''; Error = '' },
    [pscustomobject]@{ Key = $kHalf; Layer = 'layer-half'; Build = 'now'; State = 'incomplete'; Marker = ''; Error = '' },
    [pscustomobject]@{ Key = $kGone; Layer = 'layer-gone'; Build = 'before'; State = 'retired'; Marker = 'deleted'; Error = '' },
    [pscustomobject]@{ Key = $kPlain; Layer = 'layer-no-origin'; Build = 'now'; State = 'superseded'; Marker = ''; Error = '' })
$script:images = $allImages
function Get-ImageKeys { @($script:images | ForEach-Object Key) }
function Get-Images([string]$build, [string]$inUse) { $script:images }
function Get-Workspaces { return , @() }
function Get-StaleWorkspaces { return , @() }
function Get-Plan { [pscustomobject]@{ image_key = 'host-now'; execution_image_keys = [pscustomobject]@{ current = $kCur; legacy = $null } } }
function Get-InUseImage($plan) { $kCur }
function Get-OldImageKeys([string]$inUse) { @($script:images | Where-Object { $_.State -in 'superseded', 'other_build' } | ForEach-Object Key) }
# Only $kOld has a recorded origin from before an update; $kPlain has none.
function Get-ImageOrigins { @{ $kOld = [pscustomobject]@{ host_image_key = 'host-before' } } }
function Assert-NoUserSandbox { }
function Get-LayerFolders { @($script:layerFolders) }
$script:entriesCalls = 0; $script:entriesFailAt = 0
function Get-ServiceEntries {
    $script:entriesCalls++
    if ($script:entriesFailAt -and $script:entriesCalls -ge $script:entriesFailAt) { throw 'the service state cannot be read' }
    @($script:layerFolders | ForEach-Object { [pscustomobject]@{ collection = 'PersistedStorages'; id = "storage-of-$_"; parent = $_; client = '31' } })
}
$script:retired = @(); $script:refuse = @(); $script:observed = $true; $script:recordAtDelete = @()
function Invoke-Dbictl([string[]]$arguments, [switch]$NoBrokerRestart) {
    $key = $arguments[[Array]::IndexOf($arguments, '--image-key') + 1]
    $row = $script:images | Where-Object { $_.Key -eq $key }
    if ($arguments -contains 'image-retire' -and $arguments -contains '--dry-run') {
        $json = [pscustomobject]@{ ok = $true; result = [pscustomobject]@{ dry_run = $true; delete_observed_on_this_build = $script:observed
            target = [pscustomobject]@{ layer_id = $row.Layer; claims = @([pscustomobject]@{ id = "storage-of-$($row.Layer)" }) }
            assessment = [pscustomobject]@{ present = $true; refusals = @($(if ($row.Layer -in $script:refuse) { 'retire_layer_has_children' })); unclaimed = @(); rebuilt_by_service = @() } } }
        return [pscustomobject]@{ Code = 0; Text = '{}'; Json = $json }
    }
    if ($arguments -contains 'image-retire' -and $arguments -contains '--confirm-delete-image') {
        # Whether the yield was on record when this delete was asked for.
        $script:recordAtDelete += [bool](Test-Path -LiteralPath $updateYieldPath)
        $script:retired += $row.Layer
        $script:layerFolders = @($script:layerFolders | Where-Object { $_ -ne $row.Layer })
        return [pscustomobject]@{ Code = 0; Text = '{}'; Json = [pscustomobject]@{ ok = $true; result = [pscustomobject]@{ outcome = 'deleted'; compute_systems_vanished = @() } } }
    }
    return [pscustomobject]@{ Code = 0; Text = '{}'; Json = [pscustomobject]@{ ok = $true } }
}
# The census as cleanup sees it: this work folder's layers are those its images name and the service still has; beside
# them the Sandbox base and another work folder's layer. $extra: more layers counted as this work folder's.
function PcOf([string[]]$extra = @()) {
    $mine = @(@($script:layerFolders | Where-Object { $_ -notin 'sandbox-base', 'someone-elses' }) + $extra)
    $rows = @([pscustomobject]@{ id = 'sandbox-base'; role = 'sandbox_base'; current_build = $true; state = 3; build = '26300.9974'; first_boot_actions = 1 })
    foreach ($m in $mine) { $rows += [pscustomobject]@{ id = $m; role = 'this_root'; current_build = $true; state = 3; build = '26300.9974'; first_boot_actions = 2 } }
    $rows += [pscustomobject]@{ id = 'someone-elses'; role = 'other'; current_build = $true; state = 3; build = '26300.9974'; first_boot_actions = 2 }
    return [pscustomobject]@{ kind = 'dbi.layer-census'; layers = $rows; other_image_limit = 2
        this_build = [pscustomobject]@{ total = $rows.Count; sandbox_base = 1; this_root = $mine.Count; other = 1 } }
}
$resetLayers = { $script:retired = @(); $script:recordAtDelete = @(); $script:entriesCalls = 0; $script:layerFolders = @(@($script:images | Where-Object { $_.State -ne 'retired' } | ForEach-Object Layer) + 'sandbox-base' + 'someone-elses'); $script:pc = PcOf }
& $resetLayers
# A person's yield: every image whose layer is here, shown first.
$shown = (Invoke-Cleanup -Yield 6>&1 | Out-String)
Check ($shown -match '지울 레이어 5개' -and $shown -match '지금 쓰는 것도' -and -not $script:retired.Count) 'a person''s yield lists five layers to delete (the one in use, old ones, the half-made one) and deletes nothing yet'
Check ($shown -match '컨테이너 레이어 7개' -and $shown -match '그 밖 1' -and $shown -match 'Wintainer 방식') 'and shows the whole PC: the layers by owner, the other one as probably another work folder''s'
Check ($shown -match '주의: 이 작업 폴더의 이미지를 모두 치워도 레이어가 2개 남아') 'and warns that this would not unblock the update while another layer stays beside the Sandbox base'
Check ((@($script:said) -join "`n") -match 'yield -Execute') 'and says how to delete'
$script:pc.layers = @($script:pc.layers | Where-Object { $_.role -ne 'other' })
$shown = (Invoke-Cleanup -Yield 6>&1 | Out-String)
Check ($shown -notmatch '주의: 이 작업 폴더의 이미지를 모두 치워도') 'no such warning when ours going leaves the Sandbox base alone'
& $resetLayers
$plain = (Invoke-Cleanup 6>&1 | Out-String)
Check ($plain -match '지울 레이어 4개' -and $plain -match '이 빌드용 — 남김' -and $plain -notmatch '주의: 이 작업 폴더의 이미지를 모두 치워도') 'plain cleanup still keeps the image in use, and warns of nothing'
$All = $true
$threw = $false; try { $null = Invoke-Cleanup -Yield 6>&1 } catch { $threw = $_.Exception.Message -match '함께 쓰지 않습니다' }
Check $threw 'yielding never comes with -All (the folders stay)'
$All = $false
# The policy's yield is narrower, and all or nothing. It runs for the update Invoke-UpdateYield names.
$script:updateYieldTarget = '26100.9974.1.23'
$null = Invoke-Cleanup -Auto -Yield 6>&1
Check (-not $script:retired.Count -and $script:autoCleanResult.reason -eq 'not_all_deletable' -and $script:autoCleanResult.left -eq 2) 'the policy''s yield deletes nothing while the folder holds a half-made image or an old one without an origin'
$script:images = @($allImages | Where-Object { $_.Key -notin $kHalf, $kPlain }); & $resetLayers
$script:refuse = @('layer-other-build')
$null = Invoke-Cleanup -Auto -Yield 6>&1
Check (-not $script:retired.Count -and $script:autoCleanResult.reason -eq 'not_all_deletable' -and $script:autoCleanResult.deferred -eq 1 -and -not $script:autoCleanResult.trial_needed) 'nor while the service refuses one of its layers'
$script:refuse = @(); $script:observed = $false
$null = Invoke-Cleanup -Auto -Yield 6>&1
Check (-not $script:retired.Count -and $script:autoCleanResult.reason -eq 'not_all_deletable' -and $script:autoCleanResult.trial_needed -and $script:autoCleanResult.trial_reason -eq 'command') 'nor on a trial build while the trial consent is off'
$Trial = $true
[IO.File]::WriteAllText($layerPolicyPath, ((Get-Content -LiteralPath $layerPolicyPath -Raw | ConvertFrom-Json | ForEach-Object { $_.trial_builds = $false; $_ }) | ConvertTo-Json))
$null = Invoke-Cleanup -Auto -Yield 6>&1
Check (-not $script:retired.Count -and $script:autoCleanResult.trial_needed -and $script:autoCleanResult.trial_reason -eq 'policy') 'nor when the policy was turned on without the trial consent'
$Trial = $false; $script:observed = $true
Set-LayerPolicy 'on' 'option' $true
$null = Invoke-Cleanup -Auto -Yield 6>&1
Check (($script:retired | Sort-Object) -join ',' -eq 'layer-current,layer-old,layer-other-build' -and @($script:autoCleanResult.deleted).Count -eq 3) 'with everything deletable it takes the image in use, another build''s layer and the old image with a recorded origin'
Check ($script:retired[-1] -eq 'layer-current') 'the image in use goes last'
Check ($script:recordAtDelete.Count -eq 3 -and -not ($script:recordAtDelete -contains $false) -and (Get-UpdateYieldRecord).count -eq 1 -and (Get-UpdateYieldRecord).target -eq '26100.9974.1.23') 'the yield is on record before the first delete is asked for'
Check (($script:layerFolders -join ',') -eq 'sandbox-base,someone-elses') 'and nothing else: the Sandbox base and the other work folder''s layer stay'
Check ((Test-LayerPolicy)) 'a clean yield leaves the policy on'
$record = Get-ChildItem -LiteralPath $logDir -Filter 'cleanup-*.json' | Sort-Object LastWriteTime | Select-Object -Last 1
$recorded = Get-Content -LiteralPath $record.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
Check ($recorded.for_update -eq $true -and $recorded.steps[0].by -eq 'layer_policy' -and @($recorded.steps[0].layers).Count -eq 3) 'the cleanup record says it was for an update, by the policy, and which layers'
# Windows starts on the update after the first layer went: the rest waits.
& $resetLayers
$script:activityCalls = 0
function Get-UpdateActivityHold([int]$Minutes = 10) { $script:activityCalls++; if ($script:activityCalls -ge 2) { 'Windows is at it' } else { $null } }
$null = Invoke-Cleanup -Auto -Yield 6>&1
Check ($script:retired.Count -eq 1 -and $script:retired[0] -ne 'layer-current' -and $script:autoCleanResult.deferred -eq 2 -and (Test-LayerPolicy)) 'when Windows starts on the update midway the remaining layers are left - the image in use among them - and that is no safety stop'
function Get-UpdateActivityHold([int]$Minutes = 10) { $null }
# The service's entries cannot be read before the second delete: the rest waits too.
& $resetLayers
$script:entriesFailAt = 3
$null = Invoke-Cleanup -Auto -Yield 6>&1
Check ($script:retired.Count -eq 1 -and $script:autoCleanResult.deferred -eq 2 -and -not $script:autoCleanResult.reason -and (Test-LayerPolicy)) 'a layer that cannot be watched is not deleted, and neither is any after it'
$script:entriesFailAt = 0
# A yield that cannot be recorded could repeat unseen: nothing is deleted and the policy goes off.
& $resetLayers
Remove-Item -LiteralPath $updateYieldPath
New-Item -ItemType Directory -Force -Path "$updateYieldPath.tmp" | Out-Null
$threw = ''; try { $null = Invoke-Cleanup -Auto -Yield 6>&1 } catch { $threw = $_.Exception.Message }
Check ($threw -match '기록을 남기지 못해' -and -not $script:retired.Count -and -not (Test-LayerPolicy) -and -not (Test-Path -LiteralPath $updateYieldPath)) 'a yield that cannot be recorded deletes nothing and turns the policy off'
Remove-Item -LiteralPath "$updateYieldPath.tmp" -Recurse -Force
Set-LayerPolicy 'on' 'option' $true
# A layer the census counts as ours that this run does not delete (registered, its folder gone): all or nothing.
& $resetLayers
$script:pc = PcOf @('layer-registered-only')
$null = Invoke-Cleanup -Auto -Yield 6>&1
Check (-not $script:retired.Count -and $script:autoCleanResult.reason -eq 'not_all_deletable' -and $script:autoCleanResult.unlisted -eq 1) 'a layer of ours that is not among those to delete keeps the policy from deleting any'
$script:pc = $null
$null = Invoke-Cleanup -Auto -Yield 6>&1
Check (-not $script:retired.Count -and $script:autoCleanResult.reason -eq 'state_unreadable') 'nor does it delete when the layers cannot be counted'
& $resetLayers
function Get-Plan { throw 'no plan' }
$null = Invoke-Cleanup -Auto -Yield 6>&1
Check (-not $script:retired.Count -and $script:autoCleanResult.reason -eq 'state_unreadable') 'nor without the plan (every ready image would read as the one in use)'
function Get-Plan { [pscustomobject]@{ image_key = 'host-now'; execution_image_keys = [pscustomobject]@{ current = $kCur; legacy = $null } } }
# Only for an update its caller named and under a policy that covers the yield; -ForUpdate never makes an automatic cleanup one.
$script:updateYieldTarget = ''
$null = Invoke-Cleanup -Auto -Yield 6>&1
Check (-not $script:retired.Count -and $script:autoCleanResult.reason -eq 'not_covered') 'the policy''s yield runs only for an update its caller named'
$script:updateYieldTarget = '26100.9974.1.23'
[IO.File]::WriteAllText($layerPolicyPath, '{"kind":"wintainer.layer-policy","auto_clean":true,"trial_builds":true,"by":"option"}')
$null = Invoke-Cleanup -Auto -Yield 6>&1
Check (-not $script:retired.Count -and $script:autoCleanResult.reason -eq 'not_covered') 'a policy from before the yield existed never yields, whoever asks'
$script:updateYieldTarget = ''
$ForUpdate = $true
$null = Invoke-Cleanup -Auto 6>&1
Check ($script:retired -notcontains 'layer-current') '-ForUpdate on the command line does not turn an automatic cleanup into a yield'
$ForUpdate = $false
Set-LayerPolicy 'on' 'option' $true
$script:images = $allImages; & $resetLayers
$null = Invoke-Cleanup -Auto 6>&1
Check ($script:retired -notcontains 'layer-current' -and $script:retired -notcontains 'layer-half' -and $script:retired -notcontains 'layer-no-origin') 'the policy without a waiting update never takes the image in use, a half-made one or one without an origin'

# ---- kept VMs hold their image (D-20261209-03) ----
$withoutKept = @($script:retired)
$keptDir = Join-Path $Root 'kept'
New-Item -ItemType Directory -Force -Path $keptDir | Out-Null
[IO.File]::WriteAllText((Join-Path $keptDir 'vm-dev.json'), (@{ kind = 'dbi.kept-vm'; name = 'dev'; state = 'stopped'; image_key = $kOld } | ConvertTo-Json))
$script:images = $allImages; & $resetLayers
$null = Invoke-Cleanup -Auto 6>&1
Check ($withoutKept -contains 'layer-old' -and $script:retired -notcontains 'layer-old' -and $script:retired.Count -eq ($withoutKept.Count - 1)) "the policy's cleanup leaves the old image a kept VM was made on, and takes the rest as before"
& $resetLayers
$plain = (Invoke-Cleanup 6>&1 | Out-String)
Check ($plain -match '지울 레이어 3개' -and $plain -match '보관 VM이 쓰는 이미지 — 남김' -and $plain -match '보관 VM dev' -and $plain -match '이미지 1개는 지우지 않습니다' -and -not $script:retired.Count) "a person's cleanup lists the kept VM and keeps its image"
$shown = (Invoke-Cleanup -Yield 6>&1 | Out-String)
Check ($shown -match '누적 업데이트는 계속 막힙니다' -and $shown -match 'rm' -and -not $script:retired.Count) "a person's yield beside a kept VM says the update stays blocked until the kept VM is removed"
$Execute = $true
$threw = ''; try { $null = Invoke-Cleanup -Yield 6>&1 } catch { $threw = $_.Exception.Message }
Check ($threw -match '누적 업데이트는 계속 막힙니다' -and -not $script:retired.Count) 'and with -Execute it deletes nothing: a yield that leaves a layer would not unblock the update'
$All = $true
$threw = ''; try { $null = Invoke-Cleanup 6>&1 } catch { $threw = $_.Exception.Message }
Check ($threw -match '전체 제거를 하지 않습니다' -and -not $script:retired.Count -and (Test-Path -LiteralPath $Root)) 'a full removal is refused while a kept VM exists (its disk would lose its record)'
$All = $false; $Execute = $false
$script:updateYieldTarget = '26100.9974.1.23'
$script:images = @($allImages | Where-Object { $_.Key -notin $kHalf, $kPlain }); & $resetLayers
$null = Invoke-Cleanup -Auto -Yield 6>&1
Check (-not $script:retired.Count -and $script:autoCleanResult.reason -eq 'kept_vms' -and (@($script:autoCleanResult.kept) -join ',') -eq 'dev' -and (Test-LayerPolicy)) "the policy's yield deletes nothing while a kept VM exists, and says which"
$script:updateYieldTarget = ''
[IO.File]::WriteAllText((Join-Path $keptDir 'vm-bad.json'), '{ not json')
$script:images = $allImages; & $resetLayers
$plain = (Invoke-Cleanup 6>&1 | Out-String)
Check ($plain -match '지울 레이어 0개' -and $plain -match '보관 VM bad') 'while a kept record cannot be read no image is a target'
Remove-Item -LiteralPath $keptDir -Recurse -Force
$script:images = $allImages; & $resetLayers

# ---- a failed image preparation ----
$images = Join-Path $Root 'images'
function Get-ImageKeys { @(Get-ChildItem -LiteralPath $images -Directory | Where-Object { $_.Name -cmatch '^[0-9a-f]{64}$' } | ForEach-Object Name) }
Check ($null -eq (Get-FailedBuild)) 'no image: no failed build'
$fKey = 'a' * 64; $rKey = 'b' * 64; $dKey = 'c' * 64
foreach ($k in $fKey, $rKey, $dKey) { New-Item -ItemType Directory -Force -Path (Join-Path $images $k) | Out-Null }
$failedRecord = @{ outcome = 'failed_at_adjust_layer'; layer_id = '33adfad1-aebd-4726-8f84-bfc704c8af68'; finished_at = '2026-11-13T18:53:36.699Z'
    log = @(@{ step = 'install_packages'; result = '0x00000000' }, @{ step = 'adjust_layer'; result = '0x800705b4' }) }
[IO.File]::WriteAllText((Join-Path $images "$fKey\r.imagerecord.json"), ($failedRecord | ConvertTo-Json -Depth 5))
[IO.File]::WriteAllText((Join-Path $images "$rKey\r.imagerecord.json"), (@{ outcome = 'failed_at_persist_layer'; finished_at = '2027-01-01T00:00:00.000Z'; log = @() } | ConvertTo-Json))
[IO.File]::WriteAllText((Join-Path $images "$rKey\ready.json"), '{}')
[IO.File]::WriteAllText((Join-Path $images "$dKey\r.imagerecord.json"), (@{ outcome = 'failed_at_nucleus'; finished_at = '2027-01-01T00:00:00.000Z'; log = @() } | ConvertTo-Json))
[IO.File]::WriteAllText((Join-Path $images "$dKey\retirement.json"), '{}')
$f = Get-FailedBuild
Check ($f.Key -eq $fKey -and $f.Step -eq 'adjust_layer' -and $f.Result -eq '0x800705b4' -and $f.Layer -like '33adfad1*') 'the failed build: its step and that step''s result; published and retired images are not it'
$advice = Get-FailedBuildAdvice $null
Check ($advice -match '보정' -and $advice -match '0x800705b4' -and $advice -match '60초' -and $advice -match 'wintainer cleanup -Execute' -and $advice -match '확인을 받은 뒤' -and $advice -match 'PC를 다시 시작' -and $advice -match 'imagerecord') 'the advice names the step, the code and what it means, and both ways out'
Remove-Item -LiteralPath (Join-Path $images $fKey) -Recurse -Force
$failure = { param($text) [pscustomobject]@{ Record = [pscustomobject]@{ result = [pscustomobject]@{ error = [pscustomobject]@{ code = 'image_preparation_failed'; message = $text } } } } }
$advice = Get-FailedBuildAdvice (& $failure 'Image build did not become ready with unchanged host inputs (step install_packages, result 0x80070070); retain its image record')
Check ($advice -match '패키지 설치' -and $advice -match '디스크 공간') 'without a record the step and code come from dbictl''s message'
$advice = Get-FailedBuildAdvice (& $failure 'Image build did not become ready with unchanged host inputs (step install_automation_assets, result refused); retain its image record')
Check ($advice -match 'install_automation_assets' -and $advice -match '\(refused\)') 'a result that is not a code is shown as it is'
$advice = Get-FailedBuildAdvice (& $failure 'Image build did not become ready with unchanged host inputs (step record_final_outcome): disk full; retain its image record')
Check ($advice -match 'record_final_outcome') 'a step without a result is still named'
Check ((Get-FailedBuildAdvice $null) -match '알 수 없는 단계') 'nothing known: said as unknown, still with the ways out'

# ---- the scripts' words ----
$coreText = [IO.File]::ReadAllText($corePath)
Check ($coreText -match "'cleanup', 'yield', 'hub'" -and $coreText -match '\[switch\]\$ForUpdate' -and $coreText -match '\[switch\]\$AllowExtraImage' -and $coreText -match "'yield' \{ Invoke-Cleanup -Yield \}" -and $coreText -match "\`$arguments \+= '--allow-extra-image'") 'the core takes yield, -ForUpdate and -AllowExtraImage, and passes the image choice to dbictl'
Check ($coreText -match 'update-yield\\\.json\(\\\.tmp\)\?\|cli') 'a full removal knows the yield record and its temporary file'
Check ($coreText -match "image_gate -eq 'waiting'" -and $coreText -match "'layer_census_unavailable' \{") 'the start shows a wait for another work folder''s preparation, and knows the refusal when the layers cannot be counted'
foreach ($text in @(Get-FunctionText $frontPath @('Split-Volume', 'ConvertTo-MemoryMb', 'Join-CommandLine', 'ConvertFrom-CliArgs'))) { . ([scriptblock]::Create($text)) }
$c = ConvertFrom-CliArgs @('yield')
Check ($c.Command -eq 'yield' -and -not $c.Forward) 'wintainer yield: the preview'
$c = ConvertFrom-CliArgs @('yield', '-Execute')
Check ($c.Command -eq 'yield' -and $c.Forward) 'wintainer yield -Execute goes to the core as it is'
$c = ConvertFrom-CliArgs @('run', '--allow-extra-image', '--name', 'x')
Check ($c.Command -eq 'start' -and $c.Named.AllowExtraImage -eq $true) 'run --allow-extra-image'
$threw = $false; try { $null = ConvertFrom-CliArgs @('ps', '--allow-extra-image') } catch { $threw = $true }
Check $threw '--allow-extra-image is for run only'
$threw = $false; try { $null = ConvertFrom-CliArgs @('yield', 'vm1') } catch { $threw = $true }
Check $threw 'yield takes no VM'
$frontText = [IO.File]::ReadAllText($frontPath)
Check ($frontText -match "'cleanup', 'yield', 'prepare', 'stop'") 'yield carries the trial consent like cleanup'
foreach ($text in @(Get-FunctionText $frontPath @('Test-ForwardAddsTrial'))) { . ([scriptblock]::Create($text)) }
$trialCommands = 'start', 'hub', 'qualify', 'cleanup', 'yield', 'prepare', 'stop'
Check ((Test-ForwardAddsTrial 'start' @('-Name', 'x')) -and (Test-ForwardAddsTrial 'cleanup' @('-Execute'))) 'the old form gets the trial consent added by itself'
Check (-not (Test-ForwardAddsTrial 'start' @('-Trial')) -and -not (Test-ForwardAddsTrial 'start' @('-Tr')) -and -not (Test-ForwardAddsTrial 'start' @('-trial:$true'))) 'not when the form says it itself, in any spelling'
Check (-not (Test-ForwardAddsTrial 'cleanup' @('-AutoClean', 'on')) -and -not (Test-ForwardAddsTrial 'cleanup' @('-AutoC', 'on')) -and -not (Test-ForwardAddsTrial 'cleanup' @('-autoclean:on')) -and -not (Test-ForwardAddsTrial 'cleanup' @('-AutoCl:on'))) 'never when the layer policy is set, in any spelling of -AutoClean (the policy for trial builds takes an explicit -Trial)'
Check (-not (Test-ForwardAddsTrial 'cleanup' @(([string][char]0x2013 + 'AutoClean'), 'on')) -and -not (Test-ForwardAddsTrial 'start' @(([string][char]0x2014 + 'Trial'))) -and -not (Test-ForwardAddsTrial 'cleanup' @(([string][char]0x2015 + 'AutoC:on')))) 'nor with the dashes PowerShell takes for a hyphen (en dash, em dash, horizontal bar)'
Check ((Test-ForwardAddsTrial 'cleanup' @('-AutoDelete', 'on')) -and (Test-ForwardAddsTrial 'cleanup' @('-All')) -and -not (Test-ForwardAddsTrial 'status' @('-Id', 'x'))) 'the disk policy and other options are not it; a command that takes no consent gets none'
Check ($frontText -match 'Test-ForwardAddsTrial \$cli\.Command') 'and the old form asks that rule'
} finally {
    Remove-Item -LiteralPath $testArea -Recurse -Force -ErrorAction SilentlyContinue
}
if ($fail) { "FAILED: $fail"; exit 1 }
'passed'
