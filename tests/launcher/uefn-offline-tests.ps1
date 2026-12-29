# Functional recipe tests. No VM, browser, network helper execution, or host setting changes.
$ErrorActionPreference='Stop'
$repo=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$area=Join-Path $(if($env:DBI_TEST_OUTPUT){$env:DBI_TEST_OUTPUT}else{Join-Path $repo 'tmp\test-output'}) ('uefn-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $area -Force | Out-Null
$fail=0
function Check([bool]$Ok,[string]$Message){if($Ok){"ok   $Message"}else{"FAIL $Message";$script:fail++}}
# Import full definitions at script scope so their parameter declarations are preserved.
foreach($spec in @(
    @{File='apps\uefn\Start-UEFN.ps1';Names=@('Get-UefnAllowList','Get-UefnVmArguments','Assert-UefnInstallation','Get-UefnNetworkHelper','Invoke-UefnCli','Invoke-UefnGuest','Get-UefnRetryId')},
    @{File='apps\uefn\Guest-UEFN.ps1';Names=@('Initialize-UefnProjects','Get-UefnTunnelConfig','Get-UefnBrowserFailure','Write-UefnSignInState')},
    @{File='scripts\wintainer.ps1';Names=@('L','Split-Volume','Split-VmPath','ConvertTo-MemoryMb','Join-CommandLine','ConvertFrom-CliArgs')},
    @{File='scripts\dbi-workspace.ps1';Names=@('Remove-TransferItem','Test-TreeHasLink')}
)){
    $tokens=$null;$errors=$null;$ast=[Management.Automation.Language.Parser]::ParseFile((Join-Path $repo $spec.File),[ref]$tokens,[ref]$errors)
    Check (-not $errors) ($spec.File+' parses')
    if ($spec.File -eq 'apps\uefn\Start-UEFN.ps1') {
        $defaultSize=($ast.ParamBlock.Parameters | Where-Object { $_.Name.VariablePath.UserPath -eq 'Resolution' }).DefaultValue.Value
    }
    foreach($name in $spec.Names){
        $f=$ast.Find({param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name},$true)
        if(-not $f){throw "Missing function $name"}; . ([scriptblock]::Create($f.Extent.Text))
    }
}
try {
    $install=Join-Path $area 'Epic Games\Fortnite'
    $bin=Join-Path $install 'FortniteGame\Binaries\Win64'
    New-Item -ItemType Directory -Path $bin -Force | Out-Null
    $rejected=$false;try{Assert-UefnInstallation $install|Out-Null}catch{$rejected=$true}
    Check $rejected 'a Fortnite folder without the editor is rejected before creating a VM'
    [IO.File]::WriteAllText((Join-Path $bin 'UnrealEditorFortnite-Win64-Shipping.exe'),'fixture, not executable')
    Check ((Assert-UefnInstallation ($install+'\')) -eq $install) 'an installation with spaces and a trailing slash is normalized'
    $allow=Get-UefnAllowList
    Check ($allow -contains 'editor.unrealengine.com:443' -and $allow -notcontains '*.unrealengine.com') 'the recent projects panel uses a specific HTTPS endpoint'
    $profileDir=Join-Path $area 'guest local'
    Initialize-UefnProjects $area $profileDir
    $ini=Join-Path $profileDir 'UnrealEditorFortnite\Saved\Config\WindowsEditor\EditorPerProjectUserSettings.ini'
    $projectDir=Join-Path $area 'User\Projects'
    $lines=Get-Content -LiteralPath $ini
    Check ((Test-Path -LiteralPath $projectDir -PathType Container) -and $lines[0] -eq '[/Script/ValkyrieEditor.ValkyrieEditorConfig]' -and $lines[1] -eq ('LastCreatedProjectLocation='+$projectDir.Replace('\','/'))) 'fresh editor settings point to an existing absolute projects folder'
    [IO.File]::WriteAllText($ini,'LastCreatedProjectLocation=C:/My Projects')
    Initialize-UefnProjects $area $profileDir
    Check ([IO.File]::ReadAllText($ini) -ceq 'LastCreatedProjectLocation=C:/My Projects') 'relaunch preserves existing editor settings'
    Check ($allow -contains 'www.msftconnecttest.com:80' -and $allow -contains 'static-assets-prod.unrealengine.com') 'actual Windows probe and Epic sign-in assets are named'
    $config=Get-UefnTunnelConfig 4321
    Check ($config -match 'port: 4321' -and $config -match 'server: 127.0.0.1' -and $config -match 'MATCH,Wintainer') 'a nondefault guest relay port is used by the sole outbound'
    Check ($config -notmatch 'DIRECT|external-controller|rule-providers|proxy-providers') 'the generated configuration has no alternate egress or control server'
    $rejected=$false;try{Get-UefnTunnelConfig 0|Out-Null}catch{$rejected=$true}
    Check $rejected 'invalid guest relay port is rejected'
    $newVm=ConvertFrom-CliArgs (Get-UefnVmArguments 'uefn-test' 16 $defaultSize $install $false $false)
    Check ($newVm.Named.Resolution -eq '1600x1000' -and $newVm.Named.Allow -contains 'editor.unrealengine.com:443') 'the CLI receives the larger desktop and recent projects endpoint'
    Check ($newVm.Named.Keep -and $newVm.Named.Json -and $newVm.Named.Network -eq 'proxy' -and $newVm.Named.Share[0] -eq $install) 'the real CLI parser accepts a kept VM and its read-only installation'
    $resumed=ConvertFrom-CliArgs (Get-UefnVmArguments 'uefn-test' 16 '1280x800' $install $true $false)
    Check ($resumed.Named.Resume -eq 'uefn-test' -and -not $resumed.Named.Keep -and $resumed.Named.WaitDesktop) 'the real CLI parser resumes the named kept VM with a ready desktop'
    $actualCli=${function:Invoke-UefnCli}
    $mount=@{host_path=$install;state='Attached';read_only=$true}
    $record=@{id=[guid]::NewGuid().ToString();label='uefn-test';state='Running';memory_mb=16384;network='proxy';host_shares=@($mount)}
    Check ((Get-UefnRetryId $record 'uefn-test' $install) -eq $record.id) 'retry pins the running VM by id after checking the mounted source'
    foreach($change in @(@{last_known_record=$true},@{label='other'},@{state='Stopped'},@{network='none'},@{host_shares=@()},@{host_shares=@($mount,$mount)})){
        $invalid=$record.Clone()
        foreach($key in $change.Keys){$invalid[$key]=$change[$key]}
        $rejected=$false;try{Get-UefnRetryId $invalid 'uefn-test' $install|Out-Null}catch{$rejected=$true}
        Check $rejected ('retry rejects incompatible record: '+$change.Keys)
    }
    $mount.read_only=$false
    $rejected=$false;try{Get-UefnRetryId $record 'uefn-test' $install|Out-Null}catch{$rejected=$true}
    Check $rejected 'retry refuses a writable installation'
    $DataRoot=$area
    $EditorPid=100
    Write-UefnSignInState 'starting' $null $null
    Write-UefnSignInState 'expired' 101 $null
    $statusFile=Join-Path $area 'signin-status.json'
    Check ((Get-Content $statusFile -Raw|ConvertFrom-Json).state -eq 'expired') 'an expired sign-in replaces the browser state'
    $EditorPid=200
    Write-UefnSignInState 'starting' $null $null
    $EditorPid=100
    Write-UefnSignInState 'editor_exited' 101 $null
    Check ((Get-Content $statusFile -Raw|ConvertFrom-Json).state -eq 'starting') 'a stale watcher leaves a later retry alone'
    function Invoke-UefnCli([string[]]$Words){$script:guestCall=$Words;return [pscustomobject]@{stdout='ready';exit_code=0;timed_out=$false}}
    try {
        $reply=Invoke-UefnGuest 'abc123' "Write-Output 'fixture with spaces'" 30
        $parsed=ConvertFrom-CliArgs $script:guestCall
        Check ($parsed.Named.Json -and $parsed.Named.Exe -notmatch '--json' -and $parsed.Named.Exe -match '-EncodedCommand' -and $reply -eq 'ready') 'guest execution keeps --json before the VM instead of passing it to PowerShell'
        Check ($parsed.Named.Exe -match '-ExecutionPolicy Bypass') 'the copied recipe has process-local permission to run in a fresh guest'
    } finally { Set-Item function:Invoke-UefnCli $actualCli }
    $nativeFailure=Get-UefnBrowserFailure (New-Object ComponentModel.Win32Exception(5,'WTSQueryUserToken'))
    Check ($nativeFailure.stage -eq 'WTSQueryUserToken' -and $nativeFailure.win32 -eq 5) 'a browser launch failure preserves the failing API and numeric error without a URL'
    $wrapped=New-Object System.Exception('outer exception',(New-Object ComponentModel.Win32Exception(1314,'CreateProcessAsUser')))
    $nativeFailure=Get-UefnBrowserFailure $wrapped
    Check ($nativeFailure.stage -eq 'CreateProcessAsUser' -and $nativeFailure.win32 -eq 1314) 'a wrapped native browser error preserves the original stage and code'
    $script:UefnLauncher=Join-Path $area 'cli-error.ps1'
    [IO.File]::WriteAllText($script:UefnLauncher,'''{"ok":false,"error":"Fixture VM is missing","vm":"11111111-2222-3333-4444-555555555555"}''')
    $message='';try{Invoke-UefnCli @('start','fixture')|Out-Null}catch{$message=$_.Exception.Message}
    Check ($message -match 'Fixture VM is missing' -and $message -match '11111111-2222-3333-4444-555555555555') 'a CLI failure preserves a useful cause and VM identity'

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $source=Join-Path $area 'download-source';New-Item -ItemType Directory -Path $source | Out-Null
    $entry=Join-Path $source 'helper.exe';[IO.File]::WriteAllText($entry,'fixture data only')
    $archive=Join-Path $area 'fixture.zip';[IO.Compression.ZipFile]::CreateFromDirectory($source,$archive)
    $license=Join-Path $area 'fixture-license';[IO.File]::WriteAllText($license,'fixture license')
    $script:fixtureArchive=$archive
    $script:fixtureLicense=$license
    $pin=[pscustomobject]@{url='fixture-zip';sha256=(Get-FileHash $archive).Hash;entry='helper.exe';executable_sha256=(Get-FileHash $entry).Hash;license_url='fixture-license';license_sha256=(Get-FileHash $license).Hash}
    $script:downloads=0
    function Invoke-WebRequest {param([switch]$UseBasicParsing,$Uri,$OutFile,$TimeoutSec) $script:downloads++; Copy-Item -LiteralPath $(if($Uri -eq 'fixture-zip'){$script:fixtureArchive}else{$script:fixtureLicense}) -Destination $OutFile}
    $cache=Join-Path $area 'cache'
    $downloaded=Get-UefnNetworkHelper $cache $pin
    Check ((Get-Content -LiteralPath $downloaded -Raw) -eq 'fixture data only' -and $script:downloads -eq 2) 'pinned archive and license are downloaded and extracted as data'
    $null=Get-UefnNetworkHelper $cache $pin
    Check ($script:downloads -eq 2) 'a verified cache is reused without downloading'
    $pin.sha256='0'*64
    $rejected=$false;try{Get-UefnNetworkHelper (Join-Path $area 'bad-cache') $pin|Out-Null}catch{$rejected=$true}
    Check ($rejected -and -not (Test-Path (Join-Path $area 'bad-cache\mihomo.exe'))) 'a mismatched download is not promoted to the executable cache'

    $logDir=Join-Path $area 'launcher'
    $staging=Join-Path $logDir 'files\11111111-2222-3333-4444-555555555555\cp-in'
    New-Item -ItemType Directory -Path $staging -Force|Out-Null
    $original=Join-Path $area 'read-only.txt';[IO.File]::WriteAllText($original,'preserve source')
    (Get-Item -LiteralPath $original).IsReadOnly=$true
    $staged=Join-Path $staging 'read-only.txt';Copy-Item -LiteralPath $original -Destination $staged
    function Test-LauncherPathLinked([string]$Path){return $false}
    function L([string]$Ko,[string]$En){return $En}
    function Say([string]$Text){throw $Text}
    Remove-TransferItem $staged
    Check (-not (Test-Path -LiteralPath $staged) -and (Get-Item -LiteralPath $original).IsReadOnly -and (Get-Content $original -Raw) -eq 'preserve source') 'read-only incoming staging is removed while the original stays read-only and unchanged'
    $tree=Join-Path $staging 'folder\nested';New-Item -ItemType Directory -Path $tree -Force|Out-Null
    Copy-Item -LiteralPath $original -Destination (Join-Path $tree 'file.txt')
    Remove-TransferItem (Join-Path $staging 'folder')
    Check (-not (Test-Path (Join-Path $staging 'folder'))) 'read-only files in an incoming directory are cleaned up too'
} finally {
    $full=[IO.Path]::GetFullPath($area)
    $root=[IO.Path]::GetFullPath((Join-Path $repo 'tmp')).TrimEnd('\')+'\'
    if(-not $full.StartsWith($root,[StringComparison]::OrdinalIgnoreCase)){throw 'Test cleanup path is outside project tmp.'}
    Remove-Item -LiteralPath $full -Recurse -Force
}
"failures: $fail"
exit $fail
