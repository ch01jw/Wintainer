<#
.SYNOPSIS
Starts the installed UEFN in a kept Wintainer VM, with a writable cache and guest-only network compatibility.
.EXAMPLE
.\apps\uefn\Start-UEFN.ps1 -FortnitePath 'D:\Epic Games\Fortnite'
.EXAMPLE
.\apps\uefn\Start-UEFN.ps1 -FortnitePath 'D:\Epic Games\Fortnite' -Resume
.EXAMPLE
.\apps\uefn\Start-UEFN.ps1 -FortnitePath 'D:\Epic Games\Fortnite' -Retry
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$FortnitePath,
    [ValidatePattern('^[a-zA-Z0-9_-]{1,32}$')][string]$Name = 'uefn',
    [ValidateRange(16,32)][int]$MemoryGb = 16,
    [ValidatePattern('^[0-9]{3,4}x[0-9]{3,4}$')][string]$Resolution = '1600x1000',
    [string]$Launcher,
    [string]$CachePath,
    [switch]$Resume,
    [switch]$Retry,
    [switch]$Temporary,
    [switch]$NoView
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

function Get-UefnAllowList {
    # Public Epic distribution endpoints, the observed hotfix CDN, the account portal's assets,
    # and Microsoft's actual connectivity probe. The host still checks every destination/address.
    return @('epicgames.com','*.epicgames.com','epicgames.dev','*.epicgames.dev',
        'epicgames.net','*.epicgames.net','egdownload.fastly-edge.com',
        'epicgames-download1.akamaized.net','egs-cloudfront-chunks.epicgamescdn.com',
        'd9hrb6l2qyimt.cloudfront.net','static-assets-prod.unrealengine.com','editor.unrealengine.com:443',
        'hcaptcha.com','*.hcaptcha.com','www.msftconnecttest.com:80')
}

function Assert-UefnInstallation([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path).TrimEnd('\')
    $exe = Join-Path $full 'FortniteGame\Binaries\Win64\UnrealEditorFortnite-Win64-Shipping.exe'
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
        throw "UEFN was not found in this Fortnite installation: $full"
    }
    return $full
}

function Get-UefnVmArguments([string]$VmName,[int]$Memory,[string]$Size,[string]$Install,[bool]$ResumeVm,[bool]$Disposable) {
    if ($ResumeVm -and $Disposable) { throw '-Resume and -Temporary cannot be combined.' }
    $words = if ($ResumeVm) { @('start',$VmName) } else { @('run','--name',$VmName) }
    if (-not $ResumeVm -and -not $Disposable) { $words += '--keep' }
    $words += @('-m',"${Memory}g",'-d','--wait-desktop','--resolution',$Size,
        '-v',"${Install}:ro",'--network','proxy','--allow',((Get-UefnAllowList) -join ','),'--json')
    return $words
}

function Get-UefnRetryId($Record,[string]$VmName,[string]$Install) {
    if ($Record.last_known_record -or $Record.state -ne 'Running' -or $Record.label -ine $VmName -or
        $Record.id -notmatch '^[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}$' -or
        $Record.network -ne 'proxy' -or $Record.memory_mb -lt 16384) {
        throw 'Retry needs the named running UEFN VM with proxy networking and at least 16 GB. For a stopped kept VM use -Resume.'
    }
    $shares = @($Record.host_shares | Where-Object { $_.host_path -ieq $Install -and $_.state -eq 'Attached' })
    if ($shares.Count -ne 1 -or $shares[0].read_only -isnot [bool] -or -not $shares[0].read_only) {
        throw 'Retry requires the same read-only Fortnite mount.'
    }
    return [string]$Record.id
}

