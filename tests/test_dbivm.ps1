param([string]$RunDir = (Join-Path $PSScriptRoot '..\tmp\tests\dbivm'))
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\scripts\dbivm-support.ps1')
New-Item -ItemType Directory -Force -Path $RunDir | Out-Null
$RunDir = [System.IO.Path]::GetFullPath($RunDir)
$env:TEMP = $RunDir
$env:TMP = $RunDir
$script:checks = 0
function Check([bool]$Value, [string]$Label) {
  if (-not $Value) { throw "FAILED: $Label" }
  $script:checks++
}
function Rejected([scriptblock]$Action, [string]$Label) {
  $bad = $false
  try { & $Action | Out-Null } catch { $bad = $true }
  Check $bad $Label
}
$layer = [guid]'11111111-1111-1111-1111-111111111111'
$vm = [guid]'22222222-2222-2222-2222-222222222222'
$other = [guid]'33333333-3333-3333-3333-333333333333'
$events = Join-Path $RunDir 'events.jsonl'
function Event([string]$Phase, [int]$OwnerPid=4242, [guid]$Id=$vm) {
  return @{kind='dbi.container-event'; holder_pid=$OwnerPid; layer_id=$layer.ToString(); container_id=$Id.ToString(); phase=$Phase} | ConvertTo-Json -Compress
}
Set-Content -LiteralPath $events -Value (Event 'created') -Encoding UTF8
Check ($null -eq (Get-DbiRunningVm $events 4242 $layer)) 'created is not running'
Add-Content -LiteralPath $events -Value (Event 'running' 7777 $other) -Encoding UTF8
Check ($null -eq (Get-DbiRunningVm $events 4242 $layer)) 'another holder never selected'
Add-Content -LiteralPath $events -Value (Event 'running') -Encoding UTF8
Add-Content -LiteralPath $events -Value '{"kind":"dbi.container-event",' -Encoding UTF8
Check ((Get-DbiRunningVm $events 4242 $layer) -eq $vm) 'partial next line tolerable'
Add-Content -LiteralPath $events -Value (Event 'stopped') -Encoding UTF8
Check ($null -eq (Get-DbiRunningVm $events 4242 $layer)) 'stopped supersedes running'
Set-Content -LiteralPath $events -Value @((Event 'running'),(Event 'holder_finished')) -Encoding UTF8
Check ($null -eq (Get-DbiRunningVm $events 4242 $layer)) 'finished holder is not ready'
Set-Content -LiteralPath $events -Value @((Event 'created'),(Event 'running' 4242 $other)) -Encoding UTF8
Rejected { Get-DbiRunningVm $events 4242 $layer } 'same holder cannot change VM id'
Set-Content -LiteralPath $events -Value (Event 'running') -Encoding UTF8
$writer = [System.IO.File]::Open($events, [System.IO.FileMode]::Append, [System.IO.FileAccess]::Write, [System.IO.FileShare]::Read)
try { Check ((Get-DbiRunningVm $events 4242 $layer) -eq $vm) 'read while writer handle remains open' }
finally { $writer.Dispose() }
Rejected { Get-DbiGuestArguments ([guid]::Empty) @('--info') } 'empty VM id rejected'
Rejected { Get-DbiGuestArguments $vm @('--vmid',$other.ToString(),'--info') } 'AI cannot override VM filter'
Rejected { Get-DbiGuestArguments $vm @('--capture') } 'missing AI argument rejected'
Rejected { Get-DbiGuestArguments $vm @('--move','10','--info') } 'command token cannot be numeric data'
Rejected { Get-DbiGuestArguments $vm @('--key','256') } 'virtual key range'
Rejected { Get-DbiGuestArguments $vm @('--setres','0','1080') } 'resolution range'
$commands = @('--type','--vmid','--click','5','6','right','--key','13','up','--info')
$arguments = @(Get-DbiGuestArguments $vm $commands)
Check ($arguments[1] -eq $vm.ToString() -and $arguments[5] -eq '--vmid') 'option-looking typed text stays data'
$config = Join-Path $RunDir 'view.xml'
Write-DbiViewerConfig $config $vm 'fixture<&>user'
[xml]$xml = [System.IO.File]::ReadAllText($config)
Check ($xml.Configuration.AccountUser -eq 'fixture<&>user') 'XML account escaping'
Check ($xml.Configuration.ContainerId -eq $vm.ToString()) 'viewer VM id'
Check (-not $xml.Configuration.PSObject.Properties['AccountPassword']) 'no password XML element'
$bytes = [System.IO.File]::ReadAllBytes($config)
Check ($bytes[0] -eq 255 -and $bytes[1] -eq 254) 'viewer UTF16LE BOM'
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class DbiTestArgv {
  [DllImport("shell32.dll", CharSet=CharSet.Unicode)] static extern IntPtr CommandLineToArgvW(string text, out int count);
  [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr value);
  public static string[] Parse(string text) {
    int count; IntPtr value = CommandLineToArgvW(text, out count);
    if (value == IntPtr.Zero) throw new Exception("argv parse failed");
    try { var result = new string[count]; for(int i=0;i<count;i++) result[i]=Marshal.PtrToStringUni(Marshal.ReadIntPtr(value,i*IntPtr.Size)); return result; }
    finally { LocalFree(value); }
  }
}
'@
foreach ($value in @('', 'a b', 'a"b', 'C:\trailing\', '<Configuration foo="a\b">한글 &amp; user</Configuration>')) {
  $parsed = [DbiTestArgv]::Parse('viewer ' + (ConvertTo-DbiWindowsArgument $value))
  Check ($parsed.Count -eq 2 -and $parsed[1] -eq $value) 'Windows argv roundtrip'
}

# Execute the real launcher with a stubbed process boundary; no HCS/VM/viewer is launched.
$global:dbivmTestCalls = @()
function Start-Process {
  param($FilePath,$ArgumentList,$RedirectStandardOutput,$RedirectStandardError,$WindowStyle,[switch]$PassThru)
  $global:dbivmTestCalls += [pscustomobject]@{FilePath=$FilePath; Arguments=$ArgumentList}
  if ($RedirectStandardOutput) {
    Set-Content -LiteralPath $RedirectStandardOutput -Value @((Event 'created'),(Event 'running')) -Encoding UTF8
    return [pscustomobject]@{Id=4242; HasExited=$false}
  }
  return [pscustomobject]@{Id=4545; HasExited=$false}
}
$fakeBin = Join-Path $RunDir 'fake-bin'
New-Item -ItemType Directory -Force -Path $fakeBin | Out-Null
Set-Content -LiteralPath (Join-Path $fakeBin 'dbictl.exe') -Value 'stub boundary only'
$result = & (Join-Path $PSScriptRoot '..\scripts\dbivm.ps1') -LayerId $layer -Bin $fakeBin -WorkDir (Join-Path $RunDir 'start')
Check ($result.ContainerId -eq $vm.ToString() -and $result.HolderPid -eq 4242) 'launcher uses held VM event'
Check ($global:dbivmTestCalls.Count -eq 1) 'no unsolicited viewer'
Check ($global:dbivmTestCalls[0].Arguments -contains '--stream-events') 'launcher requests live identity'
$global:dbivmTestCalls = @()
$attached = & (Join-Path $PSScriptRoot '..\scripts\dbivm.ps1') -VmId $vm -WorkDir (Join-Path $RunDir 'attach')
Check ($global:dbivmTestCalls.Count -eq 0 -and $attached.ContainerId -eq $vm.ToString()) 'attach creates no VM'
$watched = & (Join-Path $PSScriptRoot '..\scripts\dbivm.ps1') -VmId $vm -Window -Account 'fixture<&>user' -WorkDir (Join-Path $RunDir 'viewer')
Check ($global:dbivmTestCalls.Count -eq 1 -and $watched.ViewerPid -eq 4545) 'requested viewer attaches independently'
Check ([System.IO.Path]::GetFileName($global:dbivmTestCalls[0].FilePath) -eq 'WindowsSandboxClient.exe') 'attach calls only viewer process boundary'
$dispatched = [DbiTestArgv]::Parse('viewer ' + $global:dbivmTestCalls[0].Arguments)
[xml]$dispatchedXml = $dispatched[1]
Check ($dispatched.Count -eq 2 -and $dispatchedXml.Configuration.ContainerId -eq $vm.ToString()) 'viewer receives one XML argument, not a path'
Rejected { & (Join-Path $PSScriptRoot '..\scripts\dbivm.ps1') -VmId ([guid]::Empty) -WorkDir $RunDir } 'empty attach id rejected before process boundary'
Write-Output "dbivm: $script:checks checks passed (process boundary stubbed; no live VM validation)"
