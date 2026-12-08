# Offline check of the launcher's network mode proxy steps (D-20261103-05): Get-AllowList and Enable-Network with
# Control-Retry, extracted from its AST, with a mocked agent (Control) and clock (Start-Sleep). No VM, no dbictl.
$ErrorActionPreference = 'Stop'
$path = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\scripts\dbi-workspace.ps1'))
$tokens = $null; $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$tokens, [ref]$errors)
foreach ($name in 'L', 'Get-AllowList', 'Enable-Network', 'Control-Retry') {
    $f = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true)
    if (-not $f) { throw "missing $name" }
    . ([scriptblock]::Create($f.Extent.Text))
}
$script:said = @()
function Say([string]$m) { $script:said += $m }
$script:slept = 0
function Start-Sleep([int]$Seconds) { $script:slept += $Seconds }
$fail = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "ok   $what" } else { "FAIL $what"; $script:fail++ } }
$Root = 'C:\root'
$Allow = @('example.com,*.github.com', 'api.example.org:8443')
$list = @(Get-AllowList)
Check ($list.Count -eq 3 -and $list[0] -eq 'example.com' -and $list[1] -eq '*.github.com' -and $list[2] -eq 'api.example.org:8443') 'allow list splits commas and arguments'
$Allow = @('a.example.com b.example.com')
Check (@(Get-AllowList).Count -eq 2) 'allow list splits spaces'
$Allow = @()
$threw = $false; try { $null = Get-AllowList } catch { $threw = $_.Exception.Message -match '-Allow' }
Check $threw 'proxy without -Allow is refused with a hint'
$Allow = @('example.com')

# The agent's answers, one per call (the last one repeats).
$script:replies = @()
$script:calls = 0
$script:action = $null
function Control($wid, $action, $tag) {
    $script:action = $action
    $r = $script:replies[[Math]::Min($script:calls, $script:replies.Count - 1)]
    $script:calls++
    if ($r -eq 'throw') { throw 'control failed' }
    return [pscustomobject]@{ acknowledged = $true; reply = $r }
}
function Reply([bool]$relay, [bool]$retrying = $false, [bool]$complete = $true, $failed = @(), $startError = 0) {
    [pscustomobject]@{ ok = ($relay -or $retrying); relay = $relay; retrying = $retrying; port = 3128; settings_complete = $complete
        settings_failed = @($failed); start_error = $startError }
}

$script:replies = @((Reply $true)); $script:calls = 0; $script:said = @()
Enable-Network 'w1'
Check ($script:action.cmd -eq 'network' -and $script:said[-1] -like '*127.0.0.1:3128*' -and $script:said[-1] -like '*workspaces\w1\egress.jsonl*') 'Enable-Network sends network and names the relay and the log'
Check ($script:said.Count -eq 1) 'complete settings: no warning'

$script:replies = @((Reply $true $false $false @('wininet', 'edge'))); $script:calls = 0; $script:said = @()
Enable-Network 'w1'
Check ($script:said.Count -eq 2 -and $script:said[0] -like '*wininet, edge*' -and $script:said[0] -like '*127.0.0.1:3128*') 'partial settings: the failed kinds are named with the proxy to set by hand'

$script:replies = @((Reply $false $true), (Reply $false $true), (Reply $true)); $script:calls = 0; $script:said = @(); $script:slept = 0
Enable-Network 'w1'
Check ($script:calls -eq 3 -and $script:slept -ge 10) "a relay still retrying (port taken after a session move) is asked again: calls=$($script:calls)"

$script:replies = @((Reply $false $false $true @() 10048)); $script:calls = 0
$threw = $false; try { Enable-Network 'w1' } catch { $threw = $_.Exception.Message -match '10048' }
Check ($threw -and $script:calls -eq 1) 'a relay that did not start (not retrying) fails at once with its error'

$script:replies = @((Reply $false $true)); $script:calls = 0
$threw = $false; try { Enable-Network 'w1' } catch { $threw = $true }
Check ($threw -and $script:calls -eq 6) "a relay that keeps retrying fails after six asks: calls=$($script:calls)"

$script:replies = @('throw', 'throw', (Reply $true)); $script:calls = 0; $script:said = @()
Enable-Network 'w1'
Check ($script:calls -eq 3 -and $script:said.Count -eq 1) 'Control-Retry rides over control calls that fail right after the logon'

# the start request carries the list once, comma-joined (operator precedence of -join inside @())
$f = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'Request-Workspace' }, $true)
Check ($f.Extent.Text -match [regex]::Escape("`$allowText = (Get-AllowList) -join ','")) 'the allow list is joined once with commas'
Check ($f.Extent.Text -match [regex]::Escape("`$arguments += @('--network', 'proxy', '--allow', `$allowText, '--confirm-network')")) 'start passes --network proxy --allow <list> with the consent'
Check ($f.Extent.Text -match [regex]::Escape("if (-not `$Trial) { throw (L '-Network proxy")) 'proxy start needs -Trial'
# The same messages in English when that is the language.
$script:WintainerLang = 'en'
$Allow = @()
$threw = $false; try { $null = Get-AllowList } catch { $threw = $_.Exception.Message -match '--allow' -and $_.Exception.Message -notmatch '[가-힣]' }
Check $threw 'English: proxy without --allow is refused with an English hint'
$script:WintainerLang = $null
"failures: $fail"
exit $fail
