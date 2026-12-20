# Offline check of the MCP server (scripts/wintainer-mcp.ps1, 2026-12-03): the protocol lines it answers with, the
# words each tool hands to the command line, what it makes of the command line's JSON, and the rule that a path of
# this PC is used only inside a folder the server was started with. The command line is replaced by a stand-in that
# reports its arguments; no VM, no dbictl. Files only under a folder in %TEMP% that is removed again.
# This file is ASCII only.
$ErrorActionPreference = 'Stop'
$server = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\scripts\wintainer-mcp.ps1'))
$fail = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "ok   $what" } else { "FAIL $what"; $script:fail++ } }
$area = Join-Path ([IO.Path]::GetTempPath()) ("wintainer-mcp-test-{0}" -f $PID)
$allowed = Join-Path $area 'allowed'
$outside = Join-Path $area 'outside'
$report = Join-Path $area 'calls.jsonl'
$holderFile = Join-Path $area 'holder.id'
New-Item -ItemType Directory -Force -Path $allowed, $outside, (Join-Path $allowed 'sub') | Out-Null
[IO.File]::WriteAllText((Join-Path $allowed 'in.csv'), 'a,b')
$png = [Convert]::FromBase64String('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNkYPhfDwAChwGA60e6kgAAAABJRU5ErkJggg==')
$stub = @'
$words = @($args | ForEach-Object { [string]$_ })
Add-Content -LiteralPath 'REPORT' -Value (ConvertTo-Json -InputObject $words -Compress) -Encoding UTF8
switch ($words[0]) {
    'ps' { '{"ok":true,"vms":[{"id":"abc123","name":"\ud55c\uae00 VM","state":"Running"}],"kept":[{"name":"dev","state":"stopped"}]}' }
    'start' { '{"ok":true,"vm":"abc123","name":"dev","partial":false,"desktop":"preparing","kept":"dev"}' }
    'rm' { '{"ok":true,"kept":"dev","removed":true}' }
    'exec' {
        [Console]::Error.WriteLine('progress one')
        [Console]::Error.WriteLine('progress two')
        if ($words -contains 'esc-test') { '{"ok":true,"outcome":"exited","exit_code":0,"stdout":"a\u001b[2Jb\u202ec","stderr":"e\u0007f","detached":false,"timed_out":false,"output_cut":false,"dropped_bytes":0}' }
        elseif ($words -contains '-d') { '{"ok":true,"outcome":"detached","detached":true,"pid":4242}' }
        else { '{"ok":true,"outcome":"exited","exit_code":3,"stdout":"out text","stderr":"err text","detached":false,"timed_out":false,"output_cut":false,"dropped_bytes":0}'; exit 3 }
    }
    'screenshot' {
        $at = [Array]::IndexOf($words, '-o')
        [IO.File]::WriteAllBytes($words[$at + 1], [Convert]::FromBase64String('PNGDATA'))
        '{"ok":true,"kind":"screen","width":1,"height":1}'
    }
    'stop' { if ($words -contains 'bad') { 'a line before'; '{"ok":false,"error":"no such VM"}'; exit 1 } else { '{"ok":true,"stopped":true}' } }
    'mount' { [Console]::Error.WriteLine('Mounted: something'); }
    'run' {
        if ($words -contains '--wait-desktop') { '{"ok":true,"vm":"abc123","name":"n","partial":false,"desktop":"ready"}' }
        elseif ($words -contains '--no-desktop') { '{"ok":true,"vm":"abc123","name":"n","partial":false,"desktop":"none"}' }
        else { '{"ok":true,"vm":"abc123","name":"n","partial":false,"desktop":"preparing"}' }
    }
    'windows' {
        if ($words -contains 'hang') { Start-Sleep -Seconds 120 }
        if ($words -contains 'holder') {
            # A program left running that got this call's pipes handed down (what a helper of a VM does when it is
            # started with handle inheritance): it writes nothing and outlives the call.
            $i = New-Object Diagnostics.ProcessStartInfo
            $i.FileName = Join-Path $PSHOME 'powershell.exe'
            $i.Arguments = '-NoProfile -NonInteractive -Command "Start-Sleep -Seconds 60"'
            $i.UseShellExecute = $false
            $holder = [Diagnostics.Process]::Start($i)
            [IO.File]::WriteAllText('HOLDERFILE', ('{0} {1}' -f $holder.Id, $holder.StartTime.ToFileTimeUtc()))
        }
        '{"ok":true,"windows":[]}'
    }
    default { '{"ok":true}' }
}
'@ -replace 'REPORT', ($report -replace "'", "''") -replace 'PNGDATA', [Convert]::ToBase64String($png) -replace 'HOLDERFILE', ($holderFile -replace "'", "''")
$launcher = Join-Path $area 'stub-launcher.ps1'
[IO.File]::WriteAllText($launcher, $stub, (New-Object Text.UTF8Encoding($true)))

