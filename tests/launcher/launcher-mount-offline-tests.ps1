# Offline check of the launcher's folder/file mounts (D-20261103-06): Get-ShareRequests (-Share / -ShareWritable
# parsing), Get-ShareRefusal (which host paths are never put in a VM) and Get-MountName (the VM desktop's display
# names), extracted from its AST. Real folders and files only under a fresh test folder; no VM, no dbictl.
$ErrorActionPreference = 'Stop'
$path = Join-Path $PSScriptRoot '..\..\scripts\dbi-workspace.ps1'
$tokens = $null; $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile([IO.Path]::GetFullPath($path), [ref]$tokens, [ref]$errors)
foreach ($name in 'L', 'Get-ShareRequests', 'Get-ShareRefusal', 'Get-MountName', 'Get-AppFiles', 'Add-Apps', 'Add-Shares') {
    $f = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true)
    if (-not $f) { throw "missing $name" }
    . ([scriptblock]::Create($f.Extent.Text))
}
$fail = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "ok   $what" } else { "FAIL $what"; $script:fail++ } }
# Under the build's test-output folder (ctest sets DBI_TEST_OUTPUT) or the product tmp folder, never %TEMP%.
$area = Join-Path $(if ($env:DBI_TEST_OUTPUT) { $env:DBI_TEST_OUTPUT } else { Join-Path $PSScriptRoot '..\..\tmp\test-output' }) ('launcher-mount-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $area | Out-Null
try {
    # ---- Get-ShareRequests ----
    $Share = @('C:\a|"C:\b c"', ' C:\d ', 'C:\e||')
    $ShareWritable = 'C:\w'
    $r = @(Get-ShareRequests)
    Check ($r.Count -eq 5) "five requests from arrays and '|' lists: $($r.Count)"
    Check ($r[1].Path -eq 'C:\b c' -and $r[2].Path -eq 'C:\d') 'quotes and spaces around a path are trimmed'
    Check (@($r | Where-Object { $_.Writable }).Count -eq 1 -and $r[4].Path -eq 'C:\w' -and $r[4].Writable) 'only -ShareWritable entries are writable'
    Check (-not (@($r | Where-Object { -not $_.Path }).Count)) 'empty pieces are dropped'
    $Share = @(); $ShareWritable = @()
    Check (@(Get-ShareRequests).Count -eq 0) 'no -Share means no requests'

    # ---- Get-ShareRefusal ----
    $Root = Join-Path $area 'root'
    $logDir = "$Root.launcher"
    $dbictl = Join-Path $area 'product\dbictl.exe'
    New-Item -ItemType Directory -Force -Path $Root, $logDir, (Split-Path $dbictl -Parent) | Out-Null
    $data = Join-Path $area 'data'
    New-Item -ItemType Directory -Path $data | Out-Null
    Check ((Get-ShareRefusal $data) -eq '') 'an ordinary local folder may be put in a VM'
    Check ((Get-ShareRefusal 'data') -ne '') 'a relative path is refused'
    Check ((Get-ShareRefusal '\\server\share\x') -ne '') 'a network path is refused'
    Check ((Get-ShareRefusal 'C:\') -ne '' -and (Get-ShareRefusal 'C:') -ne '') 'a drive root is refused'
    Check ((Get-ShareRefusal (Join-Path $env:windir 'Temp')) -match [regex]::Escape($env:windir)) 'Windows and its subfolders are refused'
    Check ((Get-ShareRefusal $env:ProgramData) -ne '') 'ProgramData is refused'
    Check ((Get-ShareRefusal (Join-Path $Root 'workspaces')) -ne '') "a folder inside the launcher's root is refused"
    Check ((Get-ShareRefusal $area) -ne '') "an ancestor of the launcher's root is refused"
    Check ((Get-ShareRefusal (Split-Path $dbictl -Parent)) -ne '') 'the product folder is refused'
    Check ((Get-ShareRefusal (Join-Path $logDir 'files')) -ne '') "the launcher's own folder is refused"

    # ---- Get-MountName ----
    $taken = @{}
    $folder = Join-Path $area "data\$([char]0xBCF4)$([char]0xACE0)"
    New-Item -ItemType Directory -Path $folder | Out-Null
    $note = Join-Path $area 'data\note.txt'
    [IO.File]::WriteAllText($note, 'x')
    Check ((Get-MountName $folder $taken) -eq "$([char]0xBCF4)$([char]0xACE0)") "a folder's own name"
    Check ((Get-MountName $note $taken) -eq 'note.txt') "a file's own name"
    Check ((Get-MountName $note $taken) -eq 'note (2).txt') 'the same name again gets a number before the extension'
    New-Item -ItemType Directory -Path (Join-Path $area 'other') | Out-Null
    $upper = Join-Path $area 'other\NOTE.TXT'
    [IO.File]::WriteAllText($upper, 'x')
    Check ((Get-MountName $upper $taken) -eq 'NOTE (3).TXT') 'names are unique without regard to case'
    Check ((Get-MountName (Join-Path $area 'missing.txt') @{}) -eq 'missing.txt') 'a path that is not a file keeps its whole name (folder rule)'
    $long = Join-Path $area ('data\' + ('a' * 70) + '.pdf')
    [IO.File]::WriteAllText($long, 'x')
    $n = Get-MountName $long @{}
    Check ($n.Length -eq 56 -and $n.EndsWith('.pdf')) "a long file name is cut to 56 with its extension kept: $($n.Length)"
    $emoji = ('b' * 55) + [char]::ConvertFromUtf32(0x1F600) + 'ccc'
    $n = Get-MountName (Join-Path $area $emoji) @{}
    Check ($n -eq ('b' * 55)) "a cut never splits a surrogate pair: $($n.Length)"
    Check ((Get-MountName 'C:\x\abc..' @{}) -eq 'abc') 'trailing dots are dropped'
    # (Add-Shares passes a full path, so '..' is already resolved; what is left can still trim to nothing.)
    Check ((Get-MountName 'C:\x\. .' @{}) -eq 'share' -and (Get-MountName 'C:\x\ . ' @{}) -eq 'share') 'a name of dots and spaces becomes share'
    Check ((Get-MountName 'C:\x\a*b?c' @{}) -eq 'a_b_c') 'characters Windows does not allow become _'

    # ---- Get-AppFiles / Add-Apps (-App notepad, 2026-11-04): a fake Windows folder, dbictl and the agent mocked ----
    $memo = "$([char]0xBA54)$([char]0xBAA8)$([char]0xC7A5)"  # the Korean word for Notepad
    $win = Join-Path $area 'win'
    New-Item -ItemType Directory -Force -Path (Join-Path $win 'System32\ko-KR'), (Join-Path $win 'System32\en-US'), (Join-Path $win 'System32\drivers'), (Join-Path $win 'System32\zh-Hant-TW') | Out-Null
    $none = Get-AppFiles 'notepad' $win
    Check (@($none.Files).Count -eq 0) 'no notepad.exe on this PC: nothing to copy'
    [IO.File]::WriteAllText((Join-Path $win 'System32\notepad.exe'), 'exe')
    [IO.File]::WriteAllText((Join-Path $win 'System32\ko-KR\notepad.exe.mui'), 'ko')
    [IO.File]::WriteAllText((Join-Path $win 'System32\zh-Hant-TW\notepad.exe.mui'), 'zh')
    [IO.File]::WriteAllText((Join-Path $win 'System32\drivers\notepad.exe.mui'), 'not a culture')
    $plan = Get-AppFiles 'notepad' $win
    $rel = @($plan.Files | ForEach-Object { $_.Relative })
    Check ($rel -contains 'notepad.exe' -and $rel -contains 'ko-KR\notepad.exe.mui' -and $rel -contains 'zh-Hant-TW\notepad.exe.mui' -and $rel.Count -eq 3) "the program and the language files of culture folders only: $($rel -join ', ')"
    Check ($plan.Name -eq "$memo.exe" -and $plan.File -eq 'notepad.exe' -and $plan.Label -eq $memo) 'the desktop link is the Korean name for Notepad (.exe) pointing at notepad.exe'
    $threw = $false; try { $null = Get-AppFiles 'paint' $win } catch { $threw = $true }
    Check $threw 'an unknown program is refused'

    $copies = Join-Path $area 'copies'
    New-Item -ItemType Directory -Force -Path $copies | Out-Null
    function Get-FileCopyFolder { $copies }
    function Say([string]$m) { $script:said += $m }
    $script:calls = @(); $script:said = @(); $script:mounts = @()
    function Invoke-Dbictl([string[]]$arguments) {
        $script:calls += ,@($arguments)
        if ($arguments[1] -eq 'share') { return [pscustomobject]@{ Json = [pscustomobject]@{ ok = $true; result = [pscustomobject]@{ share_id = 'abc123' } }; Text = '' } }
        return [pscustomobject]@{ Json = [pscustomobject]@{ ok = $true; result = [pscustomobject]@{ shares = @([pscustomobject]@{ id = 'abc123'; state = 'Attached' }) } }; Text = '' }
    }
    function Control-Retry([string]$wid, [hashtable]$action, [string]$tag) { $script:mounts += $action; return [pscustomobject]@{ reply = [pscustomobject]@{ ok = $true; reachable = $true } } }
    $Root = 'C:\fake-root'
    $App = @('notepad', 'notepad')
    $savedWindir = $env:windir
    try {
        $env:windir = $win
        $s = Add-Apps '11111111-2222-3333-4444-555555555555'
    } finally { $env:windir = $savedWindir }
    Check ($s.Asked -eq 1 -and $s.Done -eq 1) "one program asked once (duplicates dropped), shown: asked $($s.Asked) done $($s.Done)"
    $made = @(Get-ChildItem -LiteralPath (Join-Path $copies '11111111-2222-3333-4444-555555555555') -Directory)
    Check ($made.Count -eq 1 -and (Test-Path (Join-Path $made[0].FullName 'notepad.exe')) -and (Test-Path (Join-Path $made[0].FullName 'ko-KR\notepad.exe.mui')) -and
           (Get-Content -LiteralPath (Join-Path $made[0].FullName 'ko-KR\notepad.exe.mui') -Raw) -eq 'ko') 'copied into a folder of its own under the VM: the program on top, its language files in culture folders'
    $share = @($script:calls | Where-Object { $_[1] -eq 'share' })
    $sharedPath = if ($share.Count -eq 1) { [string]$share[0][([array]::IndexOf($share[0], '--path')) + 1] } else { '' }
    Check ($share.Count -eq 1 -and ($share[0] -contains '--confirm-share') -and -not ($share[0] -contains '--writable') -and $sharedPath -and
           [IO.Path]::GetFullPath($sharedPath) -eq [IO.Path]::GetFullPath($made[0].FullName)) "shared read-only, the copy folder itself: $sharedPath"
    Check ($script:mounts.Count -eq 1 -and $script:mounts[0].cmd -eq 'mount' -and $script:mounts[0].share -eq 'abc123' -and $script:mounts[0].name -eq "$memo.exe" -and $script:mounts[0].file -eq 'notepad.exe') 'the agent links notepad.exe on the Public Desktop under the Korean name'
    $script:calls = @(); $script:mounts = @(); $script:said = @()
    $empty = Join-Path $area 'empty-win'
    New-Item -ItemType Directory -Force -Path (Join-Path $empty 'System32') | Out-Null
    try { $env:windir = $empty; $s = Add-Apps '66666666-2222-3333-4444-555555555555' } finally { $env:windir = $savedWindir }
    Check ($s.Asked -eq 1 -and $s.Done -eq 0 -and $script:calls.Count -eq 0 -and @($script:said).Count -eq 1) 'a PC without Notepad: said so, nothing shared, counted as not done (start exits 3)'
    $App = @()
    $s = Add-Apps '77777777-2222-3333-4444-555555555555'
    Check ($s.Asked -eq 0 -and $s.Done -eq 0) 'no -App: nothing to do'

    # ---- Add-Shares: a folder with spaces given with a trailing backslash reaches dbictl without it ----
    # (Windows PowerShell passes "C:\a b\" and dbictl would read \" as a quote inside the argument.)
    function Start-Sleep([int]$Seconds) { }
    $spaced = [IO.Path]::GetFullPath((Join-Path $area 'my data'))
    New-Item -ItemType Directory -Force -Path $spaced | Out-Null
    $Share = @("$spaced\"); $ShareWritable = @()
    $script:calls = @(); $script:said = @(); $script:mounts = @()
    $s = Add-Shares '88888888-2222-3333-4444-555555555555'
    $share = @($script:calls | Where-Object { $_[1] -eq 'share' })
    $sharedPath = if ($share.Count -eq 1) { [string]$share[0][([array]::IndexOf($share[0], '--path')) + 1] } else { '' }
    Check ($s.Done -eq 1 -and $sharedPath -eq $spaced -and -not $sharedPath.EndsWith('\')) "a trailing backslash is dropped before dbictl: '$sharedPath'"
    # The real retry path preserves agent refusals so an old kept-VM link is not reported as no answer.
    $Share = @($spaced)
    $retry = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'Control-Retry' }, $true)
    . ([scriptblock]::Create($retry.Extent.Text))
    $script:guestNames = @(); $script:refusal = 'name_taken'; $script:alwaysRefuse = $false; $script:transportOnce = $false
    function Control([string]$wid, [hashtable]$action, [string]$tag, [switch]$AllowRefusal) {
        if (-not $AllowRefusal) { throw 'The mount reply must preserve the refusal.' }
        $script:guestNames += [string]$action.name
        if ($script:transportOnce -and $script:guestNames.Count -eq 1) {
            return [pscustomobject]@{acknowledged=$false;helper_exit_code=2;reply=[pscustomobject]@{error='no matching guest connection within timeout'}}
        }
        if ($script:alwaysRefuse -or $script:guestNames.Count -eq 1) {
            return [pscustomobject]@{acknowledged=$false;reply=[pscustomobject]@{ok=$false;error=$script:refusal}}
        }
        return [pscustomobject]@{acknowledged=$true;reply=[pscustomobject]@{ok=$true;reachable=$true;drive='Z:'}}
    }
    $s = Add-Shares '88888888-2222-3333-4444-555555555555'
    Check ($s.Done -eq 1 -and $script:guestNames.Count -eq 2 -and $script:guestNames[0] -eq 'my data' -and
           $script:guestNames[1] -eq 'my data (2)' -and $s.Items[0].Name -eq 'my data (2)') 'an occupied guest name is preserved and the actual new mount name is returned'
    $script:guestNames = @(); $script:alwaysRefuse = $true
    $s = Add-Shares '88888888-2222-3333-4444-555555555555'
    Check ($s.Done -eq 0 -and $script:guestNames.Count -eq 16) 'persistent name collisions are bounded and remain a partial failure'
    $script:guestNames = @(); $script:refusal = 'replace_failed'; $script:said = @()
    $s = Add-Shares '88888888-2222-3333-4444-555555555555'
    Check ($s.Done -eq 0 -and $script:guestNames.Count -eq 1 -and ($script:said -join ' ') -match 'replace_failed') 'a different agent refusal is reported without trying unrelated names'
    $script:guestNames = @(); $script:alwaysRefuse = $false; $script:transportOnce = $true
    $connected = Control-Retry '88888888-2222-3333-4444-555555555555' @{cmd='mount';share='abc123';name='data'} 'mount' -AllowRefusal
    Check ($connected.acknowledged -and $script:guestNames.Count -eq 2) 'a helper connection timeout is retried and the next guest response succeeds'
    $Share = @()
} finally {
    Remove-Item -LiteralPath $area -Recurse -Force -ErrorAction SilentlyContinue
}
"failures: $fail"
exit $fail
