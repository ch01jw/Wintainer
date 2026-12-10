# Offline check of the Docker-style command line (scripts/wintainer.ps1, 2026-11-03): how docker-style arguments
# become the core's parameters, the volume / memory / command-line rules, the core's VM lookup by name or id prefix
# and its ps rows, and the forwarding of the old PowerShell-style commands. The core is replaced by a stand-in that
# only reports what it received; no VM, no dbictl. Files only under the test output folder.
$ErrorActionPreference = 'Stop'
$front = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\scripts\wintainer.ps1'))
$corePath = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\scripts\dbi-workspace.ps1'))
$fail = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "ok   $what" } else { "FAIL $what"; $script:fail++ } }
# The functions' text from a script's AST (dot-sourced below, at script level, so they stay defined).
function Get-FunctionText([string]$path, [string[]]$names) {
    $tokens = $null; $errors = $null
    $ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$tokens, [ref]$errors)
    if ($errors.Count) { throw "parse errors in ${path}: $($errors[0].Message)" }
    return (@(foreach ($name in $names) {
        $f = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true)
        if (-not $f) { throw "missing $name" }
        $f.Extent.Text
    }) -join "`n")
}
. ([scriptblock]::Create((Get-FunctionText $front 'L', 'Get-WintainerLanguage', 'Get-WintainerTheme', 'Set-LanguageSetting', 'Show-Usage', 'Split-Volume', 'Split-VmPath', 'ConvertTo-MemoryMb', 'Join-CommandLine', 'ConvertFrom-CliArgs')))
# The messages these checks match are the Korean ones (the language a test run has not chosen).
$script:WintainerLang = 'ko'
. ([scriptblock]::Create((Get-FunctionText $corePath 'Test-Ended', 'Find-Workspace', 'Find-OneWorkspace', 'Format-Age', 'ConvertTo-PsRow',
    'ConvertTo-KeyCodes', 'Get-CleanOutput', 'ConvertTo-ExitCode', 'ConvertTo-AsciiJson', 'Get-OutputEncoding', 'Test-TreeHasLink',
    'Get-CopyRefusal', 'Copy-PlainTree', 'Test-NameSurrogate', 'Use-LauncherNative', 'Test-VolumeDevice', 'Get-DriveRefusal', 'Test-LinkAt', 'Get-RealPath', 'Get-HostPathForCopy',
    'Test-LauncherPathLinked', 'Remove-TransferItem', 'Clear-StaleActionFiles')))
# What the launcher would say to a person is not part of these checks.
function Say([string]$text) { }
. ([scriptblock]::Create((Get-FunctionText $front 'Get-CleanText')))
function Throws([scriptblock]$b) { try { $null = & $b; return '' } catch { return $_.Exception.Message } }

# ---- exec, cp and the input commands: the core's own rules (2026-12-03) ----
Check ((ConvertTo-KeyCodes 'enter') -join ',' -eq '13' -and (ConvertTo-KeyCodes 'Ctrl+S') -join ',' -eq '17,83' -and (ConvertTo-KeyCodes 'alt+f4') -join ',' -eq '18,115' -and
       (ConvertTo-KeyCodes 'win+r') -join ',' -eq '91,82' -and (ConvertTo-KeyCodes 'ctrl+shift+esc') -join ',' -eq '17,16,27' -and (ConvertTo-KeyCodes '5') -join ',' -eq '53' -and
       (ConvertTo-KeyCodes 'f24') -join ',' -eq '135' -and (ConvertTo-KeyCodes '013') -join ',' -eq '13') 'key names, letters, digits, function keys and codes become virtual-key codes'
Check ((ConvertTo-KeyCodes 'enter') -is [int[]] -and (ConvertTo-KeyCodes 'enter').Count -eq 1) 'one key is still a list of one'
Check ((Throws { ConvertTo-KeyCodes 'ctrl+banana' }) -match 'banana' -and (Throws { ConvertTo-KeyCodes 'a+a' }) -ne '' -and (Throws { ConvertTo-KeyCodes 'f25' }) -ne '' -and
       (Throws { ConvertTo-KeyCodes '1+2+3+4+5+6+7' }) -ne '' -and (Throws { ConvertTo-KeyCodes '' }) -ne '') 'an unknown key, a repeated key, f25, seven keys and nothing are refused'
Check ((Get-CleanOutput "a`tb$([char]27)[2Jc$([char]7)d$([char]0x202e)e") -eq "a`tb[2Jcde") 'program output keeps tabs and loses escape, bell and text-reordering characters'
Check ((ConvertTo-ExitCode 0) -eq 0 -and (ConvertTo-ExitCode 7) -eq 7 -and (ConvertTo-ExitCode 3221225477) -eq -1073741819 -and (ConvertTo-ExitCode 4294967295) -eq -1) 'a Windows exit code keeps its 32 bits'
$json = ConvertTo-AsciiJson ([ordered]@{ ok = $true; name = '보고서 "1"'; list = @(1) })
Check ($json -notmatch '[^\x20-\x7e]' -and ($json | ConvertFrom-Json).name -eq '보고서 "1"' -and $json -match '"list":\[1\]') "a JSON result is one ASCII line that reads back the same: $json"
Check ((Get-OutputEncoding 'utf8').CodePage -eq 65001 -and (Get-OutputEncoding '437').CodePage -eq 437 -and (Get-OutputEncoding 'oem').CodePage -gt 0 -and (Get-OutputEncoding '').CodePage -gt 0 -and
       (Throws { Get-OutputEncoding 'klingon' }) -ne '') 'output encodings: utf8, a code page number, oem by default; anything else is refused'