function Get-UefnNetworkHelper([string]$Directory, $Pin) {
    # Download and extract data only. This executable is NEVER run on the host.
    $Directory = [IO.Path]::GetFullPath($Directory)
    New-Item -ItemType Directory -Path $Directory -Force | Out-Null
    $exe = Join-Path $Directory 'mihomo.exe'
    $license = Join-Path $Directory 'LICENSE.mihomo.txt'
    $ready = (Test-Path -LiteralPath $exe -PathType Leaf) -and
        ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -ieq $Pin.executable_sha256)
    if (-not $ready) {
        $download = Join-Path $Directory (([guid]::NewGuid().ToString('N')) + '.zip.partial')
        $unpacked = Join-Path $Directory (([guid]::NewGuid().ToString('N')) + '.exe.partial')
        try {
            Invoke-WebRequest -UseBasicParsing -Uri $Pin.url -OutFile $download -TimeoutSec 180
            if ((Get-FileHash -LiteralPath $download -Algorithm SHA256).Hash -ine $Pin.sha256) {
                throw 'The network helper archive does not match the pinned SHA-256.'
            }
            Add-Type -AssemblyName System.IO.Compression.FileSystem
            $zip = [IO.Compression.ZipFile]::OpenRead($download)
            try {
                $entry = $zip.GetEntry([string]$Pin.entry)
                if (-not $entry -or $entry.Length -gt 128MB) { throw 'Unexpected network helper archive.' }
                # Extract this one known file to our chosen name, never paths supplied by the archive.
                $zipStream = $entry.Open()
                try {
                    $output = [IO.File]::Open($unpacked, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
                    try { $zipStream.CopyTo($output) } finally { $output.Dispose() }
                } finally { $zipStream.Dispose() }
            } finally { $zip.Dispose() }
            if ((Get-FileHash -LiteralPath $unpacked -Algorithm SHA256).Hash -ine $Pin.executable_sha256) {
                throw 'The network helper executable does not match the pinned SHA-256.'
            }
            Move-Item -LiteralPath $unpacked -Destination $exe -Force
        } finally {
            foreach ($part in @($download,$unpacked)) {
                if (Test-Path -LiteralPath $part -PathType Leaf) { Remove-Item -LiteralPath $part -Force }
            }
        }
    }
    if (-not (Test-Path -LiteralPath $license -PathType Leaf) -or
        (Get-FileHash -LiteralPath $license -Algorithm SHA256).Hash -ine $Pin.license_sha256) {
        $licensePart = Join-Path $Directory (([guid]::NewGuid().ToString('N')) + '.license.partial')
        try {
            Invoke-WebRequest -UseBasicParsing -Uri $Pin.license_url -OutFile $licensePart -TimeoutSec 60
            if ((Get-FileHash -LiteralPath $licensePart -Algorithm SHA256).Hash -ine $Pin.license_sha256) {
                throw 'The network helper license does not match the pinned SHA-256.'
            }
            Move-Item -LiteralPath $licensePart -Destination $license -Force
        } finally { if (Test-Path -LiteralPath $licensePart) { Remove-Item -LiteralPath $licensePart -Force } }
    }
    return $exe
}

function Invoke-UefnCli([string[]]$Words) {
    $global:LASTEXITCODE = 0
    $lines = @(& $script:UefnLauncher @Words)
    $code = $LASTEXITCODE
    $json = $null
    foreach ($line in $lines) {
        if ([string]$line -match '^\s*\{') {
            try { $json = [string]$line | ConvertFrom-Json } catch { }
        }
    }
    if ($code -ne 0 -or -not $json -or -not $json.ok) {
        $detail = ''
        if ($json -and $json.error) {
            $message = if ($json.error -is [string]) { [string]$json.error } else { [string]$json.error.message }
            # Never forward a command line, URL query, or credential-like error text into our diagnostics.
            if ($message -notmatch '(?i)token|secret|password|authorization|oauth|credential|usercode|encodedcommand') {
                $message = $message -replace '(https?://[^\s?]+)\?[^\s]+','$1?[redacted]'
                $message = $message -replace '[\x00-\x1f\x7f]',' '
                $detail = ' '+$message.Substring(0,[Math]::Min(300,$message.Length))
            }
        }
        if ($json -and [string]$json.vm -match '^[a-fA-F0-9-]{36}$') { $detail += ' VM: '+[string]$json.vm }
        if ($json -and $json.ok -and $null -ne $json.exit_code) { $detail += ' Guest process exit: '+[string]$json.exit_code }
        throw "Wintainer '$($Words[0])' failed (exit $code).$detail"
    }
    return $json
}

function Invoke-UefnGuest([string]$Vm, [string]$Script, [int]$Timeout=120) {
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($Script))
    $reply = Invoke-UefnCli @('exec','--timeout',"$Timeout",'--encoding','utf8','--json',$Vm,
        'powershell.exe','-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-EncodedCommand',$encoded)
    if ($reply.timed_out -or $reply.exit_code -ne 0) { throw 'UEFN guest preparation failed. Inspect this VM before retrying.' }
    return $reply.stdout
}