$info = New-Object Diagnostics.ProcessStartInfo
$info.FileName = Join-Path $PSHOME 'powershell.exe'
$info.Arguments = "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$server`" -Launcher `"$launcher`" -AllowHostPath `"$allowed`""
$info.UseShellExecute = $false
$info.CreateNoWindow = $true
$info.RedirectStandardInput = $true
$info.RedirectStandardOutput = $true
$info.RedirectStandardError = $true
$info.StandardOutputEncoding = New-Object Text.UTF8Encoding($false)
$process = [Diagnostics.Process]::Start($info)
$errTask = $process.StandardError.ReadToEndAsync()
$utf8 = New-Object Text.UTF8Encoding($false)
function Send([string]$line) {
    $bytes = $utf8.GetBytes($line + "`n")
    $process.StandardInput.BaseStream.Write($bytes, 0, $bytes.Length)
    $process.StandardInput.BaseStream.Flush()
}
# The next line the server writes (30 s at most), as text; $null when none came.
function Receive {
    $task = $process.StandardOutput.ReadLineAsync()
    if (-not $task.Wait(30000)) { return $null }
    return $task.Result
}
# Sends one request and reads lines until its answer: { Answer; Notes (the notifications before it); Raw }.
function Ask($id, [string]$method, $params) {
    $request = [ordered]@{ jsonrpc = '2.0'; id = $id; method = $method }
    if ($null -ne $params) { $request.params = $params }
    Send ($request | ConvertTo-Json -Depth 10 -Compress)
    $notes = @()
    while ($true) {
        $line = Receive
        if ($null -eq $line) { return [pscustomobject]@{ Answer = $null; Notes = $notes; Raw = '' } }
        $message = $line | ConvertFrom-Json
        if ($message.PSObject.Properties['id'] -and "$($message.id)" -eq "$id") { return [pscustomobject]@{ Answer = $message; Notes = $notes; Raw = $line } }
        $notes += $message
    }
}
# The stand-in's calls so far: a list of word lists.
function Calls {
    $all = New-Object System.Collections.ArrayList
    if (Test-Path -LiteralPath $report) {
        foreach ($line in @(Get-Content -LiteralPath $report -Encoding UTF8)) {
            $words = New-Object 'System.Collections.Generic.List[string]'
            foreach ($word in ($line | ConvertFrom-Json)) { $words.Add([string]$word) }
            $null = $all.Add($words.ToArray())
        }
    }
    return , $all.ToArray()
}
function Reset { Remove-Item -LiteralPath $report -Force -ErrorAction SilentlyContinue }
function Tool([string]$name, $arguments, $meta = $null) {
    $params = [ordered]@{ name = $name; arguments = $arguments }
    if ($meta) { $params._meta = $meta }
    $script:nextId++
    return (Ask $script:nextId 'tools/call' $params)
}
$nextId = 100
# The program the stand-in's "holder" call left running, only when it is the process recorded (id and start time);
# the record is removed, so the next call's holder is not taken for this one.
function Get-Holder {
    if (-not (Test-Path -LiteralPath $holderFile)) { return $null }
    $parts = ([IO.File]::ReadAllText($holderFile)).Split(' ')
    Remove-Item -LiteralPath $holderFile -Force
    $one = $null
    try { $one = [Diagnostics.Process]::GetProcessById([int]$parts[0]); if ($one.StartTime.ToFileTimeUtc() -ne [long]$parts[1]) { $one.Dispose(); $one = $null } } catch { $one = $null }
    return $one
}
function Stop-Holder($one) {
    if (-not $one) { return }
    try { if (-not $one.HasExited) { $one.Kill(); $null = $one.WaitForExit(10000) } } catch { } finally { $one.Dispose() }
}
try {
    # ---- the protocol ----
    $r = Ask 1 'initialize' ([ordered]@{ protocolVersion = '2025-03-26'; capabilities = @{}; clientInfo = @{ name = 'test'; version = '1' } })
    Check ($r.Answer.result.protocolVersion -eq '2025-03-26' -and $r.Answer.result.serverInfo.name -eq 'wintainer' -and $null -ne $r.Answer.result.capabilities.tools -and
           $r.Answer.result.instructions -match 'administrator') "initialize answers with the version asked for, the server and its tools: $($r.Raw)"
    Check ($r.Raw -notmatch '[^\x20-\x7e]') 'a message is one line of ASCII'
    $r = Ask 2 'initialize' ([ordered]@{ protocolVersion = '1999-01-01'; capabilities = @{} })
    Check ($r.Answer.result.protocolVersion -eq '2025-06-18') 'an unknown protocol version gets the newest this server speaks'
    Send '{"jsonrpc":"2.0","method":"notifications/initialized"}'
    $r = Ask 3 'ping' $null
    Check ($null -ne $r.Answer.PSObject.Properties['result'] -and -not $r.Notes.Count) 'a notification gets no answer; ping gets an empty result'
    $r = Ask 4 'tools/list' $null
    $tools = @($r.Answer.result.tools)
    $names = @($tools | ForEach-Object { $_.name })
    Check ($tools.Count -eq 18 -and @($tools | Where-Object { $_.inputSchema.type -ne 'object' -or -not $_.description -or $null -eq $_.inputSchema.required }).Count -eq 0) "tools/list: 18 tools, each with a description and an object schema ($($tools.Count))"
    Check (-not @(Compare-Object $names @('vm_list', 'vm_run', 'vm_start', 'vm_stop', 'vm_exec', 'vm_screenshot', 'vm_windows', 'vm_click', 'vm_move', 'vm_scroll', 'vm_drag', 'vm_type', 'vm_key',
                                          'vm_clipboard_get', 'vm_clipboard_set', 'vm_copy_to', 'vm_copy_from', 'vm_mount')).Count) 'the tool names'
    Check ((@($tools | Where-Object { $_.name -eq 'vm_exec' })[0].inputSchema.required -join ',') -eq 'vm,command' -and $r.Raw -match '"required":\[\]') 'required lists are arrays, the empty one too'
    $execTool = @($tools | Where-Object { $_.name -eq 'vm_exec' })[0]
    $runTool = @($tools | Where-Object { $_.name -eq 'vm_run' })[0]
    Check ($execTool.inputSchema.properties.timeout_seconds.description -match 'default 120, at most 3600' -and $runTool.inputSchema.properties.memory_gb.description -match 'default 4, at most 128' -and
           $runTool.description -match 'no more than 4 VM' -and $runTool.inputSchema.properties.wait_desktop.type -eq 'boolean') 'the descriptions state the limits of a server started without any: 120 s and 3600 s, 4 GB and 128 GB, 4 VMs'
    $r = Ask 5 'resources/list' $null
    Check ($r.Answer.error.code -eq -32601) 'a method this server does not have: -32601'
    Send 'this is not json'
    $line = Receive
    Check (($line | ConvertFrom-Json).error.code -eq -32700) 'a line that is no JSON: -32700'
    $r = Tool 'vm_fly' ([ordered]@{})
    Check ($r.Answer.error.code -eq -32602) 'an unknown tool: -32602'

    # ---- the tools: the words they hand on, what comes back ----
    Reset
    $r = Tool 'vm_list' ([ordered]@{ all = $true })
    $calls = Calls
    $text = [string]$r.Answer.result.content[0].text
    Check (($calls[0] -join ' ') -eq 'ps --json -a' -and $r.Answer.result.isError -eq $false -and ($text | ConvertFrom-Json).vms[0].name -eq ([string][char]0xD55C + [char]0xAE00 + ' VM')) "vm_list runs ps --json -a and returns its JSON, a Korean name whole: $text"
    Reset
    $line = 'cmd.exe /c "echo hi there" & dir "C:\Program Files"\'
    $r = Tool 'vm_exec' ([ordered]@{ vm = 'vm one'; command = $line; cwd = 'C:\Users\Public' }) ([ordered]@{ progressToken = 'tok-1' })
    $calls = Calls
    Check ($calls[0].Count -eq 9 -and ($calls[0][0..4] -join ' ') -eq 'exec --json --cmdline --timeout 120' -and $calls[0][5] -eq '-w' -and $calls[0][6] -eq 'C:\Users\Public' -and
           $calls[0][7] -eq 'vm one' -and $calls[0][8] -ceq $line) "vm_exec hands the command line on as one word, quotes and backslash kept: $($calls[0] -join ' | ')"
    $text = [string]$r.Answer.result.content[0].text
    Check ($r.Answer.result.isError -eq $false -and $text -match 'exit_code: 3' -and $text -match '--- stdout ---\s+out text' -and $text -match '--- stderr ---\s+err text') "a program's exit code that is not 0 is a result, not a tool error: $($text -replace '\s+', ' ')"
    Check ($r.Notes.Count -eq 2 -and $r.Notes[0].method -eq 'notifications/progress' -and $r.Notes[0].params.progressToken -eq 'tok-1' -and $r.Notes[0].params.message -eq 'progress one' -and
           $r.Notes[1].params.progress -eq 2) "the command line's progress lines become progress notifications when a token was given: $($r.Notes | ConvertTo-Json -Depth 5 -Compress)"
    $r = Tool 'vm_exec' ([ordered]@{ vm = 'vm1'; command = 'whoami' })
    Check (-not $r.Notes.Count) 'without a progress token there are no notifications'
    Reset
    $r = Tool 'vm_exec' ([ordered]@{ vm = 'vm1'; command = 'notepad.exe'; detach = $true; timeout_seconds = 5 })
    Check ((Calls)[0] -contains '-d' -and (Calls)[0] -notcontains '--timeout' -and [string]$r.Answer.result.content[0].text -match 'pid 4242') 'vm_exec detach: -d, no timeout, the pid'
    $r = Tool 'vm_exec' ([ordered]@{ vm = 'vm1' })
    Check ($r.Answer.result.isError -eq $true -and [string]$r.Answer.result.content[0].text -match 'command') 'a missing argument is a tool error that names it'
    $r = Tool 'vm_exec' ([ordered]@{ vm = 'vm1'; command = 'a'; timeout_seconds = 99999 })
    Check ($r.Answer.result.isError -eq $true) 'a timeout above an hour is refused'
    $r = Tool 'vm_screenshot' ([ordered]@{ vm = 'vm1' })
    $content = @($r.Answer.result.content)
    Check ($content.Count -eq 2 -and $content[1].type -eq 'image' -and $content[1].mimeType -eq 'image/png' -and $content[1].data -eq [Convert]::ToBase64String($png) -and
           $content[0].text -match '1x1') 'vm_screenshot returns the picture itself'
    Check (-not @(Get-ChildItem -LiteralPath ([IO.Path]::GetTempPath()) -Filter "wintainer-mcp-$($process.Id)-*.png" -ErrorAction SilentlyContinue).Count) 'the picture file is removed again'
    Reset
    $r = Tool 'vm_stop' ([ordered]@{ vm = 'bad' })
    Check ($r.Answer.result.isError -eq $true -and [string]$r.Answer.result.content[0].text -eq 'no such VM') 'a failure of the command line is a tool error with its message'
    Reset
    $null = Tool 'vm_click' ([ordered]@{ vm = 'vm1'; x = 10; y = 20; button = 'right' })
    $null = Tool 'vm_click' ([ordered]@{ vm = 'vm1'; x = 10; y = 20; double = $true; window = '131234' })
    $null = Tool 'vm_scroll' ([ordered]@{ vm = 'vm1'; x = 1; y = 2; notches = -3; horizontal = $true })
    $null = Tool 'vm_drag' ([ordered]@{ vm = 'vm1'; x1 = 1; y1 = 2; x2 = 30; y2 = 40 })
    $null = Tool 'vm_type' ([ordered]@{ vm = 'vm1'; text = 'two words --and "a quote"' })
    $null = Tool 'vm_key' ([ordered]@{ vm = 'vm1'; keys = 'ctrl+s' })
    $null = Tool 'vm_clipboard_set' ([ordered]@{ vm = 'vm1'; text = 'clip it' })
    $calls = Calls
    Check (($calls[0] -join ' ') -eq 'click --json --right vm1 10 20' -and ($calls[1] -join ' ') -eq 'click --json --double --window 131234 vm1 10 20' -and
           ($calls[2] -join ' ') -eq 'scroll --json --horizontal vm1 1 2 -3' -and ($calls[3] -join ' ') -eq 'drag --json vm1 1 2 30 40' -and
           $calls[4].Count -eq 4 -and $calls[4][3] -ceq 'two words --and "a quote"' -and ($calls[5] -join ' ') -eq 'key --json vm1 ctrl+s' -and
           ($calls[6] -join '|') -eq 'clipboard|--json|vm1|set|clip it') "the input tools hand their words on: $((0..6 | ForEach-Object { $calls[$_] -join '|' }) -join '  //  ')"
    $r = Tool 'vm_scroll' ([ordered]@{ vm = 'vm1'; x = 1; y = 2; notches = 0 })
    Check ($r.Answer.result.isError -eq $true) 'zero notches are refused'

    # ---- what a caller sends is data, never code and never an option (host-safety review 2026-12-03) ----
    # PowerShell reads U+2018/U+2019 as quote characters too: text with them must arrive as it is and run nothing.
    $marker = Join-Path $area 'injected.txt'
    $smart = "don" + [char]0x2019 + "t; Set-Content -LiteralPath '" + $marker + "' -Value x; " + [char]0x2018 + "tail' `$(1+1) ``n"
    Reset
    $r = Tool 'vm_type' ([ordered]@{ vm = 'vm1'; text = $smart })
    $calls = Calls
    Check ($r.Answer.result.isError -eq $false -and $calls.Count -eq 1 -and $calls[0][3] -ceq $smart -and -not (Test-Path -LiteralPath $marker)) "text with every kind of quote, a subexpression and a backtick arrives as it is and runs nothing: $($calls[0][3])"
    Reset
    $r = Tool 'vm_exec' ([ordered]@{ vm = 'vm1'; command = $smart })
    Check ((Calls)[0][-1] -ceq $smart -and -not (Test-Path -LiteralPath $marker)) 'the same for a command line'
    Reset
    foreach ($bad in @('--output=C:\x.png', '-d', 'C:\Users\x:rw', 'a\b', 'a/b', 'vm:1', ' vm1', ('x' * 65))) {
        $r = Tool 'vm_screenshot' ([ordered]@{ vm = $bad })
        Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) "a vm that could be read as an option or a path is refused before anything runs: '$bad'"
    }
    $r = Tool 'vm_stop' ([ordered]@{ vm = '--trial' })
    Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) 'vm_stop with an option in place of the VM stops nothing'
    $r = Tool 'vm_mount' ([ordered]@{ vm = (Join-Path $outside 'x') + ':rw'; path = $allowed })
    Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) 'vm_mount with a path in place of the VM mounts nothing'
    $r = Tool 'vm_key' ([ordered]@{ vm = 'vm1'; keys = '--window=1' })
    Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) 'keys that are no key names are refused'
    $r = Tool 'vm_click' ([ordered]@{ vm = 'vm1'; x = 1; y = 2; window = '12 --right' })
    Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) 'a window that is not HWND or HWND:PID is refused'
    $r = Tool 'vm_exec' ([ordered]@{ vm = 'vm1'; command = 'a'; encoding = 'utf8 --wait' })
    Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) 'an encoding that is no encoding is refused'
    foreach ($bad in @('C:\out\..', 'C:\out\.\x', 'C:\out\..\..\x', 'relative\x', 'C:/out/../x')) {
        $r = Tool 'vm_copy_from' ([ordered]@{ vm = 'vm1'; vm_path = $bad; host_path = (Join-Path $allowed 'sub') })
        Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) "a vm_path with . or .. parts, or not a full path, is refused: $bad"
    }
    $r = Tool 'vm_clipboard_set' ([ordered]@{ vm = 'vm1'; text = ('x' * 40000) })
    Check ($r.Answer.result.isError -eq $true -and [string]$r.Answer.result.content[0].text -match 'too much text' -and -not (Calls).Count) 'more text than one call carries is refused with a plain message'

    # ---- text from a VM and a few more words that must not become options (host-safety review 2026-12-04) ----
    $r = Tool 'vm_exec' ([ordered]@{ vm = 'vm1'; command = 'esc-test' })
    $text = [string]$r.Answer.result.content[0].text
    Check ($text -match 'a\[2Jbc' -and $text -match 'ef' -and $text -notmatch '[\x00-\x08\x0b\x0c\x0e-\x1f\u202e]') "what a program in the VM printed reaches the AI tool without escape, bell or text-reordering characters: $($text -replace '\s+', ' ')"
    Reset
    foreach ($bad in 'get', 'set') {
        $r = Tool 'vm_clipboard_get' ([ordered]@{ vm = $bad })
        Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) "a VM named like the clipboard action is refused: $bad"
    }
    $r = Tool 'vm_run' ([ordered]@{ name = '-Exe' })
    Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) 'vm_run with an option in place of the name starts nothing'
    $r = Tool 'vm_run' ([ordered]@{ network_allow = @('github.com', '--trial') })
    Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) 'vm_run with an option among the allowed sites starts nothing'
    $r = Tool 'vm_exec' ([ordered]@{ vm = 'vm1'; command = 'a'; cwd = '--wait' })
    Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) 'a cwd that is no full path in the VM is refused'

    # ---- paths of this PC: only inside the allowed folder ----
    Reset
    $r = Tool 'vm_copy_to' ([ordered]@{ vm = 'vm1'; host_path = (Join-Path $allowed 'sub\..\in.csv'); vm_path = 'C:\Users\Public\in.csv' })
    $calls = Calls
    Check ($r.Answer.result.isError -eq $false -and ($calls[0] -join '|') -eq "cp|--json|$(Join-Path $allowed 'in.csv')|vm1:C:\Users\Public\in.csv") "vm_copy_to inside the allowed folder runs cp with the resolved path: $($calls[0] -join '|')"
    Reset
    $r = Tool 'vm_copy_from' ([ordered]@{ vm = 'vm1'; vm_path = 'C:\out\r.txt'; host_path = (Join-Path $allowed 'r.txt') })
    Check (((Calls)[0] -join '|') -eq "cp|--json|vm1:C:\out\r.txt|$(Join-Path $allowed 'r.txt')") 'vm_copy_from runs cp the other way'
    Reset
    $r = Tool 'vm_copy_to' ([ordered]@{ vm = 'vm1'; host_path = (Join-Path $outside 'x.txt'); vm_path = 'C:\x.txt' })
    Check ($r.Answer.result.isError -eq $true -and [string]$r.Answer.result.content[0].text -match 'outside' -and -not (Calls).Count) 'a path outside the allowed folder is refused and the command line is not run'
    $r = Tool 'vm_copy_from' ([ordered]@{ vm = 'vm1'; vm_path = 'C:\x'; host_path = (Join-Path $allowed '..\outside\x.txt') })
    Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) 'a path that leaves the allowed folder with .. is refused'
    $r = Tool 'vm_mount' ([ordered]@{ vm = 'vm1'; path = 'relative\path' })
    Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) 'a relative path is refused'
    & cmd.exe /c "mklink /J `"$(Join-Path $allowed 'link')`" `"$outside`"" | Out-Null
    if (Test-Path -LiteralPath (Join-Path $allowed 'link')) {
        $r = Tool 'vm_copy_from' ([ordered]@{ vm = 'vm1'; vm_path = 'C:\x'; host_path = (Join-Path $allowed 'link\x.txt') })
        Check ($r.Answer.result.isError -eq $true -and [string]$r.Answer.result.content[0].text -match 'link' -and -not (Calls).Count) 'a path through a junction is refused'
    } else { 'skip a junction could not be made here' }
    Reset
    $r = Tool 'vm_mount' ([ordered]@{ vm = 'vm1'; path = $allowed; writable = $true })
    Check (((Calls)[0] -join '|') -eq "mount|--json|vm1|${allowed}:rw" -and $r.Answer.result.isError -eq $false -and [string]$r.Answer.result.content[0].text -match 'Mounted') 'vm_mount: the command line''s own text when it prints no JSON'
    Reset
    $r = Tool 'vm_run' ([ordered]@{ name = 'a b'; memory_gb = 8; resolution = '1920x1080'; desktop = $false; network_allow = @('github.com', '*.example.org')
                                    mounts = @([ordered]@{ path = $allowed }, [ordered]@{ path = (Join-Path $allowed 'sub'); writable = $true }) })
    $calls = Calls
    Check ($calls.Count -eq 2 -and ($calls[0] -join '|') -eq 'ps|--json' -and
           ($calls[1] -join '|') -eq "run|--json|-d|--name|a b|-m|8g|--resolution|1920x1080|--no-desktop|--network|proxy|--allow|github.com,*.example.org|-v|$allowed|-v|$(Join-Path $allowed 'sub'):rw") "vm_run counts the running VMs, then hands every option on: $($calls[1] -join '|')"
    Reset
    $r = Tool 'vm_run' ([ordered]@{ mounts = @([ordered]@{ path = $outside }) })
    Check ($r.Answer.result.isError -eq $true -and -not (Calls).Count) 'vm_run with a mount outside the allowed folder starts nothing'
    # 2026-12-08: the answer names the desktop's state; wait_desktop asks the command line to wait for it.
    Reset
    $r = Tool 'vm_run' ([ordered]@{ name = 'w' }) ([ordered]@{ progressToken = 'new-desktop' })
    Check ($r.Notes.Count -ge 1 -and $r.Notes[0].method -eq 'notifications/progress' -and
           $r.Notes[0].params.progressToken -eq 'new-desktop' -and $r.Notes[0].params.progress -eq 1 -and
           $r.Notes[0].params.message -match 'Checking the VM start request') 'vm_run acknowledges the request separately from its result'
    $content = @($r.Answer.result.content)
    Check ($r.Answer.result.isError -eq $false -and ([string]$content[0].text | ConvertFrom-Json).desktop -eq 'preparing' -and $content.Count -eq 2 -and [string]$content[1].text -match 'wait_desktop' -and
           ((Calls)[1] -join '|') -eq 'run|--json|-d|--name|w|--resolution|1280x800') "vm_run says so when its desktop is still being prepared: $([string]$content[0].text)"
    # 2026-12-10: a VM whose caller names no size gets 1280x800 (the VM's own 640x480 is too small for an agent), and
    # the descriptions say that a size makes the answer wait for the desktop.
    Check ($runTool.inputSchema.properties.resolution.description -match 'default 1280x800' -and $runTool.inputSchema.properties.resolution.description -match 'waits' -and
           $runTool.inputSchema.properties.wait_desktop.description -notmatch 'as soon as' -and $runTool.description -match '1280x800') 'vm_run says its default size and that a size waits for the desktop'
    Reset
    $r = Tool 'vm_run' ([ordered]@{ name = 'w'; wait_desktop = $true })
    $content = @($r.Answer.result.content)
    Check (((Calls)[1] -join '|') -eq 'run|--json|-d|--name|w|--resolution|1280x800|--wait-desktop' -and $content.Count -eq 1 -and ([string]$content[0].text | ConvertFrom-Json).desktop -eq 'ready') "vm_run with wait_desktop hands --wait-desktop on: $((Calls)[1] -join '|')"
    Reset
    $r = Tool 'vm_run' ([ordered]@{ desktop = $false; wait_desktop = $true })
    Check ($r.Answer.result.isError -eq $true -and [string]$r.Answer.result.content[0].text -match 'wait_desktop' -and -not (Calls).Count) 'wait_desktop for a VM without a desktop is refused before anything runs'
    # 2026-12-10: kept VMs. keep makes one (it needs a kept VM's name), vm_start runs it again, and this server
    # deletes none unless it was started with -AllowKeptRemove.
    $startTool = @($tools | Where-Object { $_.name -eq 'vm_start' })[0]
    Check ($runTool.inputSchema.properties.keep.type -eq 'boolean' -and ($startTool.inputSchema.required -join ',') -eq 'name' -and $startTool.inputSchema.properties.memory_gb.description -match 'at most 128' -and
           @($tools | Where-Object { $_.name -eq 'vm_stop' })[0].description -match 'kept VM' -and $names -notcontains 'vm_remove') 'vm_run has keep, vm_start takes the name, vm_stop says what happens to a kept VM, and vm_remove is not offered'
    Reset
    $r = Tool 'vm_run' ([ordered]@{ name = 'dev'; keep = $true; memory_gb = 8 })
    Check ($r.Answer.result.isError -eq $false -and ((Calls)[0] -join '|') -eq 'ps|--json' -and ((Calls)[1] -join '|') -eq 'run|--json|-d|--keep|--name|dev|-m|8g|--resolution|1280x800') "vm_run with keep hands --keep and the name on: $((Calls)[1] -join '|')"
    Reset
    $r = Tool 'vm_run' ([ordered]@{ keep = $true })
    $r2 = Tool 'vm_run' ([ordered]@{ name = 'My VM'; keep = $true })
    $r3 = Tool 'vm_run' ([ordered]@{ name = '--trial'; keep = $true })
    Check ($r.Answer.result.isError -eq $true -and $r2.Answer.result.isError -eq $true -and $r3.Answer.result.isError -eq $true -and [string]$r2.Answer.result.content[0].text -match 'a-z' -and -not (Calls).Count) 'keep without a name, or with one that is no kept VM name, starts nothing'
    Reset
    $r = Tool 'vm_start' ([ordered]@{ name = 'dev'; resolution = '1280x720'; mounts = @([ordered]@{ path = $allowed }) }) ([ordered]@{ progressToken = 'kept-desktop' })
    Check ($r.Notes.Count -ge 1 -and $r.Notes[0].params.progressToken -eq 'kept-desktop' -and
           $r.Notes[0].params.progress -eq 1) 'vm_start acknowledges the request with its own token'
    $content = @($r.Answer.result.content)
    Check ($r.Answer.result.isError -eq $false -and ((Calls)[0] -join '|') -eq 'ps|--json' -and ((Calls)[1] -join '|') -eq "start|dev|--json|-d|--resolution|1280x720|-v|$allowed" -and
           ([string]$content[0].text | ConvertFrom-Json).kept -eq 'dev' -and $content.Count -eq 2 -and [string]$content[1].text -match 'wait_desktop') "vm_start counts the running VMs, then starts the kept VM with this start's options: $((Calls)[1] -join '|')"
    Reset
    $withoutToken = Tool 'vm_start' ([ordered]@{ name = 'dev' })
    Check (-not $withoutToken.Notes.Count) 'vm_start has no progress messages unless requested'
    Check (((Calls)[1] -join '|') -eq 'start|dev|--json|-d|--resolution|1280x800') "vm_start without a size gets the default one too: $((Calls)[1] -join '|')"
    Reset
    $r = Tool 'vm_start' ([ordered]@{ name = '-Exe' })
    $r2 = Tool 'vm_start' ([ordered]@{})
    $r3 = Tool 'vm_start' ([ordered]@{ name = 'dev'; mounts = @([ordered]@{ path = $outside }) })
    Check ($r.Answer.result.isError -eq $true -and $r2.Answer.result.isError -eq $true -and $r3.Answer.result.isError -eq $true -and -not (Calls).Count) 'vm_start with an option in place of the name, without a name or with a mount outside the allowed folder starts nothing'
    $r = Tool 'vm_remove' ([ordered]@{ name = 'dev' })
    Check ($r.Answer.error.code -eq -32602 -and -not (Calls).Count) 'a server started without -AllowKeptRemove has no vm_remove: the call is an unknown tool and nothing runs'
} finally {
    try { $process.StandardInput.Close() } catch { }
    if (-not $process.WaitForExit(10000)) { try { $process.Kill() } catch { } }
    $link = Join-Path $allowed 'link'
    if (Test-Path -LiteralPath $link) { [IO.Directory]::Delete($link) }
}
Check ($process.ExitCode -eq 0) "the server ends when its input ends (exit $($process.ExitCode)); its stderr: $(([string]$errTask.Result).Trim())"

