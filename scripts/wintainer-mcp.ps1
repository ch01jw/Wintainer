<#
.SYNOPSIS
  Wintainer MCP server (2026-12-03): lets an AI tool that speaks the Model Context Protocol start VMs, run programs
  in them, look at their screens and send clicks and keys. It speaks MCP over stdin/stdout (one JSON-RPC message
  per line) and does its work by running the wintainer command line next to it with --json.
.DESCRIPTION
  Register it in the AI tool as a stdio server, for example:
      command: powershell.exe
      args:    -NoProfile -ExecutionPolicy Bypass -File C:\path\to\wintainer-mcp.ps1 -AllowHostPath C:\work
  The AI tool must run as administrator (start it from an administrator terminal): Wintainer itself needs that, and
  this server has exactly the rights of the tool that starts it. Without them every tool call answers with the
  command line's own message.
  -AllowHostPath  Folders of this PC that vm_copy_to, vm_copy_from, vm_mount and vm_run's mounts may use (several:
                  separated by ';'). Without it those tools refuse every path of this PC: the VM is the place the AI
                  works in, and this server runs elevated, so nothing of this PC is opened to it unless a person
                  names it here. A path through a link (junction, symbolic link) is refused.
  -MaxOutputChars How much of a program's stdout and of its stderr vm_exec returns (default 60000 each; the middle
                  is cut out of longer output).
  Limits a person sets when registering the server (the AI tool cannot change them; the tool descriptions it reads
  state them):
  -MaxVms         vm_run starts no VM while this many already run (default 4, 1 to 64).
  -MaxMemoryGb    The most memory vm_run gives one VM (default 128, 1 to 128). Below 4, a VM whose caller names no
                  memory gets this much instead of the command line's 4 GB.
  -AllowKeptRemove  Offers vm_remove, which deletes a kept VM together with its disk (what was installed and
                  written in it is gone). Without this switch the AI tool can make, stop and start kept VMs but
                  never delete one: a person does that with the command line (rm NAME).
  -ExecDefaultSeconds  How long a program run by vm_exec may take when the caller names no time (default 120).
  -ExecMaxSeconds      The longest time a caller may ask vm_exec for (default 3600, up to 86400).
  Time limits: after this many seconds the server ends the tool's command line and answers that it did (the VM,
  its broker and what runs in the VM go on):
  -RunLimitSeconds         vm_run (default 7200: the first start on a PC prepares an image)
  -StopLimitSeconds        vm_stop (default 900)
  -CopyLimitSeconds        vm_copy_to, vm_copy_from (default 3600)
  -ScreenshotLimitSeconds  vm_screenshot (default 300)
  -MountLimitSeconds       vm_mount (default 300)
  -ToolLimitSeconds        every other tool: vm_list, vm_windows, clicks, keys, the clipboard (default 120)
  vm_exec waits for the program's own time (above) and three minutes more.
  What a caller sends never becomes PowerShell code: the words for the command line go to the child process as
  data (an environment variable), and a VM name, a key or a window that could be read as an option or a path is
  refused before the command line runs.
  This file is ASCII only (Windows PowerShell 5.1 reads a script without a byte order mark as ANSI).
#>
[CmdletBinding()]
param(
    [string]$AllowHostPath = $env:WINTAINER_MCP_ALLOW_HOST_PATH,
    [ValidateRange(1000, 1000000)][int]$MaxOutputChars = 60000,
    [ValidateRange(1, 64)][int]$MaxVms = 4,
    [ValidateRange(1, 128)][int]$MaxMemoryGb = 128,
    [ValidateRange(1, 86400)][int]$ExecDefaultSeconds = 120,
    [ValidateRange(1, 86400)][int]$ExecMaxSeconds = 3600,
    [ValidateRange(60, 86400)][int]$RunLimitSeconds = 7200,
    [ValidateRange(30, 86400)][int]$StopLimitSeconds = 900,
    [ValidateRange(30, 86400)][int]$CopyLimitSeconds = 3600,
    [ValidateRange(10, 86400)][int]$ScreenshotLimitSeconds = 300,
    [ValidateRange(10, 86400)][int]$MountLimitSeconds = 300,
    [ValidateRange(5, 86400)][int]$ToolLimitSeconds = 120,
    [switch]$AllowKeptRemove,
    # The command line this server runs (tests put a stand-in here).
    [string]$Launcher
)
$ErrorActionPreference = 'Stop'
if (-not $Launcher) { $Launcher = Join-Path $PSScriptRoot 'wintainer.ps1' }
$serverName = 'wintainer'
$serverVersion = '0.6.0'
$protocols = '2025-06-18', '2025-03-26', '2024-11-05'
$utf8 = New-Object Text.UTF8Encoding($false)
$stdin = New-Object IO.StreamReader([Console]::OpenStandardInput(), $utf8)
$stdout = New-Object IO.StreamWriter([Console]::OpenStandardOutput(), $utf8)
$stdout.NewLine = "`n"
$stdout.AutoFlush = $true