if (([int]$Resume.IsPresent + [int]$Temporary.IsPresent + [int]$Retry.IsPresent) -gt 1) {
    throw 'Choose only one of -Retry, -Resume or -Temporary.'
}
$FortnitePath = Assert-UefnInstallation $FortnitePath
if (-not $Launcher) {
    $packageRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
    $Launcher = Join-Path $packageRoot 'wintainer.ps1'
    if (-not (Test-Path -LiteralPath $Launcher)) { $Launcher = Join-Path $packageRoot 'scripts\wintainer.ps1' }
}
if (-not (Test-Path -LiteralPath $Launcher -PathType Leaf)) { throw "Wintainer launcher not found: $Launcher" }
$script:UefnLauncher = [IO.Path]::GetFullPath($Launcher)
if ($Retry) {
    $record = (& $script:UefnLauncher inspect $Name | Out-String) | ConvertFrom-Json
    $vm = Get-UefnRetryId $record $Name $FortnitePath
    $active = Invoke-UefnGuest $vm "[bool](Get-Process UnrealEditorFortnite-Win64-Shipping -ErrorAction SilentlyContinue)"
    if (([string]$active).Trim() -ne 'False') {
        throw 'Close UEFN or dismiss its expired login dialog in the VM before using -Retry. No running editor was stopped.'
    }
}
if (-not $CachePath) { $CachePath = Join-Path $env:LOCALAPPDATA 'Wintainer\downloads\mihomo-1.19.36' }
$pin = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'mihomo.json') -Raw -Encoding UTF8 | ConvertFrom-Json
if (-not $Retry) {
    $helper = Get-UefnNetworkHelper $CachePath $pin
    $words = Get-UefnVmArguments $Name $MemoryGb $Resolution $FortnitePath ([bool]$Resume) ([bool]$Temporary)
    $started = Invoke-UefnCli $words
    $vm = [string]$started.vm
    if (-not $vm -or $started.partial) { throw 'The VM was not fully prepared; UEFN has not been started.' }
}
$guestTools = 'C:\WintainerApps\UEFN\Tools'
try {
    $machine = Invoke-UefnGuest $vm "New-Item -ItemType Directory -Path '$guestTools' -Force | Out-Null; [Environment]::MachineName"
    $machine = ([string]$machine).Trim()
    if ($machine -notmatch '^[A-Za-z0-9-]{1,63}$') { throw 'Could not identify the guest computer.' }
    if ($Retry) {
        # The running helper holds its executable open. Reuse only the installed, pinned guest copy.
        $digest = Invoke-UefnGuest $vm "(Get-FileHash -LiteralPath '$guestTools\mihomo.exe' -Algorithm SHA256 -ErrorAction SilentlyContinue).Hash"
        if (([string]$digest).Trim() -ine $pin.executable_sha256) {
            throw 'The running VM does not have the expected UEFN helper. Stop the kept VM and use -Resume.'
        }
    } else {
        $null = Invoke-UefnCli @('cp',$helper,"${vm}:$guestTools\mihomo.exe",'--json')
        $null = Invoke-UefnCli @('cp',(Join-Path $CachePath 'LICENSE.mihomo.txt'),"${vm}:$guestTools\LICENSE.mihomo.txt",'--json')
    }
    $null = Invoke-UefnCli @('cp',(Join-Path $PSScriptRoot 'Guest-UEFN.ps1'),"${vm}:$guestTools\Guest-UEFN.ps1",'--json')
    $reply = Invoke-UefnGuest $vm ("& '$guestTools\Guest-UEFN.ps1' -ExpectedComputerName '$machine' -HelperSha256 '$($pin.executable_sha256)'") 120
    Write-Output $reply
    Write-Host "UEFN started in $Name ($vm). Complete Epic sign-in in its browser when asked."
    Write-Host 'For new projects, use the guest folder C:\WintainerApps\UEFN\User\Projects if the location field shows a relative path.'
    if (-not $NoView) { & $script:UefnLauncher view $vm }
    if ($Temporary -or ($Retry -and -not $record.kept)) { Write-Warning 'This VM is temporary. Copy your projects out before stopping it.' }
    else { Write-Host 'The VM disk is kept. Stop it with wintainer stop; use this script with -Resume to open it again.' }
} catch {
    Write-Warning "UEFN setup did not finish. VM $vm is still available for inspection."
    throw
}
