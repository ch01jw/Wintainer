# Guest-side application recipe. The host launcher copies this file; it never executes it locally.
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$ExpectedComputerName,
    [ValidateSet('Start','WatchLogin')][string]$Mode = 'Start',
    [string]$DataRoot = 'C:\WintainerApps\UEFN',
    [ValidatePattern('^[0-9a-f]{64}$')][string]$HelperSha256,
    [int]$EditorPid
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
if ($ExpectedComputerName -ne [Environment]::MachineName -or
    -not [Security.Principal.WindowsIdentity]::GetCurrent().IsSystem) {
    throw 'This script must run as SYSTEM inside the specifically selected Wintainer guest.'
}
$DataRoot = [IO.Path]::GetFullPath($DataRoot).TrimEnd('\')
$toolsPath = $PSScriptRoot

function Initialize-UefnProjects([string]$Root,[string]$LocalAppData) {
    $projects = Join-Path $Root 'User\Projects'
    [IO.Directory]::CreateDirectory($projects) | Out-Null
    # A fresh guest may have no Documents folder. UEFN rejects its relative fallback.
    $config = Join-Path $LocalAppData 'UnrealEditorFortnite\Saved\Config\WindowsEditor'
    $settings = Join-Path $config 'EditorPerProjectUserSettings.ini'
    if ([IO.File]::Exists($settings)) { return }
    [IO.Directory]::CreateDirectory($config) | Out-Null
    $stream = [IO.File]::Open($settings,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write)
    try {
        $lines = @('[/Script/ValkyrieEditor.ValkyrieEditorConfig]',('LastCreatedProjectLocation=' + $projects.Replace('\','/')),'')
        $bytes = [Text.Encoding]::UTF8.GetBytes(($lines -join [Environment]::NewLine))
        $stream.Write($bytes,0,$bytes.Length)
    } finally { $stream.Dispose() }
}

function Get-UefnTunnelConfig([int]$Port) {
    if ($Port -lt 1 -or $Port -gt 65535) { throw 'Invalid guest relay port.' }
    return @"
mode: rule
log-level: warning
ipv6: false
allow-lan: false
find-process-mode: off
geo-auto-update: false
profile:
  store-selected: false
  store-fake-ip: false
sniffer:
  enable: false
tun:
  enable: true
  device: WintainerCompat
  stack: gvisor
  auto-route: true
  auto-detect-interface: false
  dns-mode: native
  dns-hijack:
    - any:53
    - tcp://any:53
  strict-route: true
  mtu: 1500
dns:
  enable: true
  listen: 127.0.0.1:1053
  ipv6: false
  enhanced-mode: fake-ip
  fake-ip-range: 198.18.0.1/16
  fake-ip-filter: []
  use-hosts: false
  use-system-hosts: false
  nameserver:
    - udp://127.0.0.1:1
  default-nameserver:
    - 127.0.0.1
proxies:
  - name: Wintainer
    type: http
    server: 127.0.0.1
    port: $Port
rules:
  - MATCH,Wintainer
"@
}

function Open-UefnAccountPortal([uri]$Url) {
    # Use the already logged-on desktop account. Edge does not run as LocalSystem.
    # This does not read account credentials or copy a host browser profile.
    if ($Url.Scheme -ne 'https' -or $Url.Host -ne 'www.epicgames.com' -or $Url.AbsolutePath -ne '/activate') {
        throw 'Unexpected Epic activation origin.'
    }
    $browser = 'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe'
    if (-not (Test-Path -LiteralPath $browser -PathType Leaf)) { throw 'Edge is not available in this guest.' }
    $session = Get-Process explorer -ErrorAction SilentlyContinue | Where-Object SessionId -gt 0 |
        Select-Object -First 1 -ExpandProperty SessionId
    if (-not $session) { throw 'A logged-on guest desktop is required for Epic sign-in.' }
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;
public static class UefnDesktopLaunch {
 [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] struct Startup {
  public int cb; public string reserved,desktop,title; public int x,y,cx,cy,xc,yc,fill,flags; public short show,reserved2; public IntPtr reservedPtr,input,output,error;
 }
 [StructLayout(LayoutKind.Sequential)] struct ProcessInfo { public IntPtr process,thread; public uint pid,tid; }
 [DllImport("wtsapi32.dll",SetLastError=true)] static extern bool WTSQueryUserToken(uint session,out IntPtr token);
 [DllImport("userenv.dll",SetLastError=true)] static extern bool CreateEnvironmentBlock(out IntPtr environment,IntPtr token,bool inherit);
 [DllImport("userenv.dll")] static extern bool DestroyEnvironmentBlock(IntPtr environment);
 [DllImport("advapi32.dll",CharSet=CharSet.Unicode,SetLastError=true)] static extern bool CreateProcessAsUser(IntPtr token,string application,StringBuilder command,IntPtr processAttrs,IntPtr threadAttrs,bool inherit,uint flags,IntPtr environment,string directory,ref Startup startup,out ProcessInfo process);
 [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
 public static uint Start(uint session,string application,string arguments) {
  IntPtr token=IntPtr.Zero,environment=IntPtr.Zero;
  try {
   if(!WTSQueryUserToken(session,out token)) throw new Win32Exception(Marshal.GetLastWin32Error(),"WTSQueryUserToken");
   if(!CreateEnvironmentBlock(out environment,token,false)) throw new Win32Exception(Marshal.GetLastWin32Error(),"CreateEnvironmentBlock");
   Startup startup=new Startup(); startup.cb=Marshal.SizeOf(typeof(Startup)); startup.desktop="winsta0\\default";
   ProcessInfo process;
   if(!CreateProcessAsUser(token,application,new StringBuilder("\""+application+"\" "+arguments),IntPtr.Zero,IntPtr.Zero,false,0x400,environment,null,ref startup,out process)) throw new Win32Exception(Marshal.GetLastWin32Error(),"CreateProcessAsUser");
   CloseHandle(process.thread); CloseHandle(process.process); return process.pid;
  } finally { if(environment!=IntPtr.Zero)DestroyEnvironmentBlock(environment); if(token!=IntPtr.Zero)CloseHandle(token); }
 }
}
'@
    # The short-lived device URL stays in memory. No URL, code, password or token is written to our status file.
    return [UefnDesktopLaunch]::Start($session,$browser,('--no-first-run --new-window "'+$Url.AbsoluteUri+'"'))
}

function Get-UefnBrowserFailure([Exception]$Exception) {
    $failure = [ordered]@{stage='browser_preparation';win32=$null}
    $current = $Exception
    while ($current) {
        if ($current -is [ComponentModel.Win32Exception]) {
            $failure.win32 = $current.NativeErrorCode
            if ($current.Message -in 'WTSQueryUserToken','CreateEnvironmentBlock','CreateProcessAsUser') { $failure.stage=$current.Message }
            break
        }
        $current = $current.InnerException
    }
    return $failure
}

function Write-UefnSignInState($State,$BrowserPid,$Failure) {
    if ($State -ne 'starting') {
        $current = Get-Content -LiteralPath (Join-Path $DataRoot 'signin-status.json') -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($current.editor_pid -ne $EditorPid) { return }
    }
    @{state=$State;editor_pid=$EditorPid;browser_pid=$BrowserPid;failure=$Failure;time=[DateTime]::UtcNow.ToString('o')} |
        ConvertTo-Json -Compress | Set-Content -LiteralPath (Join-Path $DataRoot 'signin-status.json') -Encoding UTF8
}

if ($Mode -eq 'WatchLogin') {
    $state = 'no_sign_in_request'
    $browserPid = $null
    $failure = $null
    try {
        $deadline = [DateTime]::UtcNow.AddMinutes(20)
        $editorStarted = (Get-Process -Id $EditorPid).StartTime.ToUniversalTime()
        $log = Join-Path $DataRoot 'Logs\UEFN.log'
        while ([DateTime]::UtcNow -lt $deadline) {
            if (-not (Get-Process -Id $EditorPid -ErrorAction SilentlyContinue)) { $state='editor_exited'; break }
            if ((Test-Path -LiteralPath $log) -and (Get-Item -LiteralPath $log).LastWriteTimeUtc -ge $editorStarted) {
                if ((Get-Content -LiteralPath $log -Tail 300 -Encoding UTF8) -match 'EOS_Auth_PinGrantExpired') {
                    $state='expired'
                    break
                }
                if ($browserPid) { Start-Sleep -Seconds 5; continue }
                $entry = Select-String -LiteralPath $log -Pattern 'VerificationUrlComplete=(https://www\.epicgames\.com/activate\?[^\s]+)' |
                    Select-Object -Last 1
                if ($entry) {
                    $browserPid = Open-UefnAccountPortal ([uri]$entry.Matches[0].Groups[1].Value)
                    $state = 'browser_opened'
                    Write-UefnSignInState $state $browserPid $null
                    $entry = $null
                }
            }
            Start-Sleep -Seconds 3
        }
    } catch { $state='browser_unavailable'; $failure=Get-UefnBrowserFailure $_.Exception }
    Write-UefnSignInState $state $browserPid $failure
    if ($failure) {
        # A bounded diagnostic contains only the stage and numeric code, never the device URL.
        Write-Error ("Epic browser could not open: {0} (Win32 {1}). See signin-status.json." -f $failure.stage,$failure.win32) -ErrorAction Continue
        exit 1
    }
    exit 0
}

if (-not $HelperSha256) { throw 'The pinned network helper SHA-256 is required.' }
if (Get-Process UnrealEditorFortnite-Win64-Shipping -ErrorAction SilentlyContinue) {
    throw 'UEFN is already running in this VM. Use its existing window.'
}
$editors = @(68..90 | ForEach-Object {
    $path = '{0}:\FortniteGame\Binaries\Win64\UnrealEditorFortnite-Win64-Shipping.exe' -f [char]$_
    if (Test-Path -LiteralPath $path -PathType Leaf) { $path }
})
if ($editors.Count -ne 1) { throw 'Exactly one mounted Fortnite installation containing UEFN is required.' }
$editor = $editors[0]
foreach ($folder in @('DDC','Logs','Temp')) { New-Item -ItemType Directory -Path (Join-Path $DataRoot $folder) -Force | Out-Null }
Initialize-UefnProjects $DataRoot $env:LOCALAPPDATA
$helper = Join-Path $toolsPath 'mihomo.exe'
if ((Get-FileHash -LiteralPath $helper -Algorithm SHA256).Hash -ine $HelperSha256) { throw 'Guest network helper hash mismatch.' }
$proxy = [uri]$env:HTTPS_PROXY
if (-not $proxy -or $proxy.Scheme -ne 'http' -or $proxy.Host -ne '127.0.0.1' -or $proxy.UserInfo) {
    throw 'This recipe requires Wintainer network mode proxy with its guest-local relay.'
}
$config = Join-Path $toolsPath 'config.yaml'
[IO.File]::WriteAllText($config,(Get-UefnTunnelConfig $proxy.Port),(New-Object Text.UTF8Encoding($false)))
& $helper -t -d $toolsPath -f $config 2>&1 | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'The guest network compatibility configuration was rejected.' }
# NCSI uses ordinary HTTP. Leave HTTPS clients on the existing relay, and let ordinary HTTP use
# the guest TUN (which converts it to CONNECT through that SAME relay and host allow list).
& netsh.exe winhttp set proxy "proxy-server=https=127.0.0.1:$($proxy.Port)" 'bypass-list=<local>' | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'Could not configure the guest WinHTTP proxy.' }
$network = Get-Process mihomo -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $helper } | Select-Object -First 1
if (-not $network) {
    $network = Start-Process -FilePath $helper -ArgumentList @('-d',('"'+$toolsPath+'"'),'-f',('"'+$config+'"')) -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput (Join-Path $toolsPath 'network.stdout.log') -RedirectStandardError (Join-Path $toolsPath 'network.stderr.log')
}
$nlm = [Activator]::CreateInstance([type]::GetTypeFromCLSID([guid]'DCB00C01-570F-4A9B-8D69-199FDBA5723B'))
$deadline = [DateTime]::UtcNow.AddSeconds(60)
do {
    $network.Refresh()
    if ($network.HasExited) { throw 'The guest network compatibility helper exited. Inspect its guest-local log.' }
    $connected = $nlm.IsConnectedToInternet
    if ($connected) { break }
    Start-Sleep -Seconds 1
} while ([DateTime]::UtcNow -lt $deadline)
if (-not $connected) { throw 'The guest has not passed the actual Windows Internet connectivity probe.' }
# These variables affect only this process and the editor it starts; the installed Fortnite folder stays read-only.
[Environment]::SetEnvironmentVariable('UE-LocalDataCachePath',(Join-Path $DataRoot 'DDC'),'Process')
$env:TEMP = Join-Path $DataRoot 'Temp'
$env:TMP = $env:TEMP
$arguments = @('-UserDir="'+(Join-Path $DataRoot 'User')+'"',
    '-ABSLOG="'+(Join-Path $DataRoot 'Logs\UEFN.log')+'"','-httpproxy="'+$proxy.AbsoluteUri+'"')
$process = Start-Process -FilePath $editor -WorkingDirectory (Split-Path $editor -Parent) -ArgumentList $arguments -PassThru
$EditorPid = $process.Id
Write-UefnSignInState 'starting' $null $null
$watch = "& '"+($PSCommandPath -replace "'","''")+"' -ExpectedComputerName '"+$ExpectedComputerName+"' -Mode WatchLogin -DataRoot '"+($DataRoot -replace "'","''")+"' -EditorPid "+$process.Id
$encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($watch))
# Process-local policy permits this copied recipe in a fresh guest; no persisted policy is changed.
$null = Start-Process powershell.exe -WindowStyle Hidden -ArgumentList @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-EncodedCommand',$encoded)
[pscustomobject]@{started=$true;editor_pid=$process.Id;network_pid=$network.Id;internet_connected=[bool]$connected;data_root=$DataRoot;sign_in='when_requested_in_guest_browser'} | ConvertTo-Json -Compress