# One message as one line of ASCII JSON (every other character as \uXXXX).
function ConvertTo-Wire($value) {
    $text = $value | ConvertTo-Json -Depth 20 -Compress
    return [regex]::Replace($text, '[^\x20-\x7e]', { param($m) '\u{0:x4}' -f [int][char]$m.Value })
}
function Send-Message($message) { $script:stdout.WriteLine((ConvertTo-Wire $message)) }
function Send-Result($id, $result) { Send-Message ([ordered]@{ jsonrpc = '2.0'; id = $id; result = $result }) }
function Send-Error($id, [int]$code, [string]$text) { Send-Message ([ordered]@{ jsonrpc = '2.0'; id = $id; error = [ordered]@{ code = $code; message = $text } }) }
function Write-Log([string]$text) { [Console]::Error.WriteLine("[wintainer-mcp] $text") }
# A program's time without a caller's word is never more than the most a caller may ask for.
if ($ExecDefaultSeconds -gt $ExecMaxSeconds) {
    Write-Log "-ExecDefaultSeconds $ExecDefaultSeconds is more than -ExecMaxSeconds ${ExecMaxSeconds}: $ExecMaxSeconds is used for both"
    $ExecDefaultSeconds = $ExecMaxSeconds
}
# The memory of a VM whose caller names none: the command line's own 4 GB, or the most this server gives when less.
$defaultMemoryGb = [Math]::Min(4, $MaxMemoryGb)
# The screen of a VM whose caller names no size (vm_run and vm_start).
$defaultResolution = '1280x800'
# This server's own stdin, stdout and stderr are its line to the AI tool. A process it starts gets pipes of its own,
# but Windows would hand it these three as well (they can be inherited), and from there to whatever that process
# leaves running (a helper of a VM): the AI tool could then wait on a pipe long after this server has ended. So the
# three are taken out of what a child inherits, once - and with them every other handle of this process to the same
# pipe: the .NET runtime keeps a second handle to its output from its start, and that one can be inherited too
# (seen 2026-12-08). When this cannot be done nothing else changes.
try {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
namespace WintainerMcp {
    public static class StdHandles {
        [DllImport("kernel32.dll")] static extern IntPtr GetStdHandle(int which);
        [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetHandleInformation(IntPtr handle, out uint flags);
        [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetHandleInformation(IntPtr handle, uint mask, uint flags);
        [DllImport("kernelbase.dll")] static extern bool CompareObjectHandles(IntPtr first, IntPtr second);
        static bool Same(IntPtr first, IntPtr second) {
            if (first == second) return true;
            try { return CompareObjectHandles(first, second); } catch (EntryPointNotFoundException) { return false; }
        }
        // How many handles were taken out of the inheritance: of this process's own handles that can be inherited,
        // those to what its standard input, output and error are.
        public static int KeepPrivate() {
            IntPtr[] standard = { GetStdHandle(-10), GetStdHandle(-11), GetStdHandle(-12) };
            int changed = 0;
            for (int value = 4; value <= 0x40000; value += 4) {
                IntPtr handle = new IntPtr(value);
                uint flags;
                if (!GetHandleInformation(handle, out flags) || (flags & 1) == 0) continue;
                foreach (IntPtr one in standard) {
                    if (one == IntPtr.Zero || one == new IntPtr(-1) || !Same(handle, one)) continue;
                    if (SetHandleInformation(handle, 1, 0)) changed++;
                    break;
                }
            }
            return changed;
        }
    }
}
'@
    $null = [WintainerMcp.StdHandles]::KeepPrivate()
} catch { Write-Log "this server's own pipes could not be kept from the processes it starts: $($_.Exception.Message)" }

# ---- the folders of this PC the file tools may use ----
$allowedRoots = @()
foreach ($part in ([string]$AllowHostPath -split ';')) {
    $one = $part.Trim().Trim('"')
    if (-not $one) { continue }
    if ($one -notmatch '^[A-Za-z]:\\') { Write-Log "ignored -AllowHostPath entry (not a full local path): $one"; continue }
    $full = [IO.Path]::GetFullPath($one).TrimEnd('\')
    if ($full.Length -le 2) { Write-Log "ignored -AllowHostPath entry (a drive root): $one"; continue }
    # Never Windows, ProgramData, Program Files or this server's own folder, nor a folder that holds one of them.
    $refused = $false
    foreach ($protected in @($env:windir, $env:ProgramData, $env:ProgramFiles, ${env:ProgramFiles(x86)}, $PSScriptRoot)) {
        if (-not $protected) { continue }
        $p = [IO.Path]::GetFullPath($protected).TrimEnd('\')
        if ([string]::Equals($full, $p, [StringComparison]::OrdinalIgnoreCase) -or $full.StartsWith($p + '\', [StringComparison]::OrdinalIgnoreCase) -or
            $p.StartsWith($full + '\', [StringComparison]::OrdinalIgnoreCase)) { $refused = $true }
    }
    if ($refused) { Write-Log "ignored -AllowHostPath entry (it overlaps Windows, ProgramData, Program Files or this server's folder): $one"; continue }
    $allowedRoots += $full
}
# Whether the path, or a folder above it up to the allowed root, is a link.
function Test-ThroughLink([string]$root, [string]$full) {
    $current = $full
    while ($current.Length -ge $root.Length) {
        if (Test-Path -LiteralPath $current) {
            if ((Get-Item -LiteralPath $current -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) { return $true }
        }
        if ($current.Length -eq $root.Length) { break }
        $current = Split-Path -Path $current -Parent
        if (-not $current) { break }
    }
    return $false
}
# A path of this PC a file tool was given: the full path when it lies in an allowed folder, else an error in words.
function Resolve-HostPath([string]$path) {
    if (-not $path -or $path -notmatch '^[A-Za-z]:\\') { throw "A path on the host must be a full local path (for example C:\work\in.csv): $path" }
    $full = [IO.Path]::GetFullPath($path).TrimEnd('\')
    if (-not $script:allowedRoots.Count) {
        throw 'This server was started without -AllowHostPath, so no folder of the host may be used. A person must name the folders when registering the server (-AllowHostPath C:\work).'
    }
    foreach ($root in $script:allowedRoots) {
        if ([string]::Equals($full, $root, [StringComparison]::OrdinalIgnoreCase) -or $full.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) {
            if (Test-ThroughLink $root $full) { throw "That path goes through a link (junction or symbolic link), which is not followed: $full" }
            return $full
        }
    }
    throw "That path is outside the folders this server may use ($($script:allowedRoots -join '; ')): $full"
}

# ---- running the command line ----
# The script every child PowerShell gets, word for word the same: nothing a caller sent is part of it. The words for
# the command line and the command line's path come as data in two environment variables of the child (each word as
# Base64 of its UTF-8 bytes, joined by commas), so no quoting rule of PowerShell - its several kinds of quote
# characters among them - can turn a word into code.
$childScript = '$ProgressPreference = ''SilentlyContinue''; [Console]::OutputEncoding = New-Object Text.UTF8Encoding($false); $global:LASTEXITCODE = 0; ' +
               '$w = [string[]]@($env:WINTAINER_MCP_WORDS -split '','' | ForEach-Object { [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($_)) }); ' +
               '$l = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($env:WINTAINER_MCP_LAUNCHER)); & $l @w; exit $LASTEXITCODE'
$childArguments = '-NoProfile -NonInteractive -ExecutionPolicy Bypass -OutputFormat Text -EncodedCommand ' + [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($childScript))
function ConvertTo-Data([string]$text) { return [Convert]::ToBase64String($script:utf8.GetBytes($text)) }
# Whether a process is one that serves a VM beyond the one call that started it: the broker (dbictl workspace serve),
# the programs that keep a VM's window or desktop (dbictl workspace viewer, view, window, desktop-logon; DbiView,
# the overview, WindowsSandboxClient), and a dbictl whose command line cannot be read. A call that ran over its
# time is not to take the VM down with it, so these are never ended.
function Test-KeptRunning($one) {
    $name = [string]$one.Name
    if ($name -in 'DbiView.exe', 'Wintainer.exe', 'wintainer-gui.exe', 'wintainer-management-gui.exe', 'WindowsSandboxClient.exe') { return $true }
    if ($name -ne 'dbictl.exe') { return $false }
    $line = [string]$one.CommandLine
    if (-not $line.Trim()) { return $true }
    return ($line -match '^\s*("[^"]*"|\S+)\s+workspace\s+(serve|viewer|view|window|desktop-logon)(\s|$)')
}
# Out of a list of this PC's processes ({ ProcessId; ParentProcessId; CreationDate; Name; CommandLine }), the ones
# that the processes in $seeds ({ Id; Started }) started, directly or through one another. A process counts as
# started by another only when it names it as its parent AND is no older than it: Windows hands a process id out
# again, so a process may name a parent id that is somebody else's by now, and such a process is none of ours
# (taskkill /T goes by the id alone). What Test-KeptRunning names is left out together with all it started.
function Get-TreeToStop($seeds, $all) {
    $byParent = @{}
    foreach ($one in @($all)) {
        if ($null -eq $one -or $null -eq $one.CreationDate -or $null -eq $one.ProcessId -or $null -eq $one.ParentProcessId) { continue }
        $key = [long]$one.ParentProcessId
        if (-not $byParent.ContainsKey($key)) { $byParent[$key] = New-Object Collections.ArrayList }
        $null = $byParent[$key].Add($one)
    }
    $found = New-Object Collections.ArrayList
    $seen = @{}
    $queue = New-Object Collections.Queue
    foreach ($seed in @($seeds)) {
        $seen[[long]$seed.Id] = $true
        $queue.Enqueue([pscustomobject]@{ Id = [long]$seed.Id; Started = ([datetime]$seed.Started).ToUniversalTime() })
    }
    while ($queue.Count) {
        $parent = $queue.Dequeue()
        if (-not $byParent.ContainsKey($parent.Id)) { continue }
        foreach ($child in $byParent[$parent.Id]) {
            $id = [long]$child.ProcessId
            if ($seen.ContainsKey($id)) { continue }
            $started = ([datetime]$child.CreationDate).ToUniversalTime()
            if ($started -lt $parent.Started) { continue }
            $seen[$id] = $true
            if (Test-KeptRunning $child) { continue }
            $null = $found.Add($child)
            $queue.Enqueue([pscustomobject]@{ Id = $id; Started = $started })
        }
    }
    return , $found.ToArray()
}
# Ends a child PowerShell and what it started (dbictl, robocopy): ended alone, the child would leave those running
# and holding the pipes this server reads. A dbictl is ended in the middle of what it was asking the broker for; the
# broker and the VM go on (Test-KeptRunning). The child goes first, so that it starts nothing more. Every other
# process is opened before it is ended and its start time compared with the listed one, so that an id Windows
# handed out again in between is never ended; the handles are kept to the end, which keeps those ids from being
# handed out while the next list is read. A child that has ended by itself is left with what it started.
# Nothing here writes to the pipeline: what a function writes there would become part of its caller's answer.
function Stop-ProcessTree($process) {
    $held = New-Object Collections.ArrayList
    try {
        if ($process.HasExited) { return }
        $seeds = New-Object Collections.ArrayList
        $null = $seeds.Add([pscustomobject]@{ Id = [long]$process.Id; Started = $process.StartTime })
        try { $process.Kill() } catch { }
        for ($pass = 0; $pass -lt 3; $pass++) {
            $all = @(Get-CimInstance -ClassName Win32_Process -Property ProcessId, ParentProcessId, CreationDate, Name, CommandLine -OperationTimeoutSec 10 -ErrorAction Stop)
            $new = 0
            foreach ($one in (Get-TreeToStop $seeds $all)) {
                $opened = $null
                $kept = $false
                try {
                    $opened = [Diagnostics.Process]::GetProcessById([int]$one.ProcessId)
                    $null = $opened.Handle
                    $started = $opened.StartTime
                    if ([Math]::Abs(($started.ToUniversalTime() - ([datetime]$one.CreationDate).ToUniversalTime()).TotalMilliseconds) -lt 1) {
                        $null = $held.Add($opened)
                        $kept = $true
                        $null = $seeds.Add([pscustomobject]@{ Id = [long]$opened.Id; Started = $started })
                        $new++
                        $opened.Kill()
                    }
                } catch { }
                if ($opened -and -not $kept) { try { $opened.Dispose() } catch { } }
            }
            if (-not $new) { break }
        }
    } catch { }
    finally {
        foreach ($one in $held) { try { $one.Dispose() } catch { } }
        try { if (-not $process.HasExited) { $process.Kill() } } catch { }
    }
}
# Text that came from inside a VM, before it goes to the AI tool: no control character (a tool may print what it
# gets on an elevated console, where an escape sequence acts) and no character that reorders text. Tabs and line
# ends stay.
function Get-CleanVmText([string]$text) {
    return ([string]$text) -replace '[\x00-\x08\x0b\x0c\x0e-\x1f\x7f-\x9f\u061c\u200e\u200f\u202a-\u202e\u2066-\u2069]', ''
}
# Runs the wintainer command line with these words; every stderr line is handed to $onProgress while it runs. After
# $limitSeconds the child is ended (the answer then says so). Returns { Code; Out; Err; Json; TimedOut; PipeHeld }
# where Json is the last output line that is a JSON object, or $null, and PipeHeld says that the command line had
# ended while some program it left running still held its output pipe (the answer did not wait for that program).
function Invoke-Launcher([string[]]$words, [scriptblock]$onProgress, [int]$limitSeconds = 900) {
    $data = (@($words | ForEach-Object { ConvertTo-Data ([string]$_) })) -join ','
    # One environment variable holds at most 32767 characters.
    if ($data.Length -gt 30000) { throw 'This call carries too much text for one request (about 20000 characters at most). Send it in parts.' }
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = Join-Path $PSHOME 'powershell.exe'
    # -OutputFormat Text and no progress records: a child given -EncodedCommand would otherwise write its error
    # stream as CLIXML.
    $info.Arguments = $script:childArguments
    $info.EnvironmentVariables['WINTAINER_MCP_WORDS'] = $data
    $info.EnvironmentVariables['WINTAINER_MCP_LAUNCHER'] = ConvertTo-Data $script:Launcher
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = $script:utf8
    $info.StandardErrorEncoding = $script:utf8
    # Messages for an AI tool are the English ones unless the person chose a language for this server's process.
    if (-not $env:WINTAINER_LANG) { $info.EnvironmentVariables['WINTAINER_LANG'] = 'en' }
    $process = [Diagnostics.Process]::Start($info)
    $deadline = (Get-Date).AddSeconds($limitSeconds)
    $timedOut = $false
    $pipeHeld = $false
    $outText = New-Object Text.StringBuilder
    $errText = New-Object Text.StringBuilder
    try {
        $process.StandardInput.Close()
        # Both of the child's pipes are read line by line as the lines come, so that the answer does not hang on
        # the end of a pipe: a program the command line started and left running (a helper of the VM) may hold a
        # pipe open long after the command line itself has ended (2026-12-08, I-221).
        $outTask = $process.StandardOutput.ReadLineAsync()
        $errTask = $process.StandardError.ReadLineAsync()
        $cutAt = $null
        $endedAt = $null
        $lastLine = Get-Date
        while ($true) {
            $waiting = [Threading.Tasks.Task[]]@(@($outTask, $errTask) | Where-Object { $null -ne $_ })
            if (-not $waiting.Count) { break }
            $index = [Threading.Tasks.Task]::WaitAny($waiting, 250)
            if ($index -ge 0) {
                $done = $waiting[$index]
                $line = $done.Result
                $lastLine = Get-Date
                if ([object]::ReferenceEquals($done, $outTask)) {
                    if ($null -eq $line) { $outTask = $null }
                    else { $null = $outText.AppendLine($line); $outTask = $process.StandardOutput.ReadLineAsync() }
                }
                elseif ($null -eq $line) { $errTask = $null }
                else {
                    # PowerShell's own serialized records (should one still come) are not the command line's words.
                    if (-not ($line.StartsWith('#< CLIXML') -or $line.StartsWith('<Objs '))) {
                        $null = $errText.AppendLine($line)
                        if ($onProgress -and $line.Trim()) { try { & $onProgress $line.Trim() } catch { } }
                    }
                    $errTask = $process.StandardError.ReadLineAsync()
                }
                continue
            }
            $now = Get-Date
            # A call that never ends would hold this server (it serves one request at a time).
            if (-not $timedOut -and $now -ge $deadline) { $timedOut = $true; $cutAt = $now; Stop-ProcessTree $process }
            if ($process.HasExited) {
                if (-not $endedAt) { $endedAt = $now }
                # The command line has ended and nothing has come for 3 s, yet a pipe is open: some other process
                # holds it. All the command line wrote has been read by now; the holder is not waited for.
                if (($now - $endedAt).TotalSeconds -ge 3 -and ($now - $lastLine).TotalSeconds -ge 3) { $pipeHeld = $true; break }
            }
            # Told to end, yet still there after 15 s: not waited for either.
            elseif ($cutAt -and ($now - $cutAt).TotalSeconds -gt 15) { break }
        }
        # Both pipes at their end: the child itself is waited for under the same limit.
        while (-not $process.WaitForExit(250)) {
            $now = Get-Date
            if (-not $timedOut -and $now -ge $deadline) { $timedOut = $true; $cutAt = $now; Stop-ProcessTree $process }
            if ($cutAt -and ($now - $cutAt).TotalSeconds -gt 15) { break }
        }
        $out = $outText.ToString()
        if ($pipeHeld) { [Console]::Error.WriteLine('[wintainer-mcp] the command line ended, but a program it left running still holds its output pipe: answered without waiting for that program') }
    } finally {
        # Also on any error on the way here (a reader that failed): the child is not left running with nobody
        # reading what it writes.
        if (-not $process.HasExited) { Stop-ProcessTree $process }
    }
    $json = $null
    $lines = @($out -split "`r?`n" | Where-Object { $_.Trim() })
    for ($i = $lines.Count - 1; $i -ge 0 -and -not $json; $i--) {
        $candidate = $lines[$i].Trim()
        if ($candidate.StartsWith('{')) { try { $json = $candidate | ConvertFrom-Json } catch { $json = $null } }
    }
    if ($timedOut) { $null = $errText.AppendLine("The command line did not end within $limitSeconds s and was ended in the middle of its work, so whether its request was carried out is not known. This server ended only the command line, not the VM, and what had begun (a VM being started or stopped, a program in the VM, a copy) may still be under way: look at the VM's state before trying again.") ; $json = $null }
    return [pscustomobject]@{ Code = $(if ($timedOut) { 1 } else { $process.ExitCode }); Out = $out; Err = $errText.ToString(); Json = $json; TimedOut = $timedOut; PipeHeld = $pipeHeld }
}

# ---- tool results ----
function New-Text([string]$text) { return [ordered]@{ type = 'text'; text = $text } }
function New-ToolResult($content, [bool]$isError = $false) { return [ordered]@{ content = @($content); isError = $isError } }
# Long text with its middle cut out, so both the beginning and the end are kept.
function Limit-Text([string]$text, [int]$max) {
    if ($text.Length -le $max) { return $text }
    $half = [int]($max / 2)
    return $text.Substring(0, $half) + "`n... [" + ($text.Length - 2 * $half) + " characters cut] ...`n" + $text.Substring($text.Length - $half)
}
# What a run of the command line gave, as a tool result: its JSON object when it printed one, else its text.
function ConvertTo-ToolResult($run) {
    if ($run.Json) {
        $failed = ($run.Json.ok -eq $false)
        $text = if ($failed -and $run.Json.error) { Get-CleanVmText ([string]$run.Json.error) } else { ConvertTo-Wire $run.Json }
        return (New-ToolResult (New-Text $text) $failed)
    }
    $text = (@($run.Out.Trim(), $run.Err.Trim()) | Where-Object { $_ }) -join "`n"
    if (-not $text) { $text = "exit code $($run.Code)" }
    return (New-ToolResult (New-Text (Limit-Text (Get-CleanVmText $text) 20000)) ($run.Code -ne 0))
}
function Get-Arg($arguments, [string]$name, $default = $null) {
    if ($null -ne $arguments -and $arguments.PSObject.Properties[$name] -and $null -ne $arguments.$name) { return $arguments.$name }
    return $default
}
function Get-RequiredArg($arguments, [string]$name) {
    $value = Get-Arg $arguments $name
    if ($null -eq $value -or ([string]$value) -eq '') { throw "Missing argument: $name" }
    return $value
}
# A VM as the command line takes it: its name or the start of its ID. Refused when the command line could read it as
# an option or a path of this PC (a leading '-', a separator, a colon) - those are never a VM.
function Get-VmArg($arguments) {
    $vm = [string](Get-RequiredArg $arguments 'vm')
    if ($vm.Length -gt 64 -or $vm.StartsWith('-') -or $vm -match '[\x00-\x1f\\/:*?"<>|]' -or $vm.Trim() -ne $vm) {
        throw "vm must be a VM name or the start of an ID as vm_list shows them (no leading '-', no \ / : * ? "" < > |): $vm"
    }
    return $vm
}
# The VM of a clipboard tool: one named "get" or "set" would be read as the action.
function Get-ClipboardVm($arguments) {
    $vm = Get-VmArg $arguments
    if ($vm -in 'get', 'set') { throw "A VM named '$vm' cannot be told from the clipboard action on the command line: give the start of its ID (vm_list)." }
    return $vm
}
# The optional window of a tool: HWND or HWND:PID, digits only.
function Get-WindowArg($arguments) {
    $window = Get-Arg $arguments 'window'
    if ($null -eq $window -or ([string]$window) -eq '') { return $null }
    if ([string]$window -notmatch '^\d{1,20}(:\d{1,10})?$') { throw "window must be HWND or HWND:PID from vm_windows: $window" }
    return [string]$window
}
# A place in the VM for a copy: a full path there, with no "." or ".." part (what the host receives is named after
# its last part).
function Get-VmPathArg($arguments) {
    $path = [string](Get-RequiredArg $arguments 'vm_path')
    if ($path -notmatch '^[A-Za-z]:[\\/]' -or $path.Length -gt 1024) { throw "vm_path must be a full path in the VM (for example C:\Users\Public\in.csv): $path" }
    foreach ($part in ($path -split '[\\/]')) { if ($part -match '^\.+$' -or $part -match '^\s+$') { throw "vm_path must not contain . or .. parts: $path" } }
    return $path
}
function Get-IntArg($arguments, [string]$name, [bool]$required, [int]$minimum, [int]$maximum) {
    $value = Get-Arg $arguments $name
    if ($null -eq $value) { if ($required) { throw "Missing argument: $name" }; return $null }
    $number = 0
    if (-not [int]::TryParse(([string]$value), [ref]$number) -or $number -lt $minimum -or $number -gt $maximum) { throw "$name must be a whole number from $minimum to $maximum" }
    return $number
}
# A kept VM's name, by the command line's own rule.
function Get-KeptNameArg($arguments) {
    $name = [string](Get-RequiredArg $arguments 'name')
    if ($name -cnotmatch '^[a-z0-9][a-z0-9_-]{0,31}$') { throw "A kept VM's name is 1 to 32 of a-z, 0-9, '-' and '_' and starts with a letter or a digit: $name" }
    return $name
}
# What vm_run and vm_start share, as words for the command line (emitted one by one: collect with @()).
function Get-StartWords($a) {
    $words = @()
    $memory = Get-IntArg $a 'memory_gb' $false 1 $script:MaxMemoryGb
    # No word from the caller: the command line's own 4 GB, unless this server gives less than that.
    if (-not $memory -and $script:MaxMemoryGb -lt 4) { $memory = $script:MaxMemoryGb }
    if ($memory) { $words += @('-m', "${memory}g") }
    $size = Get-Arg $a 'resolution'
    # A readable default when the caller gives none; the VM's own default is 640x480, too small for most agents.
    # A size is set after the logged-on desktop, so the command line then answers once that desktop is ready.
    if (-not $size) { $size = $script:defaultResolution }
    if ([string]$size -notmatch '^[0-9]{3,4}x[0-9]{3,4}$') { throw 'resolution looks like 1920x1080' }
    $words += @('--resolution', [string]$size)
    $wantDesktop = ((Get-Arg $a 'desktop' $true) -ne $false)
    if (-not $wantDesktop) { $words += '--no-desktop' }
    if ((Get-Arg $a 'wait_desktop' $false) -eq $true) {
        if (-not $wantDesktop) { throw 'wait_desktop needs a desktop (desktop: false asks for none).' }
        $words += '--wait-desktop'
    }
    $allow = @(Get-Arg $a 'network_allow' @() | Where-Object { $_ } | ForEach-Object { [string]$_ })
    foreach ($site in $allow) {
        if ($site -notmatch '^[A-Za-z0-9*][A-Za-z0-9.*-]{0,252}(:\d{1,5})?$') { throw "network_allow takes host names such as github.com or *.example.org (optionally :port): $site" }
    }
    if ($allow.Count) { $words += @('--network', 'proxy', '--allow', ($allow -join ',')) }
    foreach ($mount in @(Get-Arg $a 'mounts' @())) {
        if (-not $mount) { continue }
        $path = Resolve-HostPath ([string]$mount.path)
        $words += @('-v', $(if ($mount.writable -eq $true) { "${path}:rw" } else { $path }))
    }
    $words
}
# No more VMs than this server was allowed (each takes memory of this PC).
function Assert-VmRoom {
    $listed = Invoke-Launcher @('ps', '--json') $null $script:ToolLimitSeconds
    if (-not $listed.Json -or -not $listed.Json.ok) { throw 'The running VMs could not be counted, so no new VM is started (-MaxVms). Try vm_list.' }
    if (@($listed.Json.vms).Count -ge $script:MaxVms) {
        throw "$(@($listed.Json.vms).Count) VM(s) already run and this server starts no more than $($script:MaxVms) (-MaxVms). Stop one first."
    }
}
# The answer of a start. The VM runs while its desktop logon goes on: said in words too, so that the caller does not
# take the first screenshot for the desktop.
function ConvertTo-StartResult($run) {
    $result = ConvertTo-ToolResult $run
    if ($run.Json -and $run.Json.ok -and [string]$run.Json.desktop -eq 'preparing') {
        $result.content += (New-Text 'The VM runs and vm_exec works now. Its logged-on desktop is still being prepared (up to a minute): until it is there, vm_screenshot shows the windows drawn together and says so. To get the answer only when the desktop is ready, start a VM with wait_desktop: true.')
    }
    return $result
}

# ---- the tools ----
$vmProperty = [ordered]@{ type = 'string'; description = 'The VM: its name, or the first characters (3 or more) of its ID, as vm_list shows them.' }
$windowProperty = [ordered]@{ type = 'string'; description = 'Optional: one window instead of the whole screen, as HWND or HWND:PID from vm_windows. Works without a logged-on desktop.' }
function New-Tool([string]$name, [string]$description, $properties, [string[]]$required, [bool]$readOnly = $false) {
    return [ordered]@{ name = $name; description = $description
                       inputSchema = [ordered]@{ type = 'object'; properties = $properties; required = @($required) }
                       annotations = [ordered]@{ readOnlyHint = $readOnly } }
}
$memoryProperty = [ordered]@{ type = 'integer'; description = "Memory in GB (default $defaultMemoryGb, at most $MaxMemoryGb)." }
$resolutionProperty = [ordered]@{ type = 'string'; description = "Screen size, for example 1920x1080 (default $defaultResolution). The size is set after the logged-on desktop is ready, so the answer waits for that desktop." }
$desktopProperty = [ordered]@{ type = 'boolean'; description = 'Log on a real desktop (default true). false: no desktop; programs still run and their windows can be captured one by one.' }
$waitDesktopProperty = [ordered]@{ type = 'boolean'; description = "Answer only when the logged-on desktop is ready (up to a minute later). A screen size, and $defaultResolution is the default, already makes the answer wait for the desktop, since the size is set after it." }
$allowProperty = [ordered]@{ type = 'array'; items = [ordered]@{ type = 'string' }; description = 'Host names the VM may reach over HTTPS through a filtering proxy (for example github.com, *.example.org). Without it the VM has no network.' }
$mountsProperty = [ordered]@{ type = 'array'; description = 'Folders or files of the host to show on the VM desktop (only inside the folders this server was allowed).'
                              items = [ordered]@{ type = 'object'; properties = [ordered]@{ path = [ordered]@{ type = 'string' }; writable = [ordered]@{ type = 'boolean' } }; required = @('path') } }
$tools = @(
    (New-Tool 'vm_list' 'List the Wintainer VMs on this PC (isolated Windows desktops). Returns id, name, state and whether the VM holds the logged-on desktop. The kept VMs (made with keep: true) are listed under kept with their state, whether they run or not.' ([ordered]@{
        all = [ordered]@{ type = 'boolean'; description = 'Also list VMs that have stopped.' } }) @() $true),
    (New-Tool 'vm_run' ("Start a new Windows VM (about a minute after setup). The first run or a Windows update may require a compatibility check lasting 15 minutes or more. A temporary check VM may appear first. The VM is an isolated copy of this PC's Windows without its apps or files, with no network unless network_allow is given. No window is opened on the host. One VM at a time can hold a real logged-on desktop. " +
        "The screen is $defaultResolution unless resolution names another size. The answer comes when the VM runs with its logged-on desktop and its screen size, and vm_exec works then; its 'desktop' says how the logged-on desktop went: ready, preparing (the logon goes on for up to a minute more; until then vm_screenshot shows the windows drawn together), skipped (another VM holds the desktop), unavailable, failed, or none. " +
        "This server starts no more than $MaxVms VM(s) at a time.") ([ordered]@{
        name = [ordered]@{ type = 'string'; description = 'A name for the VM (up to 64 characters).' }
        keep = [ordered]@{ type = 'boolean'; description = "Keep this VM's disk when it stops, so that vm_start runs it again with the programs installed and the files written in it. Needs name (1 to 32 of a-z, 0-9, '-' and '_'). Default false: everything in the VM is discarded when it stops." }
        memory_gb = $memoryProperty; resolution = $resolutionProperty; desktop = $desktopProperty; wait_desktop = $waitDesktopProperty
        network_allow = $allowProperty; mounts = $mountsProperty }) @()),
    (New-Tool 'vm_start' ("Start a kept VM again: one that vm_run made with keep: true and that has stopped (vm_list shows the kept VMs under kept). It runs on its own disk, so what was installed and written in it is there. It takes about as long as vm_run and answers the same way. " +
        "A kept VM is one VM, not a template: it runs once at a time, and only on the Windows build it was made on. This server starts no more than $MaxVms VM(s) at a time.") ([ordered]@{
        name = [ordered]@{ type = 'string'; description = "The kept VM's name, as vm_list shows it under kept." }
        memory_gb = $memoryProperty; resolution = $resolutionProperty; desktop = $desktopProperty; wait_desktop = $waitDesktopProperty
        network_allow = $allowProperty; mounts = $mountsProperty }) @('name')),
    (New-Tool 'vm_stop' 'Stop a VM. Everything inside it is discarded, unless it is a kept VM (made with keep: true): that one is shut down and keeps its disk, and vm_start runs it again.' ([ordered]@{ vm = $vmProperty }) @('vm')),
    (New-Tool 'vm_exec' 'Run a program inside a VM as SYSTEM and return its exit code, stdout and stderr. A console program is waited for. A window program (GUI) is only started unless wait is true. The command is a Windows command line; for shell syntax use cmd.exe /c "..." or powershell -Command "...". The VM image has no Notepad or other store apps.' ([ordered]@{
        vm = $vmProperty
        command = [ordered]@{ type = 'string'; description = 'The command line, for example: cmd.exe /c dir C:\Users\Public' }
        cwd = [ordered]@{ type = 'string'; description = 'Working folder in the VM.' }
        timeout_seconds = [ordered]@{ type = 'integer'; description = "End the program after this many seconds (default $ExecDefaultSeconds, at most $ExecMaxSeconds)." }
        wait = [ordered]@{ type = 'boolean'; description = 'Wait for a window program too.' }
        detach = [ordered]@{ type = 'boolean'; description = 'Only start it, visible on the VM desktop (a console program then shows its console window). No output is returned.' }
        encoding = [ordered]@{ type = 'string'; description = 'How to read its output: oem (default, what cmd.exe writes) or utf8.' } }) @('vm', 'command')),
    (New-Tool 'vm_screenshot' 'Capture the VM screen (or one window) as an image. Coordinates for vm_click are pixels of this image.' ([ordered]@{ vm = $vmProperty; window = $windowProperty }) @('vm') $true),
    (New-Tool 'vm_windows' 'List the visible windows of a VM, front first: hwnd, pid, title, class, position and size.' ([ordered]@{ vm = $vmProperty }) @('vm') $true),
    (New-Tool 'vm_click' 'Click at a point of the VM screen (pixels of a vm_screenshot). With window, the point is inside that window''s own capture.' ([ordered]@{
        vm = $vmProperty; x = [ordered]@{ type = 'integer' }; y = [ordered]@{ type = 'integer' }
        button = [ordered]@{ type = 'string'; enum = @('left', 'right'); description = 'Default left.' }
        double = [ordered]@{ type = 'boolean'; description = 'A double click (left button, whole screen only).' }
        window = $windowProperty }) @('vm', 'x', 'y')),
    (New-Tool 'vm_move' 'Move the mouse pointer to a point of the VM screen.' ([ordered]@{ vm = $vmProperty; x = [ordered]@{ type = 'integer' }; y = [ordered]@{ type = 'integer' } }) @('vm', 'x', 'y')),
    (New-Tool 'vm_scroll' 'Turn the mouse wheel at a point of the VM screen.' ([ordered]@{
        vm = $vmProperty; x = [ordered]@{ type = 'integer' }; y = [ordered]@{ type = 'integer' }
        notches = [ordered]@{ type = 'integer'; description = 'Wheel notches from -30 to 30, not 0. Positive scrolls up (or right with horizontal).' }
        horizontal = [ordered]@{ type = 'boolean' } }) @('vm', 'x', 'y', 'notches')),
    (New-Tool 'vm_drag' 'Press the left button at one point of the VM screen, move to another and release.' ([ordered]@{
        vm = $vmProperty; x1 = [ordered]@{ type = 'integer' }; y1 = [ordered]@{ type = 'integer' }; x2 = [ordered]@{ type = 'integer' }; y2 = [ordered]@{ type = 'integer' } }) @('vm', 'x1', 'y1', 'x2', 'y2')),
    (New-Tool 'vm_type' 'Type text into the VM (into the focused control, or into one window with window).' ([ordered]@{
        vm = $vmProperty; text = [ordered]@{ type = 'string' }; window = $windowProperty }) @('vm', 'text')),
    (New-Tool 'vm_key' 'Press a key or a key combination in the VM: enter, esc, tab, ctrl+s, alt+f4, win+r, ctrl+shift+esc, f5, up, down, ... (win+l is refused).' ([ordered]@{
        vm = $vmProperty; keys = [ordered]@{ type = 'string'; description = 'One key or keys joined by +.' }; window = $windowProperty }) @('vm', 'keys')),
    (New-Tool 'vm_clipboard_get' 'Read the text on the VM''s own clipboard.' ([ordered]@{ vm = $vmProperty }) @('vm') $true),
    (New-Tool 'vm_clipboard_set' 'Put text on the VM''s own clipboard.' ([ordered]@{ vm = $vmProperty; text = [ordered]@{ type = 'string' } }) @('vm', 'text')),
    (New-Tool 'vm_copy_to' 'Copy a file or folder of the host into the VM. host_path must lie inside a folder this server was allowed to use.' ([ordered]@{
        vm = $vmProperty; host_path = [ordered]@{ type = 'string' }
        vm_path = [ordered]@{ type = 'string'; description = 'Where in the VM, for example C:\Users\Public\in.csv. An existing folder (or a path ending in \) receives it under its own name.' } }) @('vm', 'host_path', 'vm_path')),
    (New-Tool 'vm_copy_from' 'Copy a file or folder out of the VM to the host. host_path must lie inside a folder this server was allowed to use. Links are never copied.' ([ordered]@{
        vm = $vmProperty; vm_path = [ordered]@{ type = 'string' }
        host_path = [ordered]@{ type = 'string'; description = 'Where on the host. An existing folder receives it under its own name.' } }) @('vm', 'vm_path', 'host_path')),
    (New-Tool 'vm_mount' 'Show a folder or file of the host on the desktop of a running VM (read-only unless writable). The path must lie inside a folder this server was allowed to use.' ([ordered]@{
        vm = $vmProperty; path = [ordered]@{ type = 'string' }; writable = [ordered]@{ type = 'boolean' } }) @('vm', 'path'))
)
# Deleting a kept VM's disk cannot be undone: offered only when the person who registered this server said so.
if ($AllowKeptRemove) {
    $tools += , (New-Tool 'vm_remove' 'Delete a kept VM together with its disk: the programs installed and the files written in it are gone and cannot be brought back. The kept VM must be stopped first (vm_stop). Only a kept VM can be removed (vm_list shows them under kept).' ([ordered]@{
        name = [ordered]@{ type = 'string'; description = "The kept VM's name, as vm_list shows it under kept." } }) @('name'))
}

# One tool call: the words for the command line, the run, the result.
function Invoke-Tool([string]$name, $a, [scriptblock]$onProgress) {
    # This is a user-facing acknowledgement only. The launcher's result still determines success.
    if ($onProgress -and $name -in 'vm_run', 'vm_start') {
        & $onProgress 'Checking the VM start request. If a Windows compatibility check is needed, a temporary VM may appear for 15 minutes or more.'
    }
    switch ($name) {
        'vm_list' {
            $words = @('ps', '--json')
            if (Get-Arg $a 'all' $false) { $words += '-a' }
            return (ConvertTo-ToolResult (Invoke-Launcher $words $onProgress $script:ToolLimitSeconds))
        }
        'vm_run' {
            $words = @('run', '--json', '-d')
            if ((Get-Arg $a 'keep' $false) -eq $true) {
                # A kept VM is found again by its name, so it has one, by the kept VMs' own rule.
                $words += @('--keep', '--name', (Get-KeptNameArg $a))
            } else {
                $vmName = Get-Arg $a 'name'
                if ($vmName) {
                    $vmName = [string]$vmName
                    if ($vmName.Length -gt 64 -or $vmName.StartsWith('-') -or $vmName -match '[\x00-\x1f\\/:*?"<>|]' -or $vmName.Trim() -ne $vmName) {
                        throw "name is a name for the new VM (no leading '-', no \ / : * ? "" < > |): $vmName"
                    }
                    $words += @('--name', $vmName)
                }
            }
            $words += @(Get-StartWords $a)
            Assert-VmRoom
            return (ConvertTo-StartResult (Invoke-Launcher $words $onProgress $script:RunLimitSeconds))
        }
        'vm_start' {
            $words = @('start', (Get-KeptNameArg $a), '--json', '-d')
            $words += @(Get-StartWords $a)
            Assert-VmRoom
            return (ConvertTo-StartResult (Invoke-Launcher $words $onProgress $script:RunLimitSeconds))
        }
        'vm_remove' {
            if (-not $script:AllowKeptRemove) { throw 'This server was not allowed to delete kept VMs (-AllowKeptRemove). A person can delete one with the command line: rm NAME.' }
            $keptName = Get-KeptNameArg $a
            # Only a kept VM: for any other word the command line's rm is a stop.
            $listed = Invoke-Launcher @('ps', '--json') $null $script:ToolLimitSeconds
            if (-not $listed.Json -or -not $listed.Json.ok) { throw 'The kept VMs could not be listed, so nothing is removed. Try vm_list.' }
            if (-not @($listed.Json.kept | Where-Object { $_ -and [string]$_.name -ceq $keptName }).Count) { throw "There is no kept VM named '$keptName' (vm_list shows the kept VMs under kept). Nothing was removed." }
            return (ConvertTo-ToolResult (Invoke-Launcher @('rm', '--json', $keptName) $onProgress $script:StopLimitSeconds))
        }
        'vm_stop' { return (ConvertTo-ToolResult (Invoke-Launcher @('stop', '--json', (Get-VmArg $a)) $onProgress $script:StopLimitSeconds)) }
        'vm_exec' {
            $vm = Get-VmArg $a
            $command = [string](Get-RequiredArg $a 'command')
            $limit = Get-IntArg $a 'timeout_seconds' $false 1 $script:ExecMaxSeconds
            if (-not $limit) { $limit = $script:ExecDefaultSeconds }
            $words = @('exec', '--json', '--cmdline')
            if ((Get-Arg $a 'detach' $false) -eq $true) { $words += '-d' }
            else {
                $words += @('--timeout', "$limit")
                if ((Get-Arg $a 'wait' $false) -eq $true) { $words += '--wait' }
            }
            $cwd = Get-Arg $a 'cwd'
            if ($cwd) {
                if ([string]$cwd -notmatch '^[A-Za-z]:[\\/][^\x00-\x1f]*$' -or ([string]$cwd).Length -gt 1024) { throw "cwd must be a full path in the VM (for example C:\Users\Public): $cwd" }
                $words += @('-w', [string]$cwd)
            }
            $encoding = Get-Arg $a 'encoding'
            if ($encoding) { if ([string]$encoding -notmatch '^(oem|utf8|\d{3,5})$') { throw 'encoding is oem, utf8 or a code page number' }; $words += @('--encoding', [string]$encoding) }
            $run = Invoke-Launcher ($words + @($vm, $command)) $onProgress ($limit + 180)
            if (-not $run.Json -or $run.Json.ok -eq $false) { return (ConvertTo-ToolResult $run) }
            $r = $run.Json
            if ($r.detached) { return (New-ToolResult (New-Text "Started in the VM (pid $($r.pid)); not waited for.")) }
            $head = if ($r.timed_out) { "The program was ended after $limit s (timeout)." } else { "exit_code: $($r.exit_code)" }
            if ($r.output_cut) { $head += "`nOutput beyond 4 MB was not kept." }
            if ($r.dropped_bytes) { $head += "`n$($r.dropped_bytes) bytes of output were lost before they were read." }
            $text = $head + "`n--- stdout ---`n" + (Limit-Text (Get-CleanVmText ([string]$r.stdout)) $script:MaxOutputChars) + "`n--- stderr ---`n" + (Limit-Text (Get-CleanVmText ([string]$r.stderr)) $script:MaxOutputChars)
            return (New-ToolResult (New-Text $text))
        }
        'vm_screenshot' {
            $file = Join-Path ([IO.Path]::GetTempPath()) ("wintainer-mcp-{0}-{1}.png" -f $PID, ([guid]::NewGuid().ToString('N').Substring(0, 8)))
            try {
                $words = @('screenshot', '--json', '-o', $file)
                $window = Get-WindowArg $a
                if ($window) { $words += @('--window', $window) }
                $run = Invoke-Launcher ($words + @((Get-VmArg $a))) $onProgress $script:ScreenshotLimitSeconds
                if (-not $run.Json -or $run.Json.ok -eq $false -or -not (Test-Path -LiteralPath $file)) { return (ConvertTo-ToolResult $run) }
                $bytes = [IO.File]::ReadAllBytes($file)
                $note = "kind: $($run.Json.kind)"
                if ($run.Json.width) { $note += ", $($run.Json.width)x$($run.Json.height) pixels" }
                if ($run.Json.windows) { $note += ", $($run.Json.windows) window(s) drawn together (this VM has no logged-on desktop)" }
                return (New-ToolResult @((New-Text $note), [ordered]@{ type = 'image'; data = [Convert]::ToBase64String($bytes); mimeType = 'image/png' }))
            } finally { Remove-Item -LiteralPath $file -Force -ErrorAction SilentlyContinue }
        }
        'vm_windows' { return (ConvertTo-ToolResult (Invoke-Launcher @('windows', '--json', (Get-VmArg $a)) $onProgress $script:ToolLimitSeconds)) }
        'vm_click' {
            $words = @('click', '--json')
            $button = [string](Get-Arg $a 'button' 'left')
            if ($button -notin 'left', 'right') { throw 'button is left or right' }
            if ($button -eq 'right') { $words += '--right' }
            if ((Get-Arg $a 'double' $false) -eq $true) { $words += '--double' }
            $window = Get-WindowArg $a
            if ($window) { $words += @('--window', $window) }
            $words += @((Get-VmArg $a), "$(Get-IntArg $a 'x' $true 0 32767)", "$(Get-IntArg $a 'y' $true 0 32767)")
            return (ConvertTo-ToolResult (Invoke-Launcher $words $onProgress $script:ToolLimitSeconds))
        }
        'vm_move' {
            return (ConvertTo-ToolResult (Invoke-Launcher @('move', '--json', (Get-VmArg $a), "$(Get-IntArg $a 'x' $true 0 32767)", "$(Get-IntArg $a 'y' $true 0 32767)") $onProgress $script:ToolLimitSeconds))
        }
        'vm_scroll' {
            $notches = Get-IntArg $a 'notches' $true -30 30
            if (-not $notches) { throw 'notches must not be 0' }
            $words = @('scroll', '--json')
            if ((Get-Arg $a 'horizontal' $false) -eq $true) { $words += '--horizontal' }
            $words += @((Get-VmArg $a), "$(Get-IntArg $a 'x' $true 0 32767)", "$(Get-IntArg $a 'y' $true 0 32767)", "$notches")
            return (ConvertTo-ToolResult (Invoke-Launcher $words $onProgress $script:ToolLimitSeconds))
        }
        'vm_drag' {
            $words = @('drag', '--json', (Get-VmArg $a))
            foreach ($key in 'x1', 'y1', 'x2', 'y2') { $words += "$(Get-IntArg $a $key $true 0 32767)" }
            return (ConvertTo-ToolResult (Invoke-Launcher $words $onProgress $script:ToolLimitSeconds))
        }
        'vm_type' {
            $words = @('type', '--json')
            $window = Get-WindowArg $a
            if ($window) { $words += @('--window', $window) }
            return (ConvertTo-ToolResult (Invoke-Launcher ($words + @((Get-VmArg $a), [string](Get-RequiredArg $a 'text'))) $onProgress $script:ToolLimitSeconds))
        }
        'vm_key' {
            $words = @('key', '--json')
            $window = Get-WindowArg $a
            if ($window) { $words += @('--window', $window) }
            $keys = [string](Get-RequiredArg $a 'keys')
            if ($keys -notmatch '^[A-Za-z0-9+]{1,64}$') { throw 'keys is one key or keys joined by + (letters and digits only), for example ctrl+s' }
            return (ConvertTo-ToolResult (Invoke-Launcher ($words + @((Get-VmArg $a), $keys)) $onProgress $script:ToolLimitSeconds))
        }
        'vm_clipboard_get' { return (ConvertTo-ToolResult (Invoke-Launcher @('clipboard', '--json', (Get-ClipboardVm $a), 'get') $onProgress $script:ToolLimitSeconds)) }
        'vm_clipboard_set' { return (ConvertTo-ToolResult (Invoke-Launcher @('clipboard', '--json', (Get-ClipboardVm $a), 'set', [string](Get-RequiredArg $a 'text')) $onProgress $script:ToolLimitSeconds)) }
        'vm_copy_to' {
            $hostPath = Resolve-HostPath ([string](Get-RequiredArg $a 'host_path'))
            return (ConvertTo-ToolResult (Invoke-Launcher @('cp', '--json', $hostPath, ("{0}:{1}" -f (Get-VmArg $a), (Get-VmPathArg $a))) $onProgress $script:CopyLimitSeconds))
        }
        'vm_copy_from' {
            $hostPath = Resolve-HostPath ([string](Get-RequiredArg $a 'host_path'))
            return (ConvertTo-ToolResult (Invoke-Launcher @('cp', '--json', ("{0}:{1}" -f (Get-VmArg $a), (Get-VmPathArg $a)), $hostPath) $onProgress $script:CopyLimitSeconds))
        }
        'vm_mount' {
            $path = Resolve-HostPath ([string](Get-RequiredArg $a 'path'))
            $spec = if ((Get-Arg $a 'writable' $false) -eq $true) { "${path}:rw" } else { $path }
            return (ConvertTo-ToolResult (Invoke-Launcher @('mount', '--json', (Get-VmArg $a), $spec) $onProgress $script:MountLimitSeconds))
        }
        default { throw "Unknown tool: $name" }
    }
}

$instructions = 'Wintainer runs isolated Windows VMs on this PC for an AI to work in: start one with vm_run, run programs with vm_exec, ' +
    'look with vm_screenshot and vm_windows, act with vm_click, vm_type and vm_key, move files with vm_copy_to and vm_copy_from, and stop it with vm_stop. ' +
    'Programs in a VM run as SYSTEM; the VM is this PC''s Windows without its apps and files and without a network unless one was allowed. ' +
    'A VM is discarded when it stops, unless vm_run made it with keep: true: a kept VM keeps its disk, and vm_start runs it again with what was installed and written in it (one VM that runs once at a time, not a template for new ones). ' +
    $(if ($AllowKeptRemove) { 'vm_remove deletes a kept VM and its disk for good. ' } else { 'This server does not delete kept VMs; a person does that with the command line. ' }) +
    'This server needs administrator rights (start the AI tool from an administrator terminal). ' +
    "Limits the person who registered this server set: at most $MaxVms VM(s) at a time, up to $MaxMemoryGb GB of memory for one VM, a program run by vm_exec gets $ExecDefaultSeconds s unless timeout_seconds asks for another time (at most $ExecMaxSeconds s). " +
    'A tool call that takes longer than its time limit is answered with an error that says so: only the command line is ended then, so look at the VM with vm_list before trying again.'

# ---- the message loop ----
# Everything the loop's statements would print is discarded: only Send-Message writes to stdout.
$null = & {
    while ($true) {
        $line = $stdin.ReadLine()
        if ($null -eq $line) { break }
        if (-not $line.Trim()) { continue }
        $message = $null
        try { $message = $line | ConvertFrom-Json } catch { Send-Error $null -32700 'Parse error'; continue }
        if ($message -is [array]) { Send-Error $null -32600 'Batches are not supported'; continue }
        $hasId = $null -ne $message.PSObject.Properties['id']
        $id = if ($hasId) { $message.id } else { $null }
        $method = [string]$message.method
        try {
            switch ($method) {
                'initialize' {
                    $asked = [string]$message.params.protocolVersion
                    $version = if ($asked -in $protocols) { $asked } else { $protocols[0] }
                    Send-Result $id ([ordered]@{ protocolVersion = $version; capabilities = [ordered]@{ tools = [ordered]@{ listChanged = $false } }
                                                 serverInfo = [ordered]@{ name = $serverName; version = $serverVersion }; instructions = $instructions })
                }
                'ping' { Send-Result $id ([ordered]@{}) }
                'tools/list' { Send-Result $id ([ordered]@{ tools = @($tools) }) }
                'tools/call' {
                    $toolName = [string]$message.params.name
                    $token = $null
                    if ($message.params.PSObject.Properties['_meta'] -and $message.params._meta -and $message.params._meta.PSObject.Properties['progressToken']) { $token = $message.params._meta.progressToken }
                    $script:progressCount = 0
                    $onProgress = $null
                    if ($null -ne $token) {
                        # Invoke-Tool and Invoke-Launcher run below this loop and can see $token.
                        $onProgress = {
                            param($text)
                            $script:progressCount++
                            Send-Message ([ordered]@{ jsonrpc = '2.0'; method = 'notifications/progress'
                                                      params = [ordered]@{ progressToken = $token; progress = $script:progressCount; message = $text } })
                        }
                    }
                    if (-not @($tools | Where-Object { $_.name -eq $toolName }).Count) { Send-Error $id -32602 "Unknown tool: $toolName"; break }
                    $result = $null
                    try { $result = Invoke-Tool $toolName $message.params.arguments $onProgress }
                    catch { $result = New-ToolResult (New-Text ([string]$_.Exception.Message)) $true }
                    Send-Result $id $result
                }
                default {
                    # Notifications (no id) need no answer; a request for something this server does not have gets one.
                    if ($hasId) { Send-Error $id -32601 "Method not found: $method" }
                }
            }
        } catch {
            Write-Log "request failed ($method): $($_.Exception.Message)"
            if ($hasId) { Send-Error $id -32603 ([string]$_.Exception.Message) }
        }
    }
}