Check ((Get-CleanText ("a" + [char]27 + "[31mb" + [char]0x202e + "c" + [char]0x061c + "d`te")) -eq "a[31mbcd`te") 'an error text loses escape and text-reordering characters'
# cp: which paths of this PC may be an end of a copy (the launcher's own folders never; a destination also never
# Windows, ProgramData or the product folder).
$Root = 'C:\mb\root'; $logDir = 'C:\mb\root.launcher'; $dbictl = 'C:\mb\app\dbictl.exe'
Check ((Get-CopyRefusal 'C:\data\in.csv' $false) -eq '' -and (Get-CopyRefusal 'C:\data' $true) -eq '' -and (Get-CopyRefusal (Join-Path $env:windir 'win.ini') $false) -eq '') 'an ordinary path is fine either way; a file of Windows may be copied into a VM'
Check ((Get-CopyRefusal 'C:\' $false) -ne '' -and (Get-CopyRefusal 'C:\mb' $false) -ne '' -and (Get-CopyRefusal 'C:\mb\root.launcher\files' $false) -ne '' -and
       (Get-CopyRefusal 'relative\x' $false) -ne '' -and (Get-CopyRefusal '\\server\share\x' $false) -ne '') 'a source that is a drive root, holds or lies in the launcher folders, or is no full local path is refused'
Check ((Get-CopyRefusal (Join-Path $env:windir 'System32') $true) -ne '' -and (Get-CopyRefusal $env:ProgramData $true) -ne '' -and (Get-CopyRefusal 'C:\mb\app\x' $true) -ne '' -and
       (Get-CopyRefusal 'C:\' $true) -ne '' -and (Get-CopyRefusal 'C:\MB\ROOT\x' $true) -ne '') 'a destination in Windows, ProgramData, the product folder or the work folder is refused (any letter case)'
# cp: the rules look at one spelling of a path, the one Windows itself ends up with (host-safety review 2026-12-04).
$dotted = Get-HostPathForCopy ($env:ProgramData + '.') $true
Check ($dotted -eq $env:ProgramData -and (Get-CopyRefusal $dotted $true) -ne '') "a trailing dot is dropped before the rules look, so 'ProgramData.' is refused as ProgramData: $dotted"
$shortName = try { [string](New-Object -ComObject Scripting.FileSystemObject).GetFolder($env:ProgramData).ShortPath } catch { '' }
if ($shortName -and $shortName -ne $env:ProgramData) {
    $long = Get-HostPathForCopy (Join-Path $shortName 'no-such-folder\y.txt') $true
    Check ($long -eq (Join-Path $env:ProgramData 'no-such-folder\y.txt') -and (Get-CopyRefusal $long $true) -ne '') "a short (8.3) name is read as the folder it names: $shortName -> $long"
} else { 'skip ProgramData has no short name on this PC' }
Check ((Get-CopyRefusal (Get-HostPathForCopy '\\server\share\x' $true) $true) -ne '') 'a path that is no local drive path is still refused by the rules'
# cp (host-safety review 2026-12-07): a drive letter must stand for a volume of this PC; a protected folder is
# known under its long names too; a path takes no pattern.
Check ((Test-VolumeDevice '\Device\HarddiskVolume3') -and -not (Test-VolumeDevice '\??\C:\ProgramData') -and -not (Test-VolumeDevice '') -and
       -not (Test-VolumeDevice '\Device\LanmanRedirector\;Z:0000000000012345\localhost\C$') -and -not (Test-VolumeDevice '\Device\Mup\;Z:0\localhost\C$') -and -not (Test-VolumeDevice '\Device\HarddiskVolume3\ProgramData') -and
       -not (Test-VolumeDevice '\Device\Mup')) 'a letter that stands for a folder (subst, or a folder of a volume), a network place or nothing is no volume of this PC'
$unused = [string](@([char[]]'QRSTUVWXYZKLMNOP' | Where-Object { ([Environment]::GetLogicalDrives() -notcontains ("${_}:\")) }) | Select-Object -First 1)
Check ((Get-DriveRefusal $env:SystemDrive.Substring(0, 1)) -eq '' -and (-not $unused -or ((Get-DriveRefusal $unused) -ne '' -and (Get-CopyRefusal "${unused}:\data\x" $true) -ne ''))) "the system drive is a volume of this PC; a letter that names no drive is refused ($unused)"
if ($shortName -and $shortName -ne $env:ProgramData) {
    $Root = Join-Path $shortName 'mb-cli-test\root'; $logDir = $Root + '.launcher'
    Check ((Get-CopyRefusal (Join-Path $env:ProgramData 'mb-cli-test\root\x') $false) -ne '' -and (Get-CopyRefusal (Join-Path $env:ProgramData 'mb-cli-test') $false) -ne '' -and
           (Get-CopyRefusal (Join-Path $env:ProgramData 'mb-cli-other\x') $false) -eq '') 'a work folder configured under a short (8.3) name is protected under its long name too'
    $Root = 'C:\mb\root'; $logDir = 'C:\mb\root.launcher'
} else { 'skip ProgramData has no short name on this PC (protected folder under a short name)' }
Check ((Throws { Get-HostPathForCopy (Join-Path $env:SystemDrive 'Program?ata\x') $true }) -ne '' -and (Throws { Get-HostPathForCopy (Join-Path $env:SystemDrive 'Prog*\x') $false }) -ne '') 'a path with * or ? is refused, not read as the folder the pattern finds'
# Request files left by a call that was ended from outside are removed by the next run; a live call's file stays.
$logDir = Join-Path ([IO.Path]::GetTempPath()) ("wintainer-cli-actions-{0}" -f $PID)
try {
    New-Item -ItemType Directory -Force -Path $logDir | Out-Null
    $gone = 4194300
    while (Get-Process -Id $gone -ErrorAction SilentlyContinue) { $gone -= 4 }
    foreach ($name in "action-type-$gone-123456.json", "action-job-$gone.json", "action-key-esc-$gone-000001.json", "action-info-$gone-123456.json", "action-type-$PID-123456.json", "action-job-$PID.json", "action-info-$PID-123456.json", 'action-notes.json', 'settings.json') {
        [IO.File]::WriteAllText((Join-Path $logDir $name), '{}')
    }
    # What a launcher before 2026-12-05 left behind per VM start (no process in the name): removed when it is the fixed
    # 14 bytes and old; a fresh one (a launcher of that version may still be asking) and a file of another size stay.
    foreach ($name in 'action-info-101010.json', 'action-info-202020.json') { [IO.File]::WriteAllText((Join-Path $logDir $name), '{"cmd":"info"}') }
    [IO.File]::WriteAllText((Join-Path $logDir 'action-info-303030.json'), '{"cmd":"something else"}')
    # The same 14 bytes long, but another text: not the old launcher's file, so it stays.
    [IO.File]::WriteAllText((Join-Path $logDir 'action-info-404040.json'), '{"cmd":"inf0"}')
    foreach ($name in 'action-info-101010.json', 'action-info-303030.json', 'action-info-404040.json') { (Get-Item -LiteralPath (Join-Path $logDir $name)).LastWriteTime = (Get-Date).AddHours(-2) }
    $script:actionFilesSwept = $false
    Clear-StaleActionFiles
    $left = (@(Get-ChildItem -LiteralPath $logDir -File | ForEach-Object { $_.Name }) | Sort-Object) -join ','
    $want = (@("action-job-$PID.json", 'action-notes.json', "action-type-$PID-123456.json", "action-info-$PID-123456.json", 'action-info-202020.json', 'action-info-303030.json', 'action-info-404040.json', 'settings.json') | Sort-Object) -join ','
    Check ($left -eq $want) "request files of a process that is gone and an old launcher's old question file are removed; a running one's and other files (also one of the same size with another text) stay: $left"
} finally {
    if (Test-Path -LiteralPath $logDir) { [IO.Directory]::Delete($logDir, $true) }
    $logDir = 'C:\mb\root.launcher'
}
$linkArea = Join-Path ([IO.Path]::GetTempPath()) ("wintainer-cli-links-{0}" -f $PID)
$closedSet = $false
try {
    New-Item -ItemType Directory -Force -Path (Join-Path $linkArea 'plain\inner'), (Join-Path $linkArea 'holds') | Out-Null
    [IO.File]::WriteAllText((Join-Path $linkArea 'plain\inner\a.txt'), 'a')
    & cmd.exe /c "mklink /J `"$(Join-Path $linkArea 'holds\link')`" `"$(Join-Path $linkArea 'plain')`"" | Out-Null
    $made = Test-Path -LiteralPath (Join-Path $linkArea 'holds\link')
    Check (-not (Test-TreeHasLink (Join-Path $linkArea 'plain')) -and -not (Test-TreeHasLink (Join-Path $linkArea 'plain\inner\a.txt'))) 'a plain tree and a plain file hold no link'
    if ($made) { Check ((Test-TreeHasLink (Join-Path $linkArea 'holds')) -and (Test-TreeHasLink (Join-Path $linkArea 'holds\link'))) 'a junction is found, as the item itself or inside a tree' }
    else { 'skip a junction could not be made here' }
    # The path of a cp on this PC: real names, and for a destination no junction on the way.
    $areaLong = Get-HostPathForCopy $linkArea $false
    $areaPlain = (Throws { Get-HostPathForCopy (Join-Path $linkArea 'plain\inner\new.txt') $true }) -eq ''
    if ($made -and $areaPlain) {
        Check ((Get-HostPathForCopy (Join-Path $linkArea 'PLAIN\INNER\new.txt') $true) -ceq (Join-Path $areaLong 'plain\inner\new.txt')) 'a destination gets the names its folders really have'
        Check ((Throws { Get-HostPathForCopy (Join-Path $linkArea 'holds\link\inner\new.txt') $true }) -ne '') 'a destination through a junction is refused'
        Check ((Get-HostPathForCopy (Join-Path $linkArea 'holds\link\inner\a.txt') $false) -eq (Join-Path $areaLong 'holds\link\inner\a.txt')) 'a source may lie behind a junction'
        Check ((Test-NameSurrogate (Join-Path $linkArea 'holds\link')) -and -not (Test-NameSurrogate (Join-Path $linkArea 'plain'))) 'a junction is another name for some other place; a plain folder is not'
    } else { 'skip the junction checks of the cp path (no junction here, or the temp folder itself lies behind a link)' }
    # Copy-PlainTree: a tree arrives whole and plain; a link anywhere stops the copy.
    [IO.File]::WriteAllText((Join-Path $linkArea 'plain\top.txt'), 'top')
    [IO.File]::SetAttributes((Join-Path $linkArea 'plain\top.txt'), [IO.FileAttributes]'Hidden, System')
    Copy-PlainTree (Join-Path $linkArea 'plain') (Join-Path $linkArea 'copy')
    Check ([IO.File]::ReadAllText((Join-Path $linkArea 'copy\inner\a.txt')) -eq 'a' -and [IO.File]::ReadAllText((Join-Path $linkArea 'copy\top.txt')) -eq 'top' -and
           -not ([IO.File]::GetAttributes((Join-Path $linkArea 'copy\top.txt')) -band [IO.FileAttributes]'Hidden, System')) 'a plain tree is copied whole, without the hidden and system marks'
    [IO.File]::WriteAllText((Join-Path $linkArea 'copy\top.txt'), 'older and longer')
    Copy-PlainTree (Join-Path $linkArea 'plain\top.txt') (Join-Path $linkArea 'copy\top.txt')
    Check ([IO.File]::ReadAllText((Join-Path $linkArea 'copy\top.txt')) -eq 'top') 'one file replaces the file that is there'
    if ($made) {
        Check ((Throws { Copy-PlainTree (Join-Path $linkArea 'holds') (Join-Path $linkArea 'copy2') }) -ne '' -and -not (Test-Path -LiteralPath (Join-Path $linkArea 'copy2\link'))) 'a tree with a junction in it is not copied through the junction'
        Check ((Throws { Copy-PlainTree (Join-Path $linkArea 'holds\link') (Join-Path $linkArea 'copy3') }) -ne '' -and -not (Test-Path -LiteralPath (Join-Path $linkArea 'copy3'))) 'a junction itself is not copied'
        # Where the copy lands (host-safety review 2026-12-07): a junction that is already there, further down
        # than the path's own checks reach, is not written through.
        Check ((Test-LinkAt (Join-Path $linkArea 'holds\link')) -and -not (Test-LinkAt (Join-Path $linkArea 'plain')) -and -not (Test-LinkAt (Join-Path $linkArea 'plain\top.txt')) -and
               -not (Test-LinkAt (Join-Path $linkArea 'no-such\x'))) 'a junction is a link at that place; a plain folder, a plain file and nothing are not'
        New-Item -ItemType Directory -Force -Path (Join-Path $linkArea 'src4\sub'), (Join-Path $linkArea 'copy4'), (Join-Path $linkArea 'elsewhere') | Out-Null
        [IO.File]::WriteAllText((Join-Path $linkArea 'src4\sub\f.txt'), 'from the VM')
        & cmd.exe /c "mklink /J `"$(Join-Path $linkArea 'copy4\sub')`" `"$(Join-Path $linkArea 'elsewhere')`"" | Out-Null
        if (Test-Path -LiteralPath (Join-Path $linkArea 'copy4\sub')) {
            Check ((Throws { Copy-PlainTree (Join-Path $linkArea 'src4') (Join-Path $linkArea 'copy4') }) -ne '' -and -not (Test-Path -LiteralPath (Join-Path $linkArea 'elsewhere\f.txt'))) 'a junction in the folder that receives the copy is not written through'
            [IO.Directory]::Delete((Join-Path $linkArea 'copy4\sub'))
        } else { 'skip a junction could not be made in the receiving folder' }
        # A file that is a symbolic link (making one needs a right this shell may not have).
        [IO.File]::WriteAllText((Join-Path $linkArea 'elsewhere\kept.txt'), 'kept')
        New-Item -ItemType Directory -Force -Path (Join-Path $linkArea 'copy5\sub') | Out-Null
        & cmd.exe /c "mklink `"$(Join-Path $linkArea 'copy5\sub\f.txt')`" `"$(Join-Path $linkArea 'elsewhere\kept.txt')`" 2>nul" | Out-Null
        if (Test-Path -LiteralPath (Join-Path $linkArea 'copy5\sub\f.txt')) {
            Check ((Throws { Copy-PlainTree (Join-Path $linkArea 'src4') (Join-Path $linkArea 'copy5') }) -ne '' -and
                   (Throws { Copy-PlainTree (Join-Path $linkArea 'src4\sub\f.txt') (Join-Path $linkArea 'copy5\sub\f.txt') }) -ne '' -and
                   [IO.File]::ReadAllText((Join-Path $linkArea 'elsewhere\kept.txt')) -eq 'kept') 'a file that is a symbolic link is not written through, in a tree or alone'
            [IO.File]::Delete((Join-Path $linkArea 'copy5\sub\f.txt'))
        } else { 'skip a symbolic link to a file could not be made here' }
    }
    # A part that is there but cannot be looked up: the folder above it gives no list to this user.
    $closed = Join-Path $linkArea 'closed'
    New-Item -ItemType Directory -Force -Path (Join-Path $closed 'inner') | Out-Null
    $closedRule = New-Object Security.AccessControl.FileSystemAccessRule([Security.Principal.WindowsIdentity]::GetCurrent().User, 'ListDirectory', 'Deny')
    $closedAcl = [IO.Directory]::GetAccessControl($closed)
    $closedAcl.AddAccessRule($closedRule)
    $closedSet = $false
    try { [IO.Directory]::SetAccessControl($closed, $closedAcl); $closedSet = $true } catch { }
    try {
        $unlisted = $false
        try { $null = [IO.Directory]::GetFileSystemEntries($closed, 'inner') } catch { $unlisted = $true }
        if ($closedSet -and $unlisted) {
            Check ((Throws { Get-HostPathForCopy (Join-Path $closed 'inner\new.txt') $true }) -ne '' -and (Throws { Get-HostPathForCopy (Join-Path $closed 'inner') $false }) -ne '') 'a part of the path that is there but cannot be looked up stops the copy, as a source and as a destination'
        } else { 'skip a folder that gives no list could not be made here' }
    } finally {
        if ($closedSet) { $null = $closedAcl.RemoveAccessRule($closedRule); [IO.Directory]::SetAccessControl($closed, $closedAcl) }
    }
    # A protected folder is known by where it really is too, and so is a source (second review 2026-12-07).
    New-Item -ItemType Directory -Force -Path (Join-Path $linkArea 'realroot\root') | Out-Null
    & cmd.exe /c "mklink /J `"$(Join-Path $linkArea 'jroot')`" `"$(Join-Path $linkArea 'realroot')`"" | Out-Null
    if (Test-Path -LiteralPath (Join-Path $linkArea 'jroot')) {
        $areaReal = Get-RealPath $linkArea
        Check ((Get-RealPath (Join-Path $linkArea 'jroot\root\not-there\x.txt')) -eq (Join-Path $areaReal 'realroot\root\not-there\x.txt')) 'the real place of a path behind a junction, with the parts that are not there yet kept as written'
        $Root = Join-Path $linkArea 'jroot\root'; $logDir = $Root + '.launcher'
        Check ((Get-CopyRefusal (Get-HostPathForCopy (Join-Path $linkArea 'realroot\root\x.txt') $true) $true) -ne '' -and
               (Get-CopyRefusal (Get-HostPathForCopy (Join-Path $linkArea 'realroot\other\x.txt') $true) $true) -eq '') 'a work folder configured through a junction is protected at its real place too'
        $Root = Join-Path $linkArea 'realroot\root'; $logDir = $Root + '.launcher'
        Check ((Get-CopyRefusal (Get-HostPathForCopy (Join-Path $linkArea 'jroot\root\x.txt') $false) $false) -ne '') 'a source that reaches the work folder through a junction is refused'
        $Root = 'C:\mb\root'; $logDir = 'C:\mb\root.launcher'
        # Below the launcher's folder: a VM's folder that is a junction is neither written through nor deleted through.
        $logDir = Join-Path $linkArea 'lroot.launcher'
        $vmLinked = [guid]::NewGuid().ToString(); $vmPlain = [guid]::NewGuid().ToString()
        New-Item -ItemType Directory -Force -Path (Join-Path $logDir "files\$vmPlain\cp-in\item"), (Join-Path $linkArea 'outside\cp-in\item') | Out-Null
        [IO.File]::WriteAllText((Join-Path $logDir "files\$vmPlain\cp-in\item\f.txt"), 'left by a copy')
        [IO.File]::WriteAllText((Join-Path $linkArea 'outside\cp-in\item\f.txt'), 'somebody else')
        & cmd.exe /c "mklink /J `"$(Join-Path $logDir "files\$vmLinked")`" `"$(Join-Path $linkArea 'outside')`"" | Out-Null
        if (Test-Path -LiteralPath (Join-Path $logDir "files\$vmLinked")) {
            Check ((Test-LauncherPathLinked (Join-Path $logDir "files\$vmLinked\cp-in")) -and (Test-LauncherPathLinked (Join-Path $logDir "files\$vmLinked\cp.lock")) -and
                   -not (Test-LauncherPathLinked (Join-Path $logDir "files\$vmPlain\cp-in")) -and -not (Test-LauncherPathLinked (Join-Path $logDir "files\$vmPlain\not-there\x"))) 'a place below the launcher folder that is reached through a junction is told from a plain one'
            Remove-TransferItem (Join-Path $logDir "files\$vmLinked\cp-in\item")
            Remove-TransferItem (Join-Path $logDir "files\$vmPlain\cp-in\item")
            Check ((Test-Path -LiteralPath (Join-Path $linkArea 'outside\cp-in\item\f.txt')) -and -not (Test-Path -LiteralPath (Join-Path $logDir "files\$vmPlain\cp-in\item"))) 'what a copy left is removed, but nothing is deleted through a junction below the launcher folder'
            [IO.Directory]::Delete((Join-Path $logDir "files\$vmLinked"))
        } else { 'skip a junction could not be made below the launcher folder' }
        $logDir = 'C:\mb\root.launcher'
    } else { 'skip a junction could not be made for the real-place checks' }
} finally {
    $Root = 'C:\mb\root'; $logDir = 'C:\mb\root.launcher'
    if ($closedSet) { try { $null = $closedAcl.RemoveAccessRule($closedRule); [IO.Directory]::SetAccessControl($closed, $closedAcl) } catch { } }
    foreach ($link in 'holds\link', 'copy4\sub', 'jroot') { if (Test-Path -LiteralPath (Join-Path $linkArea $link)) { [IO.Directory]::Delete((Join-Path $linkArea $link)) } }
    foreach ($link in @(Get-ChildItem -LiteralPath (Join-Path $linkArea 'lroot.launcher\files') -Directory -Force -ErrorAction SilentlyContinue | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint })) { [IO.Directory]::Delete($link.FullName) }
    if (Test-Path -LiteralPath (Join-Path $linkArea 'copy5\sub\f.txt')) { [IO.File]::Delete((Join-Path $linkArea 'copy5\sub\f.txt')) }
    if (Test-Path -LiteralPath $linkArea) { [IO.Directory]::Delete($linkArea, $true) }
}
# The work folder (host-safety review 2026-12-07): never a drive itself, and the launcher's folder next to it is
# never a link. The core script is run as it is; both refusals come before it needs dbictl or a VM.
function Invoke-Core([string[]]$words) {
    $before = $env:WINTAINER_LANG
    $env:WINTAINER_LANG = 'en'
    try {
        $text = (& (Join-Path $PSHOME 'powershell.exe') -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $corePath @words 2>&1 | Out-String)
        return [pscustomobject]@{ Code = $LASTEXITCODE; Text = $text }
    } finally { $env:WINTAINER_LANG = $before }
}
$old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
$rootArea = Join-Path ([IO.Path]::GetTempPath()) ("wintainer-cli-root-{0}" -f $PID)
New-Item -ItemType Directory -Force -Path (Join-Path $rootArea 'elsewhere'), (Join-Path $rootArea 'cwd') | Out-Null
# Run from a folder of this test: a root rule that stopped working would make "C:.launcher" in the current folder.
Push-Location -LiteralPath (Join-Path $rootArea 'cwd')
try {
    $r1 = Invoke-Core @('status', '-Root', ($env:SystemDrive + '\'))
    $r2 = Invoke-Core @('status', '-Root', ($env:SystemDrive + '\no-such-folder\..'))
    Check ($r1.Code -ne 0 -and $r1.Text -match 'below a drive' -and $r2.Code -ne 0 -and $r2.Text -match 'below a drive' -and -not @(Get-ChildItem -LiteralPath (Join-Path $rootArea 'cwd') -Force).Count) 'a drive itself is refused as the work folder, also when it is spelled with ".."'
    try {
        & cmd.exe /c "mklink /J `"$(Join-Path $rootArea 'root.launcher')`" `"$(Join-Path $rootArea 'elsewhere')`"" | Out-Null
        $elevated = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
        $built = Test-Path -LiteralPath (Join-Path (Split-Path (Split-Path $corePath -Parent) -Parent) 'tmp\build\windows-x64-debug\dbictl.exe')
        if ((Test-Path -LiteralPath (Join-Path $rootArea 'root.launcher')) -and $elevated -and $built) {
            $r3 = Invoke-Core @('status', '-Root', (Join-Path $rootArea 'root'))
            Check ($r3.Code -ne 0 -and $r3.Text -match 'is a link' -and -not @(Get-ChildItem -LiteralPath (Join-Path $rootArea 'elsewhere') -Force).Count) "a launcher folder that is a junction is refused, and nothing is written through it (exit $($r3.Code))"
        } else { 'skip the launcher-folder link check needs an administrator shell, a built dbictl and a junction' }
    } finally {
        if (Test-Path -LiteralPath (Join-Path $rootArea 'root.launcher')) { [IO.Directory]::Delete((Join-Path $rootArea 'root.launcher')) }
    }
} finally {
    Pop-Location
    $ErrorActionPreference = $old
    if (Test-Path -LiteralPath $rootArea) { [IO.Directory]::Delete($rootArea, $true) }
}

# ---- volumes, memory, command lines ----
$v = Split-Volume 'C:\data'; Check ($v.Path -eq 'C:\data' -and -not $v.Writable) 'a bare path is read-only'
$v = Split-Volume 'C:\data:rw'; Check ($v.Path -eq 'C:\data' -and $v.Writable) ':rw is writable, the drive colon stays'
$v = Split-Volume 'C:\a b\x.pdf:ro'; Check ($v.Path -eq 'C:\a b\x.pdf' -and -not $v.Writable) ':ro on a file with spaces'
Check ((Throws { Split-Volume 'C:\data:D:\in-vm' }) -ne '') 'a VM-side location is refused (it lands on the VM desktop)'
Check ((ConvertTo-MemoryMb '4g') -eq 4096 -and (ConvertTo-MemoryMb '6144m') -eq 6144 -and (ConvertTo-MemoryMb '8192') -eq 8192 -and (ConvertTo-MemoryMb '2GB') -eq 2048) 'memory 4g / 6144m / 8192 / 2GB'
Check ((Throws { ConvertTo-MemoryMb '512m' }) -ne '' -and (Throws { ConvertTo-MemoryMb 'lots' }) -ne '') 'memory below 1g or unreadable is refused'
Check ((Join-CommandLine @('cmd.exe', '/c', 'echo', 'a b')) -eq 'cmd.exe /c echo "a b"') 'an argument with a space is quoted'
Check ((Join-CommandLine @('x.exe', 'say "hi"')) -eq 'x.exe "say \"hi\""') 'quotes inside an argument are escaped'

# ---- docker-style arguments ----
$c = ConvertFrom-CliArgs @('run', '--name', '보고서', '-v', 'C:\in', '-v', 'C:\out:rw', '-v', 'C:\doc.pdf:ro', '--network', 'proxy', '--allow', 'example.com,*.github.com', '-m', '6g', '-d', '--trial')
Check ($c.Command -eq 'start' -and $c.Named.Name -eq '보고서' -and $c.Trial) 'run -> start with the name and --trial'
Check (@($c.Named.Share).Count -eq 2 -and $c.Named.Share[0] -eq 'C:\in' -and $c.Named.Share[1] -eq 'C:\doc.pdf' -and @($c.Named.ShareWritable) -join '|' -eq 'C:\out') '-v sorted into read-only and writable'
Check ($c.Named.Network -eq 'proxy' -and (@($c.Named.Allow) -join ',') -eq 'example.com,*.github.com' -and $c.Named.MemoryMb -eq 6144 -and $c.Named.NoViewer) 'network, allow list, memory, detach'
$c = ConvertFrom-CliArgs @('run', '--name=a', '--memory=4g', '--allow=x.org', '--allow', 'y.org')
Check ($c.Named.Name -eq 'a' -and $c.Named.MemoryMb -eq 4096 -and (@($c.Named.Allow) -join ',') -eq 'x.org,y.org') '--flag=value and repeated --allow'
Check ((Throws { ConvertFrom-CliArgs @('run', 'ubuntu') }) -match '이미지') 'run takes no image name'
Check ((Throws { ConvertFrom-CliArgs @('run', '--network', 'host') }) -match 'none 또는 proxy') 'only none or proxy networks'
Check ((Throws { ConvertFrom-CliArgs @('run', '--privileged') }) -match '모르는 옵션') 'an unknown option is refused'
Check ((Throws { ConvertFrom-CliArgs @('run', '--name') }) -match '값이 있어야') 'an option without its value is refused'
$c = ConvertFrom-CliArgs @('ps', '-a', '-q'); Check ($c.Command -eq 'ps' -and $c.Named.All -and $c.Named.Quiet) 'ps -a -q'
$c = ConvertFrom-CliArgs @('ls'); Check ($c.Command -eq 'ps') 'ls is ps'
$c = ConvertFrom-CliArgs @('stop', 'a', 'b'); Check ($c.Command -eq 'stop' -and ($c.Targets -join ',') -eq 'a,b') 'stop several VMs'
$c = ConvertFrom-CliArgs @('rm', 'a'); Check ($c.Command -eq 'stop' -and $c.Targets[0] -eq 'a') 'rm is stop'
# Kept VMs (D-20261209-03): run --keep --name makes one, start <name> runs it again, rm <name> deletes it.
$c = ConvertFrom-CliArgs @('run', '--keep', '--name', 'dev', '-d')
Check ($c.Command -eq 'start' -and $c.Named.Keep -eq $true -and $c.Named.Name -eq 'dev' -and -not $c.Named.ContainsKey('Resume')) 'run --keep --name: a new kept VM'
Check ((Throws { ConvertFrom-CliArgs @('run', '--keep') }) -match '--name' -and (Throws { ConvertFrom-CliArgs @('stop', '--keep', 'a') }) -match 'run') '--keep needs --name and belongs to run'
$c = ConvertFrom-CliArgs @('start', 'dev', '-m', '8g')
Check ($c.Command -eq 'start' -and $c.Named.Resume -eq 'dev' -and $c.Named.MemoryMb -eq 8192 -and -not $c.Targets.Count -and -not $c.Named.ContainsKey('Keep')) "start <name>: the kept VM of that name, with this start's options"
$c = ConvertFrom-CliArgs @('start'); Check ($c.Command -eq 'start' -and -not $c.Named.ContainsKey('Resume')) 'start alone is run, as before'
Check ((Throws { ConvertFrom-CliArgs @('start', 'dev', '--name', 'x') }) -match '--name' -and (Throws { ConvertFrom-CliArgs @('start', 'a', 'b') }) -ne '' -and (Throws { ConvertFrom-CliArgs @('run', 'dev') }) -ne '') 'start takes one name and no --name; run takes none'
$c = ConvertFrom-CliArgs @('rm', 'dev'); $s = ConvertFrom-CliArgs @('stop', 'dev')
Check ($c.Command -eq 'stop' -and $c.Remove -eq $true -and $s.Remove -eq $false -and (ConvertFrom-CliArgs @('kill', 'dev')).Remove -eq $false) 'rm is marked: only rm deletes a kept VM, stop and kill never do'
. ([scriptblock]::Create((Get-FunctionText $front 'Test-KeptVmName')))
. ([scriptblock]::Create((Get-FunctionText $corePath 'Get-KeptName', 'Get-KeptStateText', 'Get-KeptPins', 'Test-KeptPinned')))
$keptArea = [IO.Path]::GetFullPath((Join-Path $(if ($env:DBI_TEST_OUTPUT) { $env:DBI_TEST_OUTPUT } else { Join-Path $PSScriptRoot '..\..\tmp\test-output' }) ('cli-kept-' + [guid]::NewGuid().ToString('N').Substring(0, 8))))
New-Item -ItemType Directory -Force -Path (Join-Path $keptArea 'kept\vm-folder.json') | Out-Null
[IO.File]::WriteAllText((Join-Path $keptArea 'kept\vm-dev.json'), (@{ kind = 'dbi.kept-vm'; name = 'dev'; state = 'stopped'; image_key = ('a' * 64) } | ConvertTo-Json))
Check ((Test-KeptVmName 'dev' $keptArea) -and (Test-KeptVmName ' Dev ' $keptArea) -and -not (Test-KeptVmName 'web' $keptArea) -and -not (Test-KeptVmName 'folder' $keptArea) -and
       -not (Test-KeptVmName '..\kept\vm-dev' $keptArea) -and -not (Test-KeptVmName 'a b' $keptArea) -and -not (Test-KeptVmName '' $keptArea) -and
       -not (Test-KeptVmName 'dev' (Join-Path $keptArea 'none'))) "rm deletes a kept VM only for a word that is exactly a kept VM's name with a record file"
Check ((Get-KeptName ' Dev ') -ceq 'dev' -and (Get-KeptName ('a' * 32)) -and $null -eq (Get-KeptName ('a' * 33)) -and $null -eq (Get-KeptName '-dev') -and $null -eq (Get-KeptName 'a b') -and
       $null -eq (Get-KeptName '..') -and $null -eq (Get-KeptName '')) "a kept VM's name: 1 to 32 of a-z, 0-9, - and _, lower case"
Check ((Get-KeptStateText ([pscustomobject]@{ state = 'stopped' })) -match '보관' -and (Get-KeptStateText ([pscustomobject]@{ state = 'lost' })) -match 'rm' -and
       (Get-KeptStateText ([pscustomobject]@{ name = 'x'; error = 'invalid_record' })) -match 'invalid_record') 'the kept VM states in words'
$savedRoot = $Root; $Root = $keptArea
$pins = Get-KeptPins
Check ($pins.Rows.Count -eq 1 -and $pins.Names[0] -eq 'dev' -and $pins.Keys[0] -eq ('a' * 64) -and -not $pins.Unknown -and (Test-KeptPinned $pins ('a' * 64)) -and -not (Test-KeptPinned $pins ('b' * 64))) 'a kept VM holds the image its record names, and no other'
[IO.File]::WriteAllText((Join-Path $keptArea 'kept\vm-bad.json'), '{ not json')
$pins = Get-KeptPins
Check ($pins.Rows.Count -eq 2 -and $pins.Unknown -and (Test-KeptPinned $pins ('b' * 64)) -and @($pins.Rows | Where-Object { $_.Name -eq 'bad' -and -not $_.Readable }).Count -eq 1) 'a kept record that cannot be read holds every image'
$Root = Join-Path $keptArea 'none'
Check (-not (Get-KeptPins).Rows.Count -and -not (Test-KeptPinned (Get-KeptPins) ('a' * 64)) -and -not (Test-KeptPinned $null ('a' * 64))) 'no kept VM: nothing is held'
$Root = $savedRoot
Remove-Item -LiteralPath $keptArea -Recurse -Force
# The kept VM list: from the broker as it is; from the record files (no broker) a VM that "runs" was cut off.
. ([scriptblock]::Create((Get-FunctionText $corePath 'Get-KeptVms', 'Find-KeptVm')))
$script:keptAnswer = $null
function Invoke-Dbictl([string[]]$arguments) { $script:keptCall = $arguments -join ' '; return [pscustomobject]@{ Code = 0; Text = ''; Json = $script:keptAnswer } }
$rowsOf = { param($broker) $rows = '[{"name":"dev","state":"running"},{"name":"new","state":"creating"},{"name":"old","state":"stopped"},{"name":"bad","error":"invalid_record"}]' | ConvertFrom-Json
    $result = [pscustomobject]@{ kept = $rows }; if ($null -ne $broker) { $result | Add-Member -NotePropertyName broker -NotePropertyValue $broker }
    [pscustomobject]@{ ok = $true; result = $result } }
$script:keptAnswer = & $rowsOf $null
$k = @(Get-KeptVms)
Check ($script:keptCall -eq "workspace kept --root $Root" -and $k.Count -eq 4 -and (Find-KeptVm 'dev').state -eq 'running' -and (Find-KeptVm ' DEV ').name -eq 'dev' -and
       (Find-KeptVm 'bad').error -eq 'invalid_record' -and $null -eq (Find-KeptVm 'web') -and -not $script:keptUnknown) 'the kept VMs as the broker lists them, found by name'
$script:keptAnswer = & $rowsOf $false
Check ((Find-KeptVm 'dev').state -eq 'needs_reconcile' -and (Find-KeptVm 'new').state -eq 'needs_reconcile' -and (Find-KeptVm 'old').state -eq 'stopped') 'without a broker a kept VM that "runs" was cut off: listed so, and the next start settles it'
$script:keptAnswer = [pscustomobject]@{ ok = $false }
Check (-not @(Get-KeptVms).Count -and $script:keptUnknown -and $null -eq (Find-KeptVm 'dev') -and $script:keptUnknown) 'a list that cannot be read is said to be unknown, not empty'
Remove-Item function:Invoke-Dbictl
# The self-test's own VM (a start on a PC or package that is not checked yet qualifies first) is never the kept VM
# that start asked for and does not carry its name; what the start asked for is back afterwards (lab 2026-12-10).
. ([scriptblock]::Create((Get-FunctionText $corePath 'Start-SelfTestWorkspace')))
function Start-Workspace([switch]$KeepStaleDisks) { $script:selfTestSaw = "keep=$($script:keepAs) resume=$($script:resumeKept) name=$Name stale=$([bool]$KeepStaleDisks)"; return [pscustomobject]@{ Id = 'w1' } }
$Name = 'dev'; $script:keepAs = 'dev'; $script:resumeKept = $null
$w = Start-SelfTestWorkspace
Check ($w.Id -eq 'w1' -and $script:selfTestSaw -eq 'keep= resume= name= stale=True' -and $script:keepAs -eq 'dev' -and $null -eq $script:resumeKept -and $Name -eq 'dev') 'the self-test before a new kept VM starts a plain VM of its own, and the kept VM is asked for afterwards'
$script:keepAs = $null; $script:resumeKept = 'dev'
$null = Start-SelfTestWorkspace
Check ($script:selfTestSaw -eq 'keep= resume= name= stale=True' -and $script:resumeKept -eq 'dev' -and $null -eq $script:keepAs) 'the self-test before a kept VM starts again does not run on that kept VM''s disk'
$script:resumeKept = $null; $Name = 'web'
$null = Start-SelfTestWorkspace
Check ($script:selfTestSaw -eq 'keep= resume= name=web stale=True') 'a plain start''s name goes to the self-test''s VM as before'
function Start-Workspace([switch]$KeepStaleDisks) { throw 'start failed' }
$script:keepAs = 'dev'; $Name = 'dev'
Check ((Throws { Start-SelfTestWorkspace }) -match 'start failed' -and $script:keepAs -eq 'dev') 'a self-test that fails leaves what the start asked for'
$script:keepAs = $null; $Name = $null
Remove-Item function:Start-Workspace
$c = ConvertFrom-CliArgs @('stop'); Check ($c.Command -eq 'stop' -and -not $c.Targets.Count) 'stop alone: the last VM'
$c = ConvertFrom-CliArgs @('exec', 'web', 'ping', '-n', '1', 'host one')
Check ($c.Command -eq 'exec' -and $c.Targets[0] -eq 'web' -and $c.Named.Exe -eq 'ping -n 1 "host one"' -and -not $c.Named.Tail -and -not $c.Named.ExecMode) 'exec: after the VM everything is the program (its -n is not ours)'
Check ((Throws { ConvertFrom-CliArgs @('exec', 'web') }) -ne '') 'exec needs a program'
# exec's own options come before the VM (docker exec); after it they belong to the program.
$c = ConvertFrom-CliArgs @('exec', '-d', 'web', 'notepad.exe', '-d')
Check ($c.Command -eq 'exec' -and $c.Named.ExecMode -eq 'detach' -and -not $c.Named.ContainsKey('NoViewer') -and $c.Named.Exe -eq 'notepad.exe -d') 'exec -d: only started (the -d after the VM is the program''s)'
$c = ConvertFrom-CliArgs @('exec', '--wait', '-w', 'C:\work dir', '--timeout', '30', '--encoding', 'utf8', '--json', 'web', 'python', 'a.py')
Check ($c.Named.ExecMode -eq 'wait' -and $c.Named.WorkDir -eq 'C:\work dir' -and $c.Named.TimeoutSeconds -eq 30 -and $c.Named.OutputEncoding -eq 'utf8' -and $c.Named.Json -and $c.Named.Exe -eq 'python a.py') 'exec --wait -w --timeout --encoding --json'
Check ((Throws { ConvertFrom-CliArgs @('exec', '--timeout', '0', 'web', 'a') }) -match 'timeout') 'a timeout of 0 is refused'
# cp: one side names the VM.
$c = ConvertFrom-CliArgs @('cp', 'C:\data\in.csv', 'web:C:\Users\Public\in.csv')
Check ($c.Command -eq 'cp' -and $c.Named.Direction -eq 'to_vm' -and $c.Named.HostPath -eq 'C:\data\in.csv' -and $c.Named.GuestPath -eq 'C:\Users\Public\in.csv' -and $c.Targets[0] -eq 'web') 'cp into the VM'
$c = ConvertFrom-CliArgs @('cp', '보고서 정리:C:\out\결과.txt', '.\결과.txt')
Check ($c.Named.Direction -eq 'from_vm' -and $c.Named.HostPath -eq '.\결과.txt' -and $c.Named.GuestPath -eq 'C:\out\결과.txt' -and $c.Targets[0] -eq '보고서 정리') 'cp out of the VM (a name with a space)'
Check ((Throws { ConvertFrom-CliArgs @('cp', 'C:\a', 'D:\b') }) -ne '' -and (Throws { ConvertFrom-CliArgs @('cp', 'a:C:\x', 'b:C:\y') }) -ne '' -and (Throws { ConvertFrom-CliArgs @('cp', 'web:C:\x') }) -ne '') 'cp needs exactly one VM side and two paths'
# The input commands: the numbers are the last words, the VM before them is optional.
$c = ConvertFrom-CliArgs @('click', 'web', '100', '200', '--right')
Check ($c.Command -eq 'click' -and $c.Targets[0] -eq 'web' -and ($c.Named.Point -join ',') -eq '100,200' -and $c.Named.RightButton) 'click <VM> X Y --right'
$c = ConvertFrom-CliArgs @('click', '10', '20', '--double', '--window', '131234')
Check (-not $c.Targets.Count -and ($c.Named.Point -join ',') -eq '10,20' -and $c.Named.DoubleClick -and $c.Named.Window -eq '131234') 'click X Y alone: the last VM'
Check ((Throws { ConvertFrom-CliArgs @('click', 'web', 'ten', '20') }) -match 'click') 'a coordinate that is no number is refused'
$c = ConvertFrom-CliArgs @('scroll', 'web', '300', '400', '-3', '--horizontal')
Check ($c.Command -eq 'scroll' -and ($c.Named.Point -join ',') -eq '300,400' -and $c.Named.Delta -eq -3 -and $c.Named.Horizontal -and $c.Targets[0] -eq 'web') 'scroll takes a negative number as a value'
$c = ConvertFrom-CliArgs @('drag', '1', '2', '30', '40')
Check ($c.Command -eq 'drag' -and ($c.Named.Point -join ',') -eq '1,2,30,40' -and -not $c.Targets.Count) 'drag X1 Y1 X2 Y2'
$c = ConvertFrom-CliArgs @('type', 'web', 'hello', '--world', '-n')
Check ($c.Command -eq 'type' -and $c.Targets[0] -eq 'web' -and $c.Named.Text -eq 'hello --world -n' -and -not $c.Named.Tail) 'type: after the VM everything is the text'
$c = ConvertFrom-CliArgs @('key', 'web', 'ctrl+s'); Check ($c.Command -eq 'key' -and $c.Named.Keys -eq 'ctrl+s' -and $c.Targets[0] -eq 'web') 'key <VM> chord'
$c = ConvertFrom-CliArgs @('key', 'enter'); Check ($c.Named.Keys -eq 'enter' -and -not $c.Targets.Count) 'key alone: the last VM'
$c = ConvertFrom-CliArgs @('windows', 'web', '--json'); Check ($c.Command -eq 'windows' -and $c.Targets[0] -eq 'web' -and $c.Named.Json) 'windows --json'
$c = ConvertFrom-CliArgs @('clipboard', 'web', 'set', 'two', 'words', '--x')
Check ($c.Command -eq 'clipboard' -and $c.Named.ClipboardAction -eq 'set' -and $c.Named.Text -eq 'two words --x' -and $c.Targets[0] -eq 'web') 'clipboard set: the rest is the text'
$c = ConvertFrom-CliArgs @('clipboard', 'get'); Check ($c.Named.ClipboardAction -eq 'get' -and -not $c.Targets.Count) 'clipboard get alone: the last VM'
Check ((Throws { ConvertFrom-CliArgs @('clipboard', 'web', 'set') }) -ne '' -and (Throws { ConvertFrom-CliArgs @('clipboard', 'web') }) -ne '') 'clipboard needs get, or set with a text'
$c = ConvertFrom-CliArgs @('ps', '--json'); Check ($c.Command -eq 'ps' -and $c.Named.Json) 'ps --json'
$c = ConvertFrom-CliArgs @('screenshot', 'web', '--window', '131234:3628', '--json'); Check ($c.Command -eq 'screenshot' -and $c.Named.Window -eq '131234:3628' -and $c.Named.Json) 'screenshot --window'
$c = ConvertFrom-CliArgs @('view', 'web'); Check ($c.Command -eq 'viewer' -and $c.Targets[0] -eq 'web') 'view -> viewer'
$c = ConvertFrom-CliArgs @('attach'); Check ($c.Command -eq 'viewer' -and -not $c.Targets.Count) 'attach alone: the last VM'
$c = ConvertFrom-CliArgs @('shot', 'web', '-o', 'C:\x.png'); Check ($c.Command -eq 'screenshot' -and $c.Named.Out -eq 'C:\x.png') 'shot -> screenshot -o'
$c = ConvertFrom-CliArgs @('logs', 'web', '-n', '20'); Check ($c.Command -eq 'logs' -and $c.Named.Tail -eq 20) 'logs -n'
$c = ConvertFrom-CliArgs @('mount', 'web', 'C:\a', 'C:\b:rw'); Check ($c.Command -eq 'mount' -and $c.Targets[0] -eq 'web' -and $c.Named.Share[0] -eq 'C:\a' -and $c.Named.ShareWritable[0] -eq 'C:\b') 'mount <VM> paths'
$c = ConvertFrom-CliArgs @('mount', 'C:\a'); Check ($c.Command -eq 'mount' -and -not $c.Targets.Count -and $c.Named.Share[0] -eq 'C:\a') 'mount <path> alone: the last VM'
$c = ConvertFrom-CliArgs @('run', '--app', 'Notepad', '--app=notepad', '-d'); Check ($c.Command -eq 'start' -and @($c.Named.App).Count -eq 1 -and $c.Named.App[0] -eq 'notepad' -and $c.Named.NoViewer) 'run --app notepad (case-insensitive, given twice = once)'
Check ((Throws { ConvertFrom-CliArgs @('run', '--app', 'paint') }) -match 'notepad') 'only notepad for --app'
$c = ConvertFrom-CliArgs @('mount', 'web', '--app', 'notepad'); Check ($c.Command -eq 'mount' -and $c.Targets[0] -eq 'web' -and $c.Named.App[0] -eq 'notepad' -and -not $c.Named.Share) 'mount <VM> --app notepad without paths'
Check ((Throws { ConvertFrom-CliArgs @('mount', 'web') }) -match 'mount') 'mount with neither a path nor --app is refused'
$c = ConvertFrom-CliArgs @('desktop', 'web', '--take'); Check ($c.Command -eq 'desktop' -and $c.Targets[0] -eq 'web' -and $c.Named.TakeOver) 'desktop <VM> --take hands the desktop over'
$c = ConvertFrom-CliArgs @('desktop', 'web'); Check ($c.Command -eq 'desktop' -and -not $c.Named.TakeOver) 'desktop without --take does not take it over'
Check ((Throws { ConvertFrom-CliArgs @('ps', '--take') }) -match 'desktop') '--take belongs to desktop only'
$c = ConvertFrom-CliArgs @('gui'); Check ($c.Command -eq 'hub') 'gui opens the hub'
$c = ConvertFrom-CliArgs @('run', '--program', 'cmd.exe /k dir', '--name', 'x'); Check ($c.Command -eq 'start' -and $c.Named.Program -eq 'cmd.exe /k dir' -and $c.Named.Name -eq 'x') 'run --program'
$c = ConvertFrom-CliArgs @('run', '--program=Z:\Code.exe'); Check ($c.Named.Program -eq 'Z:\Code.exe') 'run --program=value'
$c = ConvertFrom-CliArgs @('gui', '-Trial'); Check ($c.Command -eq 'hub' -and $c.Trial) 'gui -Trial'
$c = ConvertFrom-CliArgs @('images'); Check ($c.Command -eq 'cleanup') 'images shows layers (cleanup preview)'
$c = ConvertFrom-CliArgs @('config', 'trial', 'on'); Check ($c.Command -eq 'config' -and $c.Targets[1] -eq 'on') 'config trial on'
Check ((Throws { ConvertFrom-CliArgs @('config', 'colour', 'red') }) -ne '') 'config takes trial on|off only'
foreach ($choice in 'ko', 'en', 'auto') {
    $c = ConvertFrom-CliArgs @('config', 'language', $choice)
    Check ($c.Command -eq 'config' -and $c.Targets[0] -eq 'language' -and $c.Targets[1] -eq $choice) "config language $choice"
}
$c = ConvertFrom-CliArgs @('config', 'Language', 'EN'); Check ($c.Targets[0] -eq 'language' -and $c.Targets[1] -eq 'en') 'config language: any case, kept in lower case'
$m = Throws { ConvertFrom-CliArgs @('config', 'language', 'fr') }
Check ($m -match 'config trial on\|off' -and $m -match 'config language ko\|en\|auto') "config with a wrong value names both forms: $m"
Check ((Throws { ConvertFrom-CliArgs @('config', 'language') }) -ne '') 'config language needs a value'
# 2026-11-13: prepare and the layer policy.
$c = ConvertFrom-CliArgs @('prepare'); Check ($c.Command -eq 'prepare' -and -not $c.Targets.Count) 'prepare'
$c = ConvertFrom-CliArgs @('prepare', '--no-desktop', '--trial'); Check ($c.Command -eq 'prepare' -and $c.Named.NoDesktop -and $c.Trial) 'prepare --no-desktop --trial'
Check ((Throws { ConvertFrom-CliArgs @('prepare', 'vm1') }) -ne '') 'prepare takes no VM'
# 2026-11-17: the kernel debugger has to be attached before the VM boots, so run --kd opens its window; this keeps it shut.
$c = ConvertFrom-CliArgs @('run', '--kd', '--no-kd-window', '--trial'); Check ($c.Named.KernelDebug -and $c.Named.NoKdWindow -and $c.Trial) 'run --kd --no-kd-window'
$c = ConvertFrom-CliArgs @('run', '--kd'); Check ($c.Named.KernelDebug -and -not $c.Named.NoKdWindow) 'run --kd alone leaves the window to the launcher'
# 2026-12-08: run --wait-desktop ends only when the logged-on desktop is ready.
$c = ConvertFrom-CliArgs @('run', '--json', '-d', '--wait-desktop'); Check ($c.Command -eq 'start' -and $c.Named.WaitDesktop -and $c.Named.NoViewer -and $c.Named.Json) 'run --wait-desktop'
$c = ConvertFrom-CliArgs @('run', '-d'); Check (-not $c.Named.ContainsKey('WaitDesktop')) 'run without --wait-desktop does not ask for the wait'
Check ((Throws { ConvertFrom-CliArgs @('ps', '--wait-desktop') }) -match 'wait-desktop' -and (Throws { ConvertFrom-CliArgs @('exec', '--wait-desktop', 'vm1', 'cmd.exe') }) -match 'wait-desktop') '--wait-desktop is for run only'
# What a start's --json answer names as the desktop's state, from what the desktop logon ended with.
. ([scriptblock]::Create((Get-FunctionText $corePath 'Test-DesktopMissing', 'Get-DesktopState')))
Check ((Get-DesktopState ([pscustomobject]@{ pending = $true; report_file = 'x' })) -eq 'preparing' -and (Get-DesktopState ([pscustomobject]@{ skipped = 'held_by_other_workspace' })) -eq 'skipped' -and
       (Get-DesktopState ([pscustomobject]@{ console_attached = $true })) -eq 'ready' -and (Get-DesktopState ([pscustomobject]@{ already_logged_on = $true; console_attached = $true })) -eq 'ready' -and
       (Get-DesktopState ([pscustomobject]@{ console_attached = $true; hidden_logon_incomplete = $true })) -eq 'failed' -and (Get-DesktopState ([pscustomobject]@{ console_attached = $false })) -eq 'failed' -and
       (Get-DesktopState $null) -eq 'failed') 'the desktop state of a start: preparing while the logon goes on, skipped, ready, failed (also when no result came)'
foreach ($choice in 'on', 'off') {
    $c = ConvertFrom-CliArgs @('config', 'autoclean', $choice)
    Check ($c.Command -eq 'config' -and $c.Targets[0] -eq 'autoclean' -and $c.Targets[1] -eq $choice) "config autoclean $choice"
}
$m = Throws { ConvertFrom-CliArgs @('config', 'autoclean', 'maybe') }
Check ($m -match 'config autoclean on\|off') "config autoclean with a wrong value names its form: $m"
Check ((Throws { ConvertFrom-CliArgs @('build') }) -match '모르는 명령') 'an unknown command is refused'
$c = ConvertFrom-CliArgs @(); Check ($c.Help) 'no arguments: help'

# ---- language (ko|en) and theme: WINTAINER_LANG beats settings.json beats the Windows display language ----
$langArea = Join-Path $(if ($env:DBI_TEST_OUTPUT) { $env:DBI_TEST_OUTPUT } else { Join-Path $PSScriptRoot '..\..\tmp\test-output' }) ('cli-lang-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $langArea | Out-Null
$savedLang = $env:WINTAINER_LANG; $savedTheme = $env:WINTAINER_THEME
try {
    $settings = Join-Path $langArea 'settings.json'
    $env:WINTAINER_LANG = ''; $env:WINTAINER_THEME = ''
    Check ((Get-WintainerLanguage $settings 'ko') -eq 'ko' -and (Get-WintainerLanguage $settings 'en') -eq 'en' -and (Get-WintainerLanguage $settings 'de') -eq 'en') 'no setting: the Windows display language (Korean: ko, anything else: en)'
    [IO.File]::WriteAllText($settings, '{"language":"en","theme":"dark"}', (New-Object Text.UTF8Encoding($false)))
    Check ((Get-WintainerLanguage $settings 'ko') -eq 'en') 'settings.json beats the display language'
    $env:WINTAINER_LANG = 'KO'
    Check ((Get-WintainerLanguage $settings 'en') -eq 'ko') 'WINTAINER_LANG (any case) beats settings.json'
    $env:WINTAINER_LANG = ' en '
    Check ((Get-WintainerLanguage $settings 'ko') -eq 'en') 'WINTAINER_LANG is trimmed'
    $env:WINTAINER_LANG = 'fr'
    Check ((Get-WintainerLanguage $settings 'ko') -eq 'en') 'a WINTAINER_LANG that is not ko/en is no choice: settings.json decides'
    $env:WINTAINER_LANG = ''
    [IO.File]::WriteAllText($settings, '{"language":" EN ","theme":" Dark "}', (New-Object Text.UTF8Encoding($false)))
    Check ((Get-WintainerLanguage $settings 'ko') -eq 'en' -and (Get-WintainerTheme $settings) -eq 'dark') 'settings values compare in any case, trimmed'
    [IO.File]::WriteAllText($settings, '{"language":"auto","theme":"auto"}', (New-Object Text.UTF8Encoding($false)))
    Check ((Get-WintainerLanguage $settings 'ko') -eq 'ko' -and $null -eq (Get-WintainerTheme $settings)) 'auto: the display language, and no theme'
    [IO.File]::WriteAllText($settings, '[1,2]', (New-Object Text.UTF8Encoding($false)))
    Check ((Get-WintainerLanguage $settings 'en') -eq 'en' -and (Get-WintainerLanguage $settings 'ko') -eq 'ko') 'a settings file that is not an object is no choice'
    $env:WINTAINER_THEME = 'LIGHT'
    Check ((Get-WintainerTheme $settings) -eq 'light') 'WINTAINER_THEME (any case) gives the theme'
    $env:WINTAINER_THEME = ''
    # Writing keeps every other field (the overview's theme among them) and writes lower case.
    [IO.File]::WriteAllText($settings, '{"theme":"dark","window":{"w":800,"h":600},"language":"ko"}', (New-Object Text.UTF8Encoding($false)))
    Set-LanguageSetting $settings 'EN'
    $after = Get-Content -LiteralPath $settings -Raw -Encoding UTF8 | ConvertFrom-Json
    $bytes = [IO.File]::ReadAllBytes($settings)
    Check ($after.language -ceq 'en' -and $after.theme -eq 'dark' -and $after.window.w -eq 800 -and $after.window.h -eq 600 -and $bytes[0] -ne 0xEF) 'config language keeps the other fields, writes lower case, UTF-8 without BOM'
    Remove-Item -LiteralPath $settings
    Set-LanguageSetting $settings 'auto'
    Check ((Get-Content -LiteralPath $settings -Raw | ConvertFrom-Json).language -eq 'auto') 'no settings file yet: it is created'
    [IO.File]::WriteAllText($settings, '["not","an","object"]', (New-Object Text.UTF8Encoding($false)))
    $m = Throws { Set-LanguageSetting $settings 'en' }
    Check ($m -ne '' -and (Get-Content -LiteralPath $settings -Raw) -eq '["not","an","object"]') "a settings file that is not a JSON object is refused and left as it is: $m"
    [IO.File]::WriteAllText($settings, '{broken', (New-Object Text.UTF8Encoding($false)))
    Check ((Throws { Set-LanguageSetting $settings 'en' }) -ne '' -and (Get-Content -LiteralPath $settings -Raw) -eq '{broken') 'an unreadable settings file is refused and left as it is'
    # The usage text and the messages in each language.
    $script:WintainerLang = 'en'
    $usage = Show-Usage | Out-String
    Check ($usage -match 'wintainer config language ko\|en\|auto' -and $usage -match 'wintainer run' -and $usage -notmatch '[가-힣ㄱ-ㆎ]') 'the English usage text is English (no Hangul) and shows config language'
    Check ((Throws { ConvertFrom-CliArgs @('run', '--privileged') }) -match 'Unknown option') 'English messages under en'
    $script:WintainerLang = 'ko'
    $usage = Show-Usage | Out-String
    Check ($usage -match 'config language ko\|en\|auto' -and $usage -match '[가-힣]') 'the Korean usage text shows config language too'
} finally {
    $env:WINTAINER_LANG = $savedLang; $env:WINTAINER_THEME = $savedTheme; $script:WintainerLang = 'ko'
    Remove-Item -LiteralPath $langArea -Recurse -Force -ErrorAction SilentlyContinue
}

# ---- the old PowerShell-style form goes to the core as it is ----
foreach ($old in @(@('start', '-Trial', '-Name', 'x'), @('status', '-Id', 'abc'), @('run', '-Exe', 'cmd.exe'), @('stop', '-Id', 'abc'), @('hub', '-Trial'),
                   @('viewer', '-Id', 'abc'), @('cleanup', '-All'), @('qualify', '-Trial'), @('demo'))) {
    $c = ConvertFrom-CliArgs $old
    Check ($c.Forward -and $c.Command -eq $old[0]) "old form forwarded: $($old -join ' ')"
}
$c = ConvertFrom-CliArgs @('run', '-Trial'); Check (-not $c.Forward -and $c.Command -eq 'start' -and $c.Trial) 'run -Trial is docker run (not the old program run)'
$c = ConvertFrom-CliArgs @('start', '--trial', '--name', 'x'); Check (-not $c.Forward -and $c.Command -eq 'start' -and $c.Trial -and $c.Named.Name -eq 'x') 'start with docker flags is run'
$c = ConvertFrom-CliArgs @('qualify', '--trial'); Check (-not $c.Forward -and $c.Command -eq 'qualify' -and $c.Trial) 'qualify --trial'
$c = ConvertFrom-CliArgs @('status'); Check (-not $c.Forward -and $c.Command -eq 'status' -and -not $c.Targets.Count) 'status alone: the last VM'
$c = ConvertFrom-CliArgs @('viewer', 'web'); Check ($c.Command -eq 'viewer' -and $c.Targets[0] -eq 'web') 'viewer <VM>'
$c = ConvertFrom-CliArgs @('cleanup'); Check (-not $c.Forward -and $c.Command -eq 'cleanup') 'cleanup alone: the preview'

# ---- the core: a VM by name or id prefix, ps rows ----
$rows = @(
    [pscustomobject]@{ id = '4fee5f1b-53c8-4258-b30f-672e46b562f6'; label = '보고서'; state = 'Running'; created_at = '2026-11-03T10:00:00.000Z'; memory_mb = 4096; network = 'none'; host_shares = @([pscustomobject]@{ state = 'Attached' }, [pscustomobject]@{ state = 'Detached' }) },
    [pscustomobject]@{ id = '46e893b5-0000-4000-8000-000000000001'; label = '보고서'; state = 'Stopped'; created_at = '2026-11-03T09:00:00.000Z'; memory_mb = 4096; network = 'proxy'; host_shares = @() },
    [pscustomobject]@{ id = '46e893b5-0000-4000-8000-000000000002'; label = ''; state = 'Running'; created_at = '2026-11-03T09:30:00.000Z'; memory_mb = 2048; network = 'none'; host_shares = @() }
)
Check ((Find-OneWorkspace '보고서' $rows).id -like '4fee5f1b*') 'a name names the running VM of that name (an old stopped one aside)'
Check ((Find-OneWorkspace '4fee' $rows).id -like '4fee5f1b*') 'an id prefix of 4 characters'
Check ((Find-OneWorkspace '46e893b5' $rows).id -like '*0002') 'a prefix two VMs share: the running one wins'
$twoRunning = @($rows) + @([pscustomobject]@{ id = '46e893b5-0000-4000-8000-000000000003'; label = ''; state = 'Running'; created_at = '2026-11-03T09:40:00.000Z' })
Check ((Throws { Find-OneWorkspace '46e893b5' $twoRunning }) -match '여럿') 'a prefix two running VMs share asks for more characters'
Check ((Find-OneWorkspace '46e893b5-0000-4000-8000-000000000003' $twoRunning).id -like '*0003') 'a longer prefix decides'
Check ((Throws { Find-OneWorkspace 'zz' $rows }) -match '없습니다') 'no match'
Check (@(Find-Workspace '4f' $rows).Count -eq 0) 'two characters are not an id prefix'
$now = [datetime]::Parse('2026-11-03T10:05:30Z').ToUniversalTime()
Check ((Format-Age '2026-11-03T10:05:10.000Z' $now) -eq '방금' -and (Format-Age '2026-11-03T10:00:00.000Z' $now) -eq '5분 전' -and (Format-Age '2026-11-03T07:00:00.000Z' $now) -eq '3시간 전' -and (Format-Age '2026-11-01T10:00:00.000Z' $now) -eq '2일 전') 'ages'
$row = ConvertTo-PsRow $rows[0] $now
Check ($row.'VM ID' -eq '4fee5f1b-53c' -and $row.'이름' -eq '보고서' -and $row.'상태' -eq 'Running' -and $row.'만든 때' -eq '5분 전' -and $row.'메모리' -eq '4096MB' -and $row.'붙인 것' -eq 1) 'a ps row (only attached shares count)'

# ---- forwarding into a stand-in core (real argument passing, in-process and through powershell -File) ----
$base = if ($env:DBI_TEST_OUTPUT) { $env:DBI_TEST_OUTPUT } else { Join-Path $PSScriptRoot '..\..\tmp\test-output' }
$area = Join-Path $base ('cli-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $area | Out-Null
try {
    Copy-Item -LiteralPath $front -Destination (Join-Path $area 'wintainer.ps1')
    # Its own root, so the consent record (<root>.launcher\cli.json) stays in this folder.
    $consent = Join-Path $area 'root.launcher\cli.json'
    [IO.File]::WriteAllText((Join-Path $area 'wintainer.json'), (@{ root = (Join-Path $area 'root') } | ConvertTo-Json), (New-Object Text.UTF8Encoding($false)))
    $report = Join-Path $area 'bound.json'
    $stub = @'
param([string]$Command = 'status', [string]$Id, [switch]$Trial, [string]$Name, [string[]]$Share, [string[]]$ShareWritable, [string]$Network = 'none',
      [string[]]$Allow, [int]$MemoryMb = 4096, [switch]$NoViewer, [switch]$NoDesktop, [string]$Exe, [switch]$All, [switch]$Quiet, [string]$Out, [int]$Tail = 50,
      [string]$Program, [string]$ExecMode, [string]$WorkDir, [int]$TimeoutSeconds, [string]$OutputEncoding, [switch]$Json, [string]$Direction, [string]$HostPath,
      [string]$GuestPath, [int[]]$Point, [switch]$RightButton, [switch]$DoubleClick, [int]$Delta, [switch]$Horizontal, [string]$Keys, [string]$Window,
      [string]$ClipboardAction, [string]$Text)
$line = [ordered]@{ Command = $Command; Id = $Id; Trial = [bool]$Trial; Name = $Name; Share = @($Share); ShareWritable = @($ShareWritable); Network = $Network
    Allow = @($Allow); MemoryMb = $MemoryMb; NoViewer = [bool]$NoViewer; Exe = $Exe; All = [bool]$All; Program = $Program
    ExecMode = $ExecMode; Json = [bool]$Json; Direction = $Direction; HostPath = $HostPath; GuestPath = $GuestPath; Point = @($Point); Keys = $Keys; Text = $Text
    Lang = $env:WINTAINER_LANG; Theme = $env:WINTAINER_THEME }
Add-Content -LiteralPath 'REPORT' -Value ($line | ConvertTo-Json -Compress -Depth 3) -Encoding UTF8
if ($Id -eq 'bad') { throw 'no such VM' }
if ($Command -eq 'exec' -and $Exe -match 'exit7') { 'line from the program'; exit 7 }
if ($Command -eq 'exec' -and $Exe -match 'crash') { exit -1073741819 }
if ($Command -eq 'mount') { exit 3 }
if ($Command -eq 'ps' -and $Quiet) { 'stub-id-1'; 'stub-id-2' }
if ($Command -eq 'inspect') { '{"label":"stub"}' }
'@ -replace 'REPORT', ($report -replace "'", "''")
    [IO.File]::WriteAllText((Join-Path $area 'wintainer-core.ps1'), $stub, (New-Object Text.UTF8Encoding($true)))
    $env:WINTAINER_TRIAL = ''
    $run = {
        param([string[]]$argv)
        Remove-Item -LiteralPath $report -ErrorAction SilentlyContinue
        $stdout = Join-Path $area 'stdout.txt'
        $p = Start-Process -FilePath 'powershell.exe' -ArgumentList (@('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', "`"$(Join-Path $area 'wintainer.ps1')`"") +
            @($argv | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } })) -PassThru -WindowStyle Hidden -Wait -RedirectStandardOutput $stdout
        $lines = @(if (Test-Path -LiteralPath $report) { Get-Content -LiteralPath $report -Encoding UTF8 | ForEach-Object { $_ | ConvertFrom-Json } })
        return [pscustomobject]@{ Code = $p.ExitCode; Calls = $lines; Out = [string](Get-Content -LiteralPath $stdout -Raw -ErrorAction SilentlyContinue) }
    }
    $r = & $run @('run', '--name', 'a b', '-v', 'C:\in', '-v', 'C:\out:rw', '-d', '--trial')
    Check ($r.Code -eq 0 -and $r.Calls.Count -eq 1 -and $r.Calls[0].Command -eq 'start' -and $r.Calls[0].Name -eq 'a b' -and $r.Calls[0].Trial -and $r.Calls[0].NoViewer -and
           $r.Calls[0].Share[0] -eq 'C:\in' -and $r.Calls[0].ShareWritable[0] -eq 'C:\out') 'powershell -File: run reaches the core as start with every parameter'
    $r = & $run @('start', '-Trial', '-Name', 'old style', '-Share', 'C:\x|C:\y')
    Check ($r.Code -eq 0 -and $r.Calls[0].Command -eq 'start' -and $r.Calls[0].Trial -and $r.Calls[0].Name -eq 'old style' -and $r.Calls[0].Share[0] -eq 'C:\x|C:\y') 'powershell -File: the old form binds the same parameters'
    $r = & $run @('run', '--name', 'p', '--program', 'C:\Program Files\My App\app.exe', '-d', '--trial')
    Check ($r.Code -eq 0 -and $r.Calls[0].Command -eq 'start' -and $r.Calls[0].Program -eq 'C:\Program Files\My App\app.exe') 'powershell -File: --program reaches the core whole'
    $r = & $run @('stop', 'vm1', 'vm2')
    Check ($r.Code -eq 0 -and $r.Calls.Count -eq 2 -and $r.Calls[0].Id -eq 'vm1' -and $r.Calls[1].Id -eq 'vm2' -and $r.Calls[1].Command -eq 'stop') 'stop two VMs: two core calls'
    $r = & $run @('stop', 'bad', 'vm2')
    Check ($r.Code -eq 1 -and $r.Calls.Count -eq 2 -and $r.Calls[1].Id -eq 'vm2' -and $r.Out -match 'no such VM') "a VM that fails does not keep the next one from being stopped (exit 1): calls $($r.Calls.Count), code $($r.Code)"
    $r = & $run @('mount', 'vm1', 'C:\z')
    Check ($r.Code -eq 3 -and $r.Calls[0].Command -eq 'mount') "the core's exit code (3: not everything attached) comes back"
    $r = & $run @('exec', 'vm1', 'cmd.exe', '/c', 'echo', 'hi there')
    Check ($r.Code -eq 0 -and $r.Calls[0].Command -eq 'exec' -and $r.Calls[0].Id -eq 'vm1' -and $r.Calls[0].Exe -eq 'cmd.exe /c echo "hi there"' -and -not $r.Calls[0].ExecMode) 'exec reaches the core as exec -Exe'
    $r = & $run @('exec', '-d', 'vm1', 'notepad.exe')
    Check ($r.Calls[0].Command -eq 'exec' -and $r.Calls[0].ExecMode -eq 'detach' -and -not $r.Calls[0].NoViewer) 'exec -d reaches the core as -ExecMode detach'
    $r = & $run @('exec', 'vm1', 'cmd.exe', '/c', 'exit7')
    Check ($r.Code -eq 7 -and $r.Out -match 'line from the program') "exec ends with the program's exit code and passes its output on: code $($r.Code)"
    $r = & $run @('exec', 'vm1', 'crash.exe')
    Check ($r.Code -eq -1073741819) "a Windows exit code above 0x7FFFFFFF comes back as the same 32 bits: code $($r.Code)"
    $r = & $run @('cp', 'C:\in.txt', 'vm1:C:\Users\Public\in.txt', '--json')
    Check ($r.Code -eq 0 -and $r.Calls[0].Command -eq 'cp' -and $r.Calls[0].Id -eq 'vm1' -and $r.Calls[0].Direction -eq 'to_vm' -and $r.Calls[0].HostPath -eq 'C:\in.txt' -and
           $r.Calls[0].GuestPath -eq 'C:\Users\Public\in.txt' -and $r.Calls[0].Json) 'cp reaches the core with its direction, both paths and --json'
    $r = & $run @('click', 'vm1', '10', '20')
    Check ($r.Code -eq 0 -and $r.Calls[0].Command -eq 'click' -and ($r.Calls[0].Point -join ',') -eq '10,20') 'click reaches the core with its point'
    $r = & $run @('key', 'vm1', 'ctrl+s')
    Check ($r.Calls[0].Command -eq 'key' -and $r.Calls[0].Keys -eq 'ctrl+s') 'key reaches the core with its chord'
    $r = & $run @('stop', 'bad', '--json')
    $failed = try { ($r.Out.Trim() -split "`n" | Select-Object -Last 1) | ConvertFrom-Json } catch { $null }
    Check ($r.Code -eq 1 -and $failed -and $failed.ok -eq $false -and $failed.error -match 'no such VM' -and $failed.vm -eq 'bad') "with --json an error is one JSON object: '$(($r.Out -replace '\s+', ' ').Trim())'"
    $r = & $run @('frobnicate', '--json')
    $failed = try { $r.Out.Trim() | ConvertFrom-Json } catch { $null }
    Check ($r.Code -eq 1 -and $failed -and $failed.ok -eq $false -and $r.Calls.Count -eq 0) 'an unknown command with --json: a JSON error'
    $r = & $run @('ps', '-q')
    Check ($r.Code -eq 0 -and $r.Out -match 'stub-id-1' -and $r.Out -match 'stub-id-2' -and $r.Out -notmatch '^\s*0\s*$') "the core's output comes through (ps -q ids): '$(($r.Out -replace '\s+', ' ').Trim())'"
    $r = & $run @('inspect', 'vm1')
    Check ($r.Code -eq 0 -and $r.Out -match '"label":"stub"') 'inspect JSON comes through'
    $r = & $run @('frobnicate')
    Check ($r.Code -eq 1 -and $r.Calls.Count -eq 0) 'an unknown command: exit 1, the core is not called'
    # Install consent (D-20261105-05): no record is yes, and the first use that needs it records it once.
    Check (-not (Test-Path -LiteralPath $consent)) 'commands without the consent (run --trial, stop, exec, ps, inspect) leave no record'
    $r = & $run @('gui')
    Check ($r.Calls[0].Command -eq 'hub' -and $r.Calls[0].Trial) 'gui with no record: hub with -Trial (installed = consent)'
    $saved = try { Get-Content -LiteralPath $consent -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null }
    # Match the notice by its ASCII part. The child's redirected stdout uses the console code page, so on an
    # English Windows (code page 437, e.g. the GitHub runner) its Korean words arrive as '?'.
    Check ($saved -and $saved.trial -eq $true -and $saved.source -eq 'install' -and $r.Out -match 'config trial off') 'the first use records the install consent and says so'
    $r = & $run @('run', '--name', 'x', '-d')
    Check ($r.Calls[0].Command -eq 'start' -and $r.Calls[0].Trial -and $r.Out -notmatch 'config trial off') 'later: run passes -Trial without saying it again'
    $r = & $run @('start', '-Name', 'old')
    Check ($r.Calls[0].Command -eq 'start' -and $r.Calls[0].Trial -and $r.Calls[0].Name -eq 'old') 'the old form without -Trial gets the consent too'
    $r = & $run @('config', 'trial', 'off')
    Check ($r.Code -eq 0 -and (Get-Content -LiteralPath $consent -Raw | ConvertFrom-Json).trial -eq $false) 'config trial off records no'
    $r = & $run @('gui')
    Check ($r.Calls[0].Command -eq 'hub' -and -not $r.Calls[0].Trial) 'after config trial off: hub without -Trial'
    $r = & $run @('start', '-Name', 'old')
    Check (-not $r.Calls[0].Trial) 'after config trial off: the old form without -Trial stays without it'
    $r = & $run @('run', '--trial', '-d')
    Check ($r.Calls[0].Trial) 'after config trial off: --trial still consents for one command'
    $env:WINTAINER_TRIAL = '1'
    $r = & $run @('gui')
    Check ($r.Calls[0].Command -eq 'hub' -and $r.Calls[0].Trial) 'WINTAINER_TRIAL=1: gui passes -Trial'
    $env:WINTAINER_TRIAL = ''
    $r = & $run @('config', 'trial', 'on')
    $env:WINTAINER_TRIAL = '0'
    $r = & $run @('gui')
    Check (-not $r.Calls[0].Trial) 'WINTAINER_TRIAL=0: no -Trial even with the record on'
    $env:WINTAINER_TRIAL = ''
    [IO.File]::WriteAllText($consent, '{not json', (New-Object Text.UTF8Encoding($false)))
    $r = & $run @('gui')
    Check (-not $r.Calls[0].Trial -and (Get-Content -LiteralPath $consent -Raw) -eq '{not json') 'an unreadable record is no, and it is left as it is'
    Remove-Item -LiteralPath $consent
    $env:WINTAINER_TRIAL = '1'
    $r = & $run @('gui')
    Check ($r.Calls[0].Trial -and -not (Test-Path -LiteralPath $consent)) 'WINTAINER_TRIAL=1 records nothing'
    $env:WINTAINER_TRIAL = ''
    # The language and theme reach the core (and so dbictl, DbiView, the overview) through WINTAINER_LANG / WINTAINER_THEME.
    $settingsFile = Join-Path $area 'root.launcher\settings.json'
    $savedLang = $env:WINTAINER_LANG; $savedTheme = $env:WINTAINER_THEME
    try {
        $env:WINTAINER_LANG = ''; $env:WINTAINER_THEME = ''
        [IO.File]::WriteAllText($settingsFile, '{"theme":"dark","language":"ko","other":42}', (New-Object Text.UTF8Encoding($false)))
        $r = & $run @('config', 'language', 'en')
        $saved = Get-Content -LiteralPath $settingsFile -Raw -Encoding UTF8 | ConvertFrom-Json
        Check ($r.Code -eq 0 -and $saved.language -eq 'en' -and $saved.theme -eq 'dark' -and $saved.other -eq 42 -and $r.Out -match 'English' -and $r.Calls.Count -eq 0) "config language en: written, other fields kept, said in English: $(($r.Out -replace '\s+', ' ').Trim())"
        $r = & $run @('ps')
        Check ($r.Calls[0].Lang -eq 'en' -and $r.Calls[0].Theme -eq 'dark') "the core gets the setting's language and theme: $($r.Calls[0].Lang)/$($r.Calls[0].Theme)"
        $env:WINTAINER_LANG = 'ko'; $env:WINTAINER_THEME = 'Light'
        $r = & $run @('ps')
        Check ($r.Calls[0].Lang -eq 'ko' -and $r.Calls[0].Theme -eq 'light') 'the shell variables come before the file (theme normalized to lower case)'
        $env:WINTAINER_LANG = ''; $env:WINTAINER_THEME = ''
        $r = & $run @('help')
        Check ($r.Code -eq 0 -and $r.Out -match 'Wintainer command line' -and $r.Out -match 'config language ko\|en\|auto') 'help follows the setting (English usage)'
        $r = & $run @('frobnicate')
        Check ($r.Code -eq 1 -and $r.Out -match 'Unknown command') 'errors follow the setting too'
        [IO.File]::WriteAllText($settingsFile, '"just a string"', (New-Object Text.UTF8Encoding($false)))
        $r = & $run @('config', 'language', 'ko')
        Check ($r.Code -eq 1 -and (Get-Content -LiteralPath $settingsFile -Raw) -eq '"just a string"') 'config language refuses a settings file that is not a JSON object (exit 1, file unchanged)'
        Remove-Item -LiteralPath $settingsFile
        $r = & $run @('config', 'language', 'auto')
        Check ($r.Code -eq 0 -and (Get-Content -LiteralPath $settingsFile -Raw | ConvertFrom-Json).language -eq 'auto') 'config language auto writes auto'
        # In-process (as .\wintainer.ps1 in the person's own PowerShell): the variables are put back afterwards.
        Remove-Item -LiteralPath $settingsFile
        $env:WINTAINER_LANG = $null; $env:WINTAINER_THEME = 'dark'
        $null = & (Join-Path $area 'wintainer.ps1') ps 6>$null
        Check ($null -eq $env:WINTAINER_LANG -and $env:WINTAINER_THEME -eq 'dark') "in-process: WINTAINER_LANG and WINTAINER_THEME are as before the call ('$env:WINTAINER_LANG'/'$env:WINTAINER_THEME')"
    } finally { $env:WINTAINER_LANG = $savedLang; $env:WINTAINER_THEME = $savedTheme }
} finally {
    $env:WINTAINER_TRIAL = ''
    Remove-Item -LiteralPath $area -Recurse -Force -ErrorAction SilentlyContinue
}
# ---- a helper the launcher leaves running does not keep the reader of the launcher's output waiting (2026-12-08) ----
# The launcher's own functions run in a child PowerShell whose output this test reads through pipes, the way an MCP
# server or a script reads `run --json`. The child starts a helper that sleeps, says one line and ends. Started the
# plain way (Start-Process with its output in files) the helper keeps the child's pipes open, so the reader sees the
# end of the output only when the helper is over; started with Start-HelperProcess, which hands the helper its own
# three handles and no other, it does not.
$helperArea = Join-Path ([IO.Path]::GetTempPath()) ("wintainer-helper-test-{0}" -f $PID)
New-Item -ItemType Directory -Force -Path $helperArea | Out-Null
$helperShell = Join-Path $PSHOME 'powershell.exe'
$helperFunctions = Get-FunctionText $corePath 'Use-WintainerLanguage', 'Use-LauncherHelper', 'Start-HelperProcess'
function Start-HelperRun([string]$kind) {
    $out = Join-Path $helperArea "$kind.json"
    $idFile = Join-Path $helperArea "$kind.id"
    $start = if ($kind -eq 'plain') { '$p = Start-Process -FilePath $shell -ArgumentList $arguments -PassThru -WindowStyle Hidden -RedirectStandardOutput $out -RedirectStandardError ($out + ''.err'')' }
             else { '$p = Start-HelperProcess $shell $arguments $out; "started=$($p.GetType().FullName) id=$($p.Id) exited=$($p.HasExited) own-way=$([bool](''Wintainer.Launcher.Helper'' -as [type]))"' }
    $body = @'
$ErrorActionPreference = 'Stop'
$script:WintainerLang = 'en'; $script:WintainerTheme = ''
@FUNCTIONS@
$shell = '@SHELL@'; $out = '@OUT@'
$arguments = @('-NoProfile', '-NonInteractive', '-Command', '"Write-Output helper-says; Start-Sleep -Seconds 14"')
@START@
[IO.File]::WriteAllText('@IDFILE@', ('{0} {1}' -f $p.Id, $p.StartTime.ToFileTimeUtc()))
'run-done'
'@.Replace('@FUNCTIONS@', $helperFunctions).Replace('@SHELL@', ($helperShell -replace "'", "''")).Replace('@OUT@', ($out -replace "'", "''")).Replace('@START@', $start).Replace('@IDFILE@', ($idFile -replace "'", "''"))
    $script = Join-Path $helperArea "$kind-run.ps1"
    [IO.File]::WriteAllText($script, $body, (New-Object Text.UTF8Encoding($true)))
    $i = New-Object Diagnostics.ProcessStartInfo
    $i.FileName = $helperShell
    $i.Arguments = "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$script`""
    $i.UseShellExecute = $false
    $i.CreateNoWindow = $true
    $i.RedirectStandardInput = $true
    $i.RedirectStandardOutput = $true
    $i.RedirectStandardError = $true
    $run = [Diagnostics.Process]::Start($i)
    $run.StandardInput.Close()
    return [pscustomobject]@{ Process = $run; Out = $run.StandardOutput.ReadToEndAsync(); Err = $run.StandardError.ReadToEndAsync(); IdFile = $idFile; HelperOut = $out }
}
# The helper of a run, only when it is the process the run recorded (its id and its start time); else $null.
function Get-HelperOf($run) {
    if (-not (Test-Path -LiteralPath $run.IdFile)) { return $null }
    $parts = ([IO.File]::ReadAllText($run.IdFile)).Split(' ')
    $one = $null
    try { $one = [Diagnostics.Process]::GetProcessById([int]$parts[0]); if ($one.StartTime.ToFileTimeUtc() -ne [long]$parts[1]) { $one.Dispose(); $one = $null } } catch { $one = $null }
    return $one
}
$helperRuns = @()
try {
    $plain = Start-HelperRun 'plain'; $helperRuns += $plain
    $null = $plain.Process.WaitForExit(60000)
    $plainEnded = $plain.Process.HasExited
    $plainSeen = $plain.Out.Wait(5000)
    $plainHelper = Get-HelperOf $plain
    Check ($plainEnded -and -not $plainSeen -and $plainHelper -and -not $plainHelper.HasExited) "control: after a plain Start-Process with output files the run has ended, yet its output has no end while the helper lives (run ended: $plainEnded, end of output seen: $plainSeen)"
    if ($plainHelper -and -not $plainHelper.HasExited) { $plainHelper.Kill() }
    Check ($plain.Out.Wait(20000) -and [string]$plain.Out.Result -match 'run-done') 'control: the end of the output comes once the helper is over'

    $held = Start-HelperRun 'held'; $helperRuns += $held
    $null = $held.Process.WaitForExit(60000)
    $heldSeen = $held.Out.Wait(5000) -and $held.Err.Wait(5000)
    $heldHelper = Get-HelperOf $held
    $heldText = if ($heldSeen) { [string]$held.Out.Result } else { '' }
    Check ($held.Process.HasExited -and $heldSeen -and $heldText -match 'run-done' -and $heldHelper -and -not $heldHelper.HasExited) "Start-HelperProcess: the reader sees the end of the run's output and of its errors while the helper still runs (end seen: $heldSeen; errors: $(if ($held.Err.IsCompleted) { ([string]$held.Err.Result).Trim() }))"
    Check ($heldText -match 'started=System\.Diagnostics\.Process id=\d+ exited=False own-way=True' -and $heldHelper -and $heldText -match "id=$($heldHelper.Id) ") "what comes back is the helper as a Process, started the launcher's own way: $($heldText -replace '\s+', ' ')"
    $helperSaid = ''
    for ($n = 0; $n -lt 40 -and $helperSaid -notmatch 'helper-says'; $n++) {
        Start-Sleep -Milliseconds 250
        try { $stream = New-Object IO.FileStream($held.HelperOut, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite); try { $helperSaid = (New-Object IO.StreamReader($stream)).ReadToEnd() } finally { $stream.Dispose() } } catch { }
    }
    Check ($helperSaid -match 'helper-says') "the helper's own output still goes to its file: $($helperSaid.Trim())"
} finally {
    foreach ($run in $helperRuns) {
        $helper = Get-HelperOf $run
        if ($helper) { try { if (-not $helper.HasExited) { $helper.Kill(); $null = $helper.WaitForExit(10000) } } catch { } finally { $helper.Dispose() } }
        try { if (-not $run.Process.HasExited) { $run.Process.Kill() } } catch { }
    }
    for ($n = 0; $n -lt 20 -and (Test-Path -LiteralPath $helperArea); $n++) {
        try { [IO.Directory]::Delete($helperArea, $true) } catch { Start-Sleep -Milliseconds 500 }
    }
}
Check (-not (Test-Path -LiteralPath $helperArea)) "the helper test's folder is removed again: $helperArea"
"failures: $fail"
exit $fail