# ---- a server started without -AllowHostPath opens no folder of this PC; -MaxVms caps vm_run ----
$info.Arguments = "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$server`" -Launcher `"$launcher`" -MaxVms 1 -AllowKeptRemove -AllowHostPath `"$env:windir;$env:ProgramData\x`""
$info.EnvironmentVariables['WINTAINER_MCP_ALLOW_HOST_PATH'] = ''
$process = [Diagnostics.Process]::Start($info)
$errTask = $process.StandardError.ReadToEndAsync()
try {
    $r = Tool 'vm_copy_to' ([ordered]@{ vm = 'vm1'; host_path = 'C:\Windows\win.ini'; vm_path = 'C:\x.ini' })
    Check ($r.Answer.result.isError -eq $true -and [string]$r.Answer.result.content[0].text -match 'AllowHostPath') 'Windows and ProgramData are never allowed folders: with only those given, every path is refused, with how to allow one'
    $r = Tool 'vm_run' ([ordered]@{ name = 'second' })
    Check ($r.Answer.result.isError -eq $true -and [string]$r.Answer.result.content[0].text -match 'MaxVms') 'vm_run starts no VM beyond -MaxVms (the stand-in lists one running VM)'
    Reset
    $r = Tool 'vm_start' ([ordered]@{ name = 'dev' })
    Check ($r.Answer.result.isError -eq $true -and [string]$r.Answer.result.content[0].text -match 'MaxVms' -and (Calls).Count -eq 1) 'nor does vm_start'
    # -AllowKeptRemove: vm_remove is offered, and removes only what the command line lists as a kept VM.
    $r = Ask 7 'initialize' ([ordered]@{ protocolVersion = '2025-06-18'; capabilities = @{}; clientInfo = @{ name = 'test'; version = '1' } })
    $said = [string]$r.Answer.result.instructions
    $r = Ask 8 'tools/list' $null
    $removeTool = @($r.Answer.result.tools | Where-Object { $_.name -eq 'vm_remove' })[0]
    Check (@($r.Answer.result.tools).Count -eq 19 -and ($removeTool.inputSchema.required -join ',') -eq 'name' -and $removeTool.description -match 'cannot be brought back' -and $said -match 'vm_remove deletes') 'with -AllowKeptRemove the server offers vm_remove and says so'
    Reset
    $r = Tool 'vm_remove' ([ordered]@{ name = 'dev' })
    Check ($r.Answer.result.isError -eq $false -and (Calls).Count -eq 2 -and ((Calls)[0] -join '|') -eq 'ps|--json' -and ((Calls)[1] -join '|') -eq 'rm|--json|dev' -and
           ([string]$r.Answer.result.content[0].text | ConvertFrom-Json).removed -eq $true) "vm_remove looks the kept VM up, then hands its name to rm: $((Calls)[1] -join '|')"
    Reset
    $r = Tool 'vm_remove' ([ordered]@{ name = 'web' })
    Check ($r.Answer.result.isError -eq $true -and (Calls).Count -eq 1 -and [string]$r.Answer.result.content[0].text -match 'no kept VM') 'a name that is no kept VM is not handed to rm (rm would stop a VM of that name)'
    Reset
    $r = Tool 'vm_remove' ([ordered]@{ name = '--trial' })
    $r2 = Tool 'vm_remove' ([ordered]@{ name = 'abc123' })
    Check ($r.Answer.result.isError -eq $true -and $r2.Answer.result.isError -eq $true -and -not @((Calls) | Where-Object { $_[0] -eq 'rm' }).Count) 'an option in place of the name, or the id of a running VM, removes nothing'
} finally {
    try { $process.StandardInput.Close() } catch { }
    if (-not $process.WaitForExit(10000)) { try { $process.Kill() } catch { } }
}

# ---- limits a person sets when starting the server (2026-12-08) ----
$info.Arguments = "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$server`" -Launcher `"$launcher`" -MaxVms 2 -MaxMemoryGb 2 -ExecDefaultSeconds 30 -ExecMaxSeconds 60 -ToolLimitSeconds 8"
$process = [Diagnostics.Process]::Start($info)
$errTask = $process.StandardError.ReadToEndAsync()
$holder = $null
try {
    $r = Ask 1 'initialize' ([ordered]@{ protocolVersion = '2025-06-18'; capabilities = @{}; clientInfo = @{ name = 'test'; version = '1' } })
    $said = [string]$r.Answer.result.instructions
    Check ($said -match 'at most 2 VM' -and $said -match 'up to 2 GB' -and $said -match 'gets 30 s' -and $said -match 'at most 60 s') "the instructions state the limits the server was started with: $said"
    $r = Ask 2 'tools/list' $null
    $execTool = @($r.Answer.result.tools | Where-Object { $_.name -eq 'vm_exec' })[0]
    $runTool = @($r.Answer.result.tools | Where-Object { $_.name -eq 'vm_run' })[0]
    Check ($execTool.inputSchema.properties.timeout_seconds.description -match 'default 30, at most 60' -and $runTool.inputSchema.properties.memory_gb.description -match 'default 2, at most 2' -and
           $runTool.description -match 'no more than 2 VM') 'so do the tool descriptions'
    Reset
    $null = Tool 'vm_exec' ([ordered]@{ vm = 'vm1'; command = 'whoami' })
    Check (((Calls)[0][0..4] -join ' ') -eq 'exec --json --cmdline --timeout 30') "-ExecDefaultSeconds: a program without a time of its own gets that many seconds: $((Calls)[0] -join ' ')"
    Reset
    $r = Tool 'vm_exec' ([ordered]@{ vm = 'vm1'; command = 'whoami'; timeout_seconds = 61 })
    Check ($r.Answer.result.isError -eq $true -and [string]$r.Answer.result.content[0].text -match 'from 1 to 60' -and -not (Calls).Count) "-ExecMaxSeconds: a longer time is refused with the range: $([string]$r.Answer.result.content[0].text)"
    $null = Tool 'vm_exec' ([ordered]@{ vm = 'vm1'; command = 'whoami'; timeout_seconds = 60 })
    Check (((Calls)[0][0..4] -join ' ') -eq 'exec --json --cmdline --timeout 60') 'the longest time itself is taken'
    Reset
    $r = Tool 'vm_run' ([ordered]@{ name = 'small' })
    Check (((Calls)[1] -join '|') -eq 'run|--json|-d|--name|small|-m|2g|--resolution|1280x800') "-MaxMemoryGb below 4: a VM without a memory of its own gets that much: $((Calls)[1] -join '|')"
    Reset
    $r = Tool 'vm_run' ([ordered]@{ memory_gb = 3 })
    Check ($r.Answer.result.isError -eq $true -and [string]$r.Answer.result.content[0].text -match 'from 1 to 2' -and -not (Calls).Count) "-MaxMemoryGb: more memory is refused before anything runs: $([string]$r.Answer.result.content[0].text)"
    # The command line ends, a program it left running holds its output pipe: the answer does not wait for it.
    Reset
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $r = Tool 'vm_windows' ([ordered]@{ vm = 'holder' })
    $took = $clock.Elapsed.TotalSeconds
    $holder = Get-Holder
    Check ($r.Answer -and $r.Answer.result.isError -eq $false -and ([string]$r.Answer.result.content[0].text | ConvertFrom-Json).ok -eq $true -and $took -lt 20 -and $holder -and -not $holder.HasExited) "a program the command line left running, holding its output pipe, does not hold the answer back (answered after $([int]$took) s, the program still runs)"
    # A call over a time limit set small: ended and answered as such, and the server goes on serving.
    $clock.Restart()
    $r = Tool 'vm_windows' ([ordered]@{ vm = 'hang' })
    $took = $clock.Elapsed.TotalSeconds
    Check ($r.Answer -and $r.Answer.result.isError -eq $true -and [string]$r.Answer.result.content[0].text -match 'did not end within 8 s' -and $took -lt 28) "-ToolLimitSeconds 8: a call that hangs is ended and answered as such (took $([int]$took) s)"
    $r = Tool 'vm_list' ([ordered]@{})
    Check ($r.Answer -and $r.Answer.result.isError -eq $false) 'the server serves the next call after that'
} finally {
    try { $process.StandardInput.Close() } catch { }
    if (-not $process.WaitForExit(10000)) { try { $process.Kill() } catch { } }
}
# The holder got the command line's pipes, not the server's own line to its caller: that line reaches its end when
# the server ends, while the holder still runs.
$errSeen = $errTask.Wait(10000)
$outEnd = $process.StandardOutput.ReadToEndAsync()
$outSeen = $outEnd.Wait(10000)
Check ($process.HasExited -and $errSeen -and $outSeen -and $holder -and -not $holder.HasExited) "what the command line leaves running does not get the server's own pipes: the server's output and its stderr ended with the server (output: $outSeen, stderr: $errSeen)"
Stop-Holder $holder
Check ($errTask.Wait(20000) -and [string]$errTask.Result -match 'still holds its output pipe') "the server notes the held pipe on its stderr: $(if ($errTask.IsCompleted) { ([string]$errTask.Result).Trim() -replace '\s+', ' ' })"

# ---- what ends with a call that ran over its time (2026-12-07) ----
# The server's own functions, taken out of its text; the processes below are this test's own.
$tokens = $null; $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($server, [ref]$tokens, [ref]$errors)
foreach ($name in 'Test-KeptRunning', 'Get-TreeToStop', 'Stop-ProcessTree', 'ConvertTo-Data', 'Invoke-Launcher') {
    $f = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true)
    . ([scriptblock]::Create($f.Extent.Text))
}
foreach ($name in 'childScript', 'childArguments') {
    $a = $ast.Find({ param($n) $n -is [Management.Automation.Language.AssignmentStatementAst] -and $n.Left.Extent.Text -eq ('$' + $name) }, $true)
    . ([scriptblock]::Create($a.Extent.Text))
}
Check (-not @($tokens | Where-Object { $_.Kind -ne 'Comment' -and $_.Text -match 'taskkill' }).Count) 'the server does not call taskkill, which goes by process ids alone'
$t0 = New-Object DateTime(2026, 12, 7, 10, 0, 0, [DateTimeKind]::Utc)
function P([long]$id, [long]$parent, [double]$seconds, [string]$name, [string]$line) {
    return [pscustomobject]@{ ProcessId = $id; ParentProcessId = $parent; CreationDate = $t0.AddSeconds($seconds); Name = $name; CommandLine = $line }
}
$fake = @(
    (P 0 0 -90000 'System Idle Process' ''),
    (P 100 50 0 'powershell.exe' 'powershell.exe -EncodedCommand x'),
    (P 200 100 1 'powershell.exe' 'powershell.exe -File core.ps1'),
    (P 300 200 2 'dbictl.exe' '"C:\p\dbictl.exe" workspace control --root C:\r --id a --action f.json'),
    (P 400 100 -3600 'notepad.exe' 'notepad.exe'),
    (P 401 400 5 'cmd.exe' 'cmd.exe'),
    (P 500 300 3 'dbictl.exe' '"C:\p\dbictl.exe" workspace serve --native-context --root "C:\r"'),
    (P 501 500 4 'GuestControl.exe' 'GuestControl.exe --x'),
    (P 600 200 3 'dbictl.exe' '"C:\p\dbictl.exe" workspace viewer --root "C:\r" --id a --console --hidden'),
    (P 610 200 3 'dbictl.exe' 'C:\p\dbictl.exe workspace desktop-logon --root "C:\r" --id a'),
    (P 700 200 3 'dbictl.exe' ''),
    (P 800 300 3 'DbiView.exe' 'DbiView.exe --id a'),
    (P 900 200 3 'Robocopy.exe' 'robocopy a b /E'),
    (P 950 200 3 'dbictl.exe' '"C:\p\dbictl.exe" workspace start --root C:\r --label "workspace serve"'),
    (P 1000 4 3 'svchost.exe' 'svchost.exe -k x')
)
$list = Get-TreeToStop @([pscustomobject]@{ Id = 100; Started = $t0 }) $fake
$got = @($list | ForEach-Object { [long]$_.ProcessId } | Sort-Object) -join ','
Check ($got -eq '200,300,900,950') "ended with a call: what it started and no more - not an older process that names its id (400, 401), not the broker, a viewer, a desktop logon, a window or what they started (500, 501, 600, 610, 800), not a dbictl whose command line cannot be read (700): $got"
$later = @($fake | Where-Object { $_.ProcessId -notin 200, 300 }) + @((P 310 300 6 'cmd.exe' 'cmd.exe'), (P 320 300 1 'cmd.exe' 'cmd.exe'))
$list = Get-TreeToStop @([pscustomobject]@{ Id = 100; Started = $t0 }, [pscustomobject]@{ Id = 300; Started = $t0.AddSeconds(2) }) $later
$got = @($list | ForEach-Object { [long]$_.ProcessId } | Sort-Object) -join ','
Check ($got -eq '310') "a later look finds what an ended process had started meanwhile (310), again not an older one that names its id (320): $got"
$list = Get-TreeToStop @([pscustomobject]@{ Id = 100; Started = $t0 }) @()
Check (-not @($list).Count) 'no list of processes, nothing to end'

# The server's own function with a command line that leaves a pipe holder (the stand-in's "holder"): it returns when
# the command line has ended, with all the command line wrote, and says that a pipe was held.
$clock = [Diagnostics.Stopwatch]::StartNew()
$r = Invoke-Launcher @('windows', '--json', 'holder') $null 60
$took = $clock.Elapsed.TotalSeconds
$holder = Get-Holder
Check ($r.PipeHeld -eq $true -and $r.TimedOut -eq $false -and $r.Code -eq 0 -and $r.Json.ok -eq $true -and $took -lt 20 -and $holder -and -not $holder.HasExited) "Invoke-Launcher returns the command line's answer and exit code although a program it left running holds the pipe (after $([int]$took) s; held: $($r.PipeHeld))"
Stop-Holder $holder
$r = Invoke-Launcher @('ps', '--json') $null 60
Check ($r.PipeHeld -eq $false -and $r.Json.ok -eq $true -and $r.Code -eq 0) 'a command line that leaves nothing running is not marked so'

# A real call over its time: the stand-in starts a program shaped like the broker (a copy of cmd.exe named
# dbictl.exe, run as "workspace serve") and a second PowerShell that sleeps, then waits for that one.
$shell = Join-Path $PSHOME 'powershell.exe'
$fakeBroker = Join-Path $area 'dbictl.exe'
Copy-Item -LiteralPath (Join-Path $env:windir 'System32\cmd.exe') -Destination $fakeBroker
$record = Join-Path $area 'hang.json'
$hang = @'
$broker = Start-Process -FilePath '@BROKER@' -ArgumentList 'workspace', 'serve' -WindowStyle Hidden -PassThru
$i = New-Object Diagnostics.ProcessStartInfo
$i.FileName = '@SHELL@'
$i.Arguments = '-NoProfile -NonInteractive -Command "Start-Sleep -Seconds 300"'
$i.UseShellExecute = $false
$sleeper = [Diagnostics.Process]::Start($i)
$me = [Diagnostics.Process]::GetCurrentProcess()
[IO.File]::WriteAllText('@RECORD@', ('{"root":' + $PID + ',"root_started":' + $me.StartTime.ToFileTimeUtc() + ',"broker":' + $broker.Id + ',"sleeper":' + $sleeper.Id + ',"sleeper_started":' + $sleeper.StartTime.ToFileTimeUtc() + '}'))
[Console]::Error.WriteLine('ready')
$sleeper.WaitForExit()
'@.Replace('@BROKER@', ($fakeBroker -replace "'", "''")).Replace('@SHELL@', ($shell -replace "'", "''")).Replace('@RECORD@', ($record -replace "'", "''"))
$Launcher = Join-Path $area 'hang-launcher.ps1'
[IO.File]::WriteAllText($Launcher, $hang, (New-Object Text.UTF8Encoding($true)))
$bystanderInfo = New-Object Diagnostics.ProcessStartInfo
$bystanderInfo.FileName = $shell
$bystanderInfo.Arguments = '-NoProfile -NonInteractive -Command "Start-Sleep -Seconds 300"'
$bystanderInfo.UseShellExecute = $false
$bystanderInfo.CreateNoWindow = $true
$bystander = [Diagnostics.Process]::Start($bystanderInfo)
$brokerProcess = $null
# The test's own copy of cmd.exe is known by where it runs from (the folder's name is this test's alone), whatever
# spelling the folders above it have.
$brokerSuffix = '\' + (Split-Path $area -Leaf) + '\dbictl.exe'
# Ends a process only when it is the one meant: opened first, then compared (its start time, or the file it runs
# from), then ended through that same handle - an id Windows handed to somebody else is left alone.
function Stop-Own([int]$id, [long]$started, [string]$pathSuffix) {
    $one = $null
    try {
        $one = [Diagnostics.Process]::GetProcessById($id)
        $null = $one.Handle
        $mine = if ($pathSuffix) { ([string]$one.MainModule.FileName).EndsWith($pathSuffix, [StringComparison]::OrdinalIgnoreCase) } else { $one.StartTime.ToFileTimeUtc() -eq $started }
        if ($mine) { $one.Kill(); $null = $one.WaitForExit(10000) }
    } catch { }
    finally { if ($one) { $one.Dispose() } }
}
try {
    $seen = New-Object Collections.ArrayList
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $r = Invoke-Launcher @('hang') { param($line) $null = $seen.Add($line) } 20
    $took = $clock.Elapsed.TotalSeconds
    Check ($r.TimedOut -eq $true -and $r.Code -eq 1 -and $null -eq $r.Json -and [string]$r.Err -match 'ended in the middle' -and $took -lt 90) "a call over its time is ended and answered as such, without waiting for what it started (limit 20 s, took $([int]$took) s; exit $($r.Code); $(([string]$r.Err).Trim() -replace '\s+', ' '))"
    Check ($r -isnot [array]) 'ending the processes adds nothing to the answer'
    if (($seen -contains 'ready') -and (Test-Path -LiteralPath $record)) {
        $ids = Get-Content -LiteralPath $record -Raw | ConvertFrom-Json
        $brokerProcess = Get-Process -Id ([int]$ids.broker) -ErrorAction SilentlyContinue
        $gone = $true
        for ($i = 0; $i -lt 40; $i++) {
            $gone = -not (@(Get-Process -Id ([int]$ids.root), ([int]$ids.sleeper) -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -eq 'powershell' }).Count)
            if ($gone) { break }
            Start-Sleep -Milliseconds 250
        }
        Check $gone 'the child PowerShell and the program it was waiting for are ended'
        Check ($brokerProcess -and -not $brokerProcess.HasExited -and ([string]$brokerProcess.Path).EndsWith($brokerSuffix, [StringComparison]::OrdinalIgnoreCase)) 'a program run as "dbictl workspace serve" (the broker) is left running'
        Check (-not $bystander.HasExited) 'a process the call did not start is left running'
    } else { "skip the stand-in was not ready within the limit, so which processes ended was not looked at (lines: $($seen -join ' | '))" }
} finally {
    try { if (-not $bystander.HasExited) { $bystander.Kill() } } catch { }
    # The copy of cmd.exe, whether or not the stand-in got as far as writing its record: every process that runs
    # from this test's folder.
    foreach ($left in @(Get-CimInstance -ClassName Win32_Process -Filter "Name = 'dbictl.exe'" -ErrorAction SilentlyContinue)) {
        if (([string]$left.ExecutablePath).EndsWith($brokerSuffix, [StringComparison]::OrdinalIgnoreCase)) { Stop-Own ([int]$left.ProcessId) 0 $brokerSuffix }
    }
    # The two PowerShells, should the server's code have left one (a failed check above): by id and start time.
    if (Test-Path -LiteralPath $record) {
        try {
            $ids = Get-Content -LiteralPath $record -Raw | ConvertFrom-Json
            Stop-Own ([int]$ids.root) ([long]$ids.root_started) ''
            Stop-Own ([int]$ids.sleeper) ([long]$ids.sleeper_started) ''
        } catch { }
    }
}
for ($i = 0; $i -lt 20 -and (Test-Path -LiteralPath $area); $i++) {
    try { [IO.Directory]::Delete($area, $true) } catch { Start-Sleep -Milliseconds 500 }
}
Check (-not (Test-Path -LiteralPath $area)) "the test's folder is removed again: $area"
"failures: $fail"
if ($fail) { exit 2 }
