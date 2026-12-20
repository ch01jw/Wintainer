English | [한국어](../cli.md)

# Commands

Wintainer has three command lines.

| Command line | For whom | Where |
|---|---|---|
| `wintainer` | People and AI. It is used like Docker | `wintainer.ps1` in the package (`scripts\wintainer.ps1` in the development tree) |
| `wintainer.ps1 <command> -Option` | The old form. Launcher options are given directly | `wintainer-core.ps1` in the package (`scripts\dbi-workspace.ps1`) |
| `dbictl` | The launcher and automation. JSON input and output | `dbictl.exe` |

Run all of them in an administrator PowerShell. In cmd.exe, `wintainer.cmd` in the package does the same work.

An AI tool does the same work through the MCP server (`wintainer-mcp.ps1`). This server only runs `wintainer` with `--json`. [Connecting AI tools (MCP)](mcp.md)

## wintainer

```text
wintainer run [--name NAME] [-v PATH[:ro|:rw]]... [--app notepad] [--network proxy --allow NAME,...]
            [-m 4g] [-d] [--no-desktop] [--wait-desktop] [--program PROGRAM] [--resolution 1920x1080]
            [--kd [--no-kd-window]] [--allow-extra-image] [--trial]
wintainer run --keep --name NAME [the options of run]
wintainer start NAME [the options of run, without --name]
wintainer rm NAME                 (a kept VM: deletes it with its disk)
wintainer ps [-a] [-q]
wintainer stop <VM>...            (rm does the same for a VM that is not a kept VM)
wintainer exec [-d] [--wait] [-w DIR] [--timeout SECONDS] [--encoding oem|utf8] [--cmdline] [--json]
            <VM> <PROGRAM> [ARGS...]
wintainer cp <PATH ON THIS PC> <VM>:<PATH IN THE VM>
wintainer cp <VM>:<PATH IN THE VM> <PATH ON THIS PC>
wintainer view <VM>               (attach and open do the same)
wintainer mount <VM> <PATH>[:ro|:rw]... [--app notepad]
wintainer screenshot <VM> [-o FILE.png] [--window HWND]
wintainer windows [VM]
wintainer click [VM] <X> <Y> [--right] [--double] [--window HWND]
wintainer move [VM] <X> <Y>
wintainer scroll [VM] <X> <Y> <NOTCHES> [--horizontal]
wintainer drag [VM] <X1> <Y1> <X2> <Y2>
wintainer type [--window HWND] <VM> <TEXT...>
wintainer key [VM] <KEY>
wintainer clipboard [VM] get | set <TEXT...>
wintainer resolution [VM] 1920x1080
wintainer logs <VM> [-n 50]
wintainer inspect <VM>
wintainer desktop <VM>
wintainer gui                     (hub does the same)
wintainer images
wintainer qualify
wintainer prepare
wintainer yield [-Execute]
wintainer config autoclean on|off
wintainer config trial on|off
wintainer config language ko|en|auto
wintainer help
```

`<VM>` is a name or the first characters (3 or more) of an ID. If you leave it out, the last VM started is used (not for `exec`, `type` and `cp`).

`ps`, `exec`, `cp`, `screenshot`, `windows`, the input commands, `run`, `start`, `stop` and `rm` take `--json`. [--json](#--json)

### run

Makes a new VM and starts it.

| Option | Meaning |
|---|---|
| `--name NAME` | Name of the VM. Other commands address the VM by this name |
| `-v PATH` | Mounts a folder or file of this PC on the VM desktop. The default is read-only (`:ro`). With `:rw` the VM can change it. For a file, a copy is mounted. Inside the VM it also appears as a drive letter (starting at Z:) |
| `--app notepad` | Copies the Notepad of this PC (with its language files) and mounts it on the VM desktop as '메모장' (Korean for Notepad; the name is the same in every language). The copy is deleted when the VM is stopped |
| `--network proxy --allow NAME,...` | Trial feature. HTTPS goes out only to the allowed names. The connection log is `root\workspaces\<id>\egress.jsonl` |
| `-m 4g` | Memory (1g to 128g, default 4g). A value larger than the memory of this PC is refused before the VM is made. A value larger than the memory that is free now is reported, and the VM starts |
| `-d` | Opens no window |
| `--no-desktop` | Makes no real desktop (app-window view only) |
| `--wait-desktop` | Ends only when the real desktop is ready. Without it, `run` can end when the VM runs and the desktop logon has only been started (the logon then goes on for up to about one minute). `desktop` in the `--json` answer tells which |
| `--resolution WxH` | Screen size of the VM (640x480 to 7680x4320, even width). After the start, the virtual monitor inside the VM is set to that size. Without the option the size stays 640x480. [Screen size](#screen-size) |
| `--program PROGRAM` | Shows the window of that one program instead of the desktop (this includes `--no-desktop`). If it is the path of a program on this PC, the folder of the program is mounted read-only and the program runs from the VM drive letter. The Notepad of this PC is mounted with `--app notepad` and started. A Windows program that exists inside the VM, such as `cmd.exe`, and any other text run in the VM as they are. For Edge (`msedge.exe`) the required switches are added |
| `--kd` | Trial feature. Turns on the kernel debugger for this VM only. `kd` must attach before the VM boots, so the launcher opens the `kd` window for you or shows the command at once. `--no-kd-window` only shows the command. [Kernel debugger](../kernel-debugging.md) (Korean) |
| `--allow-extra-image` | Prepares one more image although other work folders already made two or more layers for this build. More layers block Windows cumulative updates |
| `--trial` | Gives the trial consent for this command only. The consent is on with the install, so this is usually not needed (use it after `config trial off`) |

Examples:

```powershell
wintainer run --name report -v C:\data -v C:\results:rw --app notepad
wintainer run --name web --network proxy --allow example.com,*.github.com -d
wintainer run --name code --program "$env:LOCALAPPDATA\Programs\Microsoft VS Code\Code.exe"
wintainer run --name shell --program cmd.exe
```

### ps, stop, view, mount

```powershell
wintainer ps -a                         # also the stopped VMs
wintainer stop report web               # several VMs at once
wintainer view report                   # app-window view. The VM and the AI work continue after it is closed
wintainer mount report C:\more-data:rw  # mount more into a running VM (it gets the next drive letter)
```

### Kept VMs

A VM is deleted with its disk when it stops. A kept VM keeps its disk, so the programs installed and the files written in it are there the next time.

```powershell
wintainer run --keep --name dev -m 8g    # a new kept VM (the other options of run work as usual)
wintainer stop dev                       # Windows in the VM is shut down, then the VM ends. The disk stays
wintainer ps -a                          # the kept VMs and their state are listed too
wintainer start dev -v C:\data           # the same disk again. Memory, mounts, network and window are this start's
wintainer rm dev                         # deletes the kept VM together with its disk (stop it first)
```

- The name is 1 to 32 characters of `a-z`, `0-9`, `-` and `_`, and starts with a letter or a digit. While the kept VM runs it is the VM's name for every other command. No other VM can take that name.
- `stop` and `kill` never delete a kept VM's disk. Only `rm <NAME>` does, and only for a word that is exactly a kept VM's name. For any other word `rm` stops a VM, as before.
- When Windows inside a VM is shut down (`shutdown /s`), Wintainer notices that the VM is gone and settles it like a `stop`: a kept VM keeps its disk, any other VM is deleted. A restart from inside (`shutdown /r`) ends the VM the same way: a kept VM comes back with `start`, any other VM is gone with what was in it.
- States in `ps -a`: `running`, `stopped`, cut off (the PC restarted or the broker ended while it ran; the disk is kept and the next `start` settles the record), `lost` (Windows no longer has the disk; `rm` deletes the record).
- With `--json`, `ps` lists the kept VMs under `kept` (`name`, `state`, `created_at`, `last_stopped_at`, `starts`, `vm`), and the answers of `run --keep` and `start` carry `kept` with the name.
- A kept VM is bound to the image it was made on. `cleanup` and `yield` list that image as held and do not delete it, so a Windows cumulative update that the image blocks stays blocked until the kept VMs are deleted. After a Windows update that changes the build, a kept VM made before it does not start (`rm` deletes it).
- On a Windows build where deleting a disk has not been observed yet, `rm` is a trial feature like `cleanup -Execute`. It runs under the trial consent (on by default) or with `--trial`.
- Not together with `--kd`. One work folder holds at most 64 kept VMs.

### exec

Runs a program inside the VM. Since 2026-12-03 it returns the output and the exit code of a console program (like docker exec).

```powershell
wintainer exec report cmd.exe /c dir C:\Users\Public            # the output appears in this window, and the command ends with that program's exit code
wintainer exec -w C:\Users\Public report cmd.exe /c dir         # with a working folder
wintainer exec --timeout 60 report cmd.exe /c "ping -n 100 127.0.0.1"   # ended after 60 seconds (exit code 124)
wintainer exec --encoding utf8 report Z:\app.exe --version      # a program that writes UTF-8 (Z: is a mounted folder)
wintainer exec report Z:\Code.exe Y:\                           # window program: only started, its pid is reported
wintainer exec -d report cmd.exe                                # show a visible cmd window on the VM desktop
```

Options go before `<VM>`. Everything after `<VM>` is the program and its arguments.

| Program | What happens |
|---|---|
| Console program | It is waited for. Standard output is shown line by line as it comes, and standard error goes to stderr. The command ends with the exit code of the program |
| Window (GUI) program (a browser, for example) | It is only started, as before, and its pid is reported. A program that is only started is released, and Wintainer keeps none of its output. With `--wait`, this kind of program is waited for too |

| Option | Meaning |
|---|---|
| `-d` | Does not wait. The program is only started on the VM desktop. A console program shows its own console window. This is what `exec` did before 2026-12-03 |
| `--wait` | Also waits until a window program ends |
| `-w DIR` | Working folder inside the VM |
| `--timeout SECONDS` | After that time the program and what it started are ended. The command ends with exit code 124 |
| `--encoding oem\|utf8` | How the output bytes are read. The default `oem` is the console code page (what `cmd.exe` uses). Use `utf8` for a program that writes UTF-8 |
| `--cmdline` | The one word after `<VM>` is used as the whole command line, as it is. This is for a caller that already has the command line as one string |
| `--json` | The result as one line of JSON. The output text is included unchanged |

Exit codes of `exec` itself:

| Exit code | Meaning |
|---|---|
| 124 | The `--timeout` time passed and the program was ended |
| 125 | The request did not reach the VM |
| 127 | The VM could not start the program |

Any other value is the exit code of the program.

- The program runs as the SYSTEM account inside the VM. Its input (stdin) is empty, so you cannot answer a program that waits for input.
- Control characters and escape sequences in the output are removed before it is printed on this (administrator) console. With `--json` the text is returned as it is.
- The output is read in parts. If the program writes more than about 4 MB faster than it is read, the oldest output that was not yet read is lost. The command then says how many bytes were lost.
- If a start request gets no reply, the same request is asked again. The program is still not started twice.
- The request file that holds the command line is removed when the call ends. A file left by a call that was cut off from outside (a closed window, a time limit) is removed the next time a command runs.
- In a VM that was started by another version of Wintainer (a VM started before Wintainer was replaced), the command stops with the message "This VM was started by another version and does not know this command. Stop it and run a new one." The same is true for `cp`. Stop that VM (`wintainer stop <VM>`) and run a new one (`wintainer run ...`).

### cp

Copies a file or folder between a running VM and this PC (like docker cp). One side is `<VM>:<path in the VM>`, the other side is a path on this PC.

```powershell
wintainer cp C:\data\in.csv report:C:\Users\Public\in.csv     # copy in
wintainer cp C:\data report:C:\Users\Public\                  # copy a folder in (C:\Users\Public\data)
wintainer cp report:C:\Users\Public\out.csv C:\results        # copy out (if C:\results is a folder: C:\results\out.csv)
```

**The name of what is received**

- If the receiving side is an existing folder, the item goes into it under its own name. A path in the VM that ends in `\` is also treated as a folder. Otherwise the path you wrote becomes the new name.
- When you copy out of a VM into an existing folder, the item is named after the last name of the VM path. So that path must end in a real file or folder name. A VM path with a `.` or `..` part is refused, for copies in and out.
- When you copy into a VM, missing folders above the destination are made in the VM. When you copy out, the receiving folder on this PC must already exist.
- A file that is already there is replaced.
- A folder is never copied into itself.

**The path on this PC**

- It must be a full local path below a drive root (for example `C:\data\in.csv`). A drive root itself (`C:\`) and a network path are not used. The letter of a network drive and a drive letter that `subst` gave to a folder are not used either. A path takes no `*` or `?`.
- A path that overlaps Wintainer's own work folder (root) or launcher folder (`<root>.launcher`) is refused. This means a path that is one of these folders, holds one of them, or lies inside one of them.
- A destination (the path on this PC when you copy out of a VM) is refused in the same way when it overlaps the Windows folder, ProgramData or the folder Wintainer runs from (the package folder).
- The rules look at the path Windows really uses. Trailing dots and spaces are dropped and a short (8.3) name becomes the long one before the check (`C:\ProgramData.` is `C:\ProgramData`). The protected folders and the path you give are also compared by their real place, with links followed.
- A destination that goes through a junction or a symbolic link is refused, because that is another name for some other place. A folder that is the place itself, such as one that OneDrive keeps, is accepted.
- A junction or a symbolic link that is already inside the destination folder is not written through either. The copy stops when it meets one.
- A path with a part that exists but cannot be checked, because the folder above it cannot be listed, is not used.

**Links**

- Links (junctions, symbolic links) are neither copied nor followed.
  - Copying into a VM: links inside the folder on this PC are left out.
  - Copying out of a VM: links inside the folder in the VM are skipped, and the command says how many there were. If the VM path itself is a link, nothing is copied.
- What comes out of a VM is first moved out of the transfer folder that is shared with the VM. After the move the VM cannot reach the folders (a file the VM made a second name for, a hard link, can still be written to; only the content that is received changes). Then it is copied to the destination entry by entry. A link anywhere stops the copy.
- Received files are plain files. Hidden and system marks that a VM set are not carried over.

**Transfer folders**

- A copy passes through two folders per VM below the launcher folder (`<root>.launcher`). Both are shared with that VM while it runs. The folder for what goes in is shared read-only. The folder where the VM puts what comes out is shared writable.
- The folder for what comes out stays writable for the VM from the first copy out of that VM until the VM stops. It has no size limit (like a folder mounted with `:rw`).
- Only one `cp` at a time runs for one VM.
- In a VM that was started by another version of Wintainer, `cp` stops with the message "This VM was started by another version and does not know this command. Stop it and run a new one."

### Input commands

These are the same actions that an AI tool uses. Coordinates are pixels of the VM screen, the same as in a picture taken with `screenshot`.

| Command | What it does |
|---|---|
| `wintainer windows [VM]` | Window list: HWND, PID, title, class, position, size |
| `wintainer click [VM] <X> <Y> [--right] [--double] [--window HWND]` | Click. `--right` uses the right button, `--double` clicks twice |
| `wintainer move [VM] <X> <Y>` | Moves the pointer |
| `wintainer scroll [VM] <X> <Y> <NOTCHES> [--horizontal]` | Turns the wheel. The number of notches is -30 to 30, and a positive number is up. `--horizontal` turns the horizontal wheel |
| `wintainer drag [VM] <X1> <Y1> <X2> <Y2>` | Presses at the first point and releases at the second point |
| `wintainer type [--window HWND] <VM> <TEXT...>` | Types text. Everything after `<VM>` is the text |
| `wintainer key [VM] <KEY>` | One key or a combination: `enter`, `esc`, `tab`, `ctrl+s`, `alt+f4`, `win+r`, `f5`, `up` … `win+l` is refused |
| `wintainer clipboard [VM] get` | Reads the text on the VM's own clipboard |
| `wintainer clipboard [VM] set <TEXT...>` | Puts text on the VM's own clipboard |

```powershell
wintainer windows report
wintainer click report 200 150
wintainer click report 640 360 --right
wintainer scroll report 400 300 -3
wintainer type report hello
wintainer key report ctrl+s
wintainer clipboard report get
```

- `--window HWND` (or `HWND:PID`) sends the action to that one window, not to the screen. This also works in a VM without a logged-on desktop. `windows` shows the HWND and the PID. `click`, `type`, `key` (one key only) and `screenshot` take this option.
- A click that is sent to a window is a single left click. Its coordinates are pixels of the picture of that window only (`screenshot --window`).
- The right button was added on 2026-12-03. Only a single click on the screen works (not together with `--double` or `--window`).
- The clipboard is the VM's. The clipboard of this PC is neither read nor changed.
- Text typed into a VM or put on its clipboard is not left in a file on this PC. The request file is removed after each call.

### --json

With `--json`, the commands `ps`, `exec`, `cp`, `screenshot`, `windows`, the input commands, `run`, `start`, `stop` and `rm` print the result as one line of JSON. This is for a program that calls the command.

```powershell
wintainer ps --json
wintainer exec --json report cmd.exe /c dir
wintainer screenshot report -o screen.png --json
```

- The JSON uses ASCII only. Other characters, such as Korean, are written as `\uXXXX`.
- Progress lines go to stderr. Only the one result line goes to stdout.
- An error is `{"ok":false,"error":"..."}` and the exit code is 1. `exec` keeps its own exit codes from above (124, 125, 127).
- The answer of `run` looks like `{"ok":true,"vm":"<ID>","name":"...","partial":false,"desktop":"preparing"}`. `desktop` is the state of the real desktop: `ready`, `preparing` (the logon is under way; with `--wait-desktop` the command waits for it), `skipped` (not tried; `desktop_reason` gives the reason), `unavailable` (cannot be used on this build), `failed`, or `none` (not asked for).
- When `run` ends with the desktop logon only started, a program that reads the output of this command sees the end of the output as soon as `run` ends (since 2026-12-08; before, the output stayed open until the logon had ended).

### screenshot, logs, inspect

```powershell
wintainer screenshot report -o screen.png
wintainer screenshot report --window 131178 -o window.png   # one window only (windows shows the HWND)
wintainer logs report -n 100            # the VM records and (for a VM with network) the connection log
wintainer inspect report                # the whole VM record (JSON)
```

`screenshot` captures the logged-on desktop. In a VM without a desktop (`--no-desktop`, `--program`) it draws the windows that are shown into one picture and saves it. To capture one window only, add `--window HWND` (or `HWND:PID`). This also works in a VM without a desktop.

In `inspect`, `Running` describes the VM lifecycle. The current release leaves `automation_ready` set to `false` even when the desktop is visible. That field cannot tell you whether or when the screen became available.

### desktop

```powershell
wintainer desktop report
```

Makes that VM the real, logged-on desktop. This PC has only one desktop. If another VM has it, stop that VM first. Taking the desktop over (`--take`) is blocked, because the VM that hands it over loses its AI session.

The VM makes the desktop by logging on by itself (`dbictl workspace desktop-logon`).

1. The host first claims the desktop place of this PC.
2. The agent inside the VM gives the console account a new random password and sets a one-time automatic logon. Then it closes the logon screen.
3. When the logon has happened, the agent at once restores the automatic logon settings and changes the password again. Then it waits until the desktop takes input, and answers.

The password does not leave the VM. If the logon failed or its result is not certain, the VM keeps the claim, so no other VM tries to log on.

Before the logon, the VM checks whether the Windows component that the desktop depends on (`oobe\UserOOBE.dll`) is one that Wintainer has checked. If it is not (a Windows update changed it), the VM logs on only when the host agrees. The launcher agrees when the check of this PC passed with the present DLL, including the test that the desktop stays. Without such a record the launcher says "Stop this VM and run wintainer qualify once (about 15 minutes); after that the desktop is used." A `run` that wants a desktop runs that check by itself first when it sees that the DLL changed. The earlier method (a hidden logon through the host's `WindowsSandboxClient`) remains as the launcher option `-DesktopVia viewer`.

### gui, images, qualify, prepare, yield, config

| Command | Meaning |
|---|---|
| `wintainer gui` | The overview window. It shows the running VMs on one screen, and a double-click opens the window of that VM. It has New VM and Stop buttons. In New VM you choose "Desktop" or "Program window" (one chosen program, the same as `run --program`). If the consent is off, New VM works only in a window that was opened with `gui --trial` |
| `wintainer images` | Shows the layers and folders Wintainer made on this PC (deletes nothing). It also shows the number of container layers on the whole PC and their owners (the Windows Sandbox base, this work folder, others) |
| `wintainer qualify` | Checks this PC and Windows build (several minutes; about 15 minutes after a Windows update changed the desktop component). `run` does this by itself first when it is needed. But after a desktop check was recorded as failed, `run` does not try again, so run `qualify` yourself |
| `wintainer prepare` | Does the check that a Windows update requires ahead of time. With autoclean on, it also deletes old layers. The overview window does this by itself when it opens and every 30 minutes |
| `wintainer yield` | When a Windows cumulative update cannot be installed because of the Wintainer image (error 0x8000ffff), this clears the images of this work folder. Alone it only shows them. `yield -Execute` deletes them after a confirmation. They are prepared again after the update and the restart |
| `wintainer config autoclean on\|off` | Automatic cleanup of old layers. When it is on and no VM runs, `prepare` and the `stop` of the last VM delete the old layers that an update left, and Wintainer gets out of the way of a blocked cumulative update by itself. It is off until a person decides, and Wintainer asks once after the first `run` (see below) |
| `wintainer config trial on\|off` | Turns the trial consent on or off. It is on with the install |
| `wintainer config language ko\|en\|auto` | Language of the command line and the windows. `auto` (the default) follows the Windows display language (Korean if that is Korean, otherwise English) |

On a PC where nobody has decided about the automatic cleanup yet, Wintainer asks once, after a `run` that a person started in a console has started the VM. The question is whether Wintainer may clear the way by itself for a blocked Windows cumulative update.

- 'yes': when an update is blocked and no VM runs, Wintainer deletes its own image. The next `run` prepares the image again. This applies to this Windows build and to later Windows builds, and from then on Wintainer deletes without asking again.
- 'no': nothing is deleted. A blocked update is only reported. '아니오', '아니요' and 'no' all count as no.
- The answer is recorded together with the Windows build that the question named. If there is no answer, nothing is decided and the next `run` asks again. Until then the feature is off.
- To change it later, use `wintainer config autoclean on|off`. `config autoclean on` alone deletes only on Windows builds where Wintainer has already observed a layer delete. To include trial builds, as the 'yes' of the question does, turn it on with `wintainer config autoclean on --trial`.
- A `run` called with `--json` and New VM in the overview window do not ask.

The reasons and the conditions are in [Platform support](../platform-support.md#누적-업데이트와-레이어) (Korean).

The overview footer shows elapsed time for a new VM requested from that window. If a Windows compatibility check is needed, a temporary VM appears first and closes automatically. The desktop check timer on the command line covers only that observation period.

Keys of the overview window:

| Key | What it does |
|---|---|
| Arrow keys, Home, End | Select a VM |
| Enter, double-click | Open the window of the selected VM |
| Delete | Stop the selected VM (asks for confirmation) |
| Ctrl+N | New VM |
| F5 | Read the list again |
| Esc | Clear the selection |
| Right-click, Shift+F10 | Menu: Open window, Stop, Copy ID |

### Screen size

```powershell
wintainer run --name report --resolution 1920x1080   # at the start
wintainer resolution report 2560x1440                # a running VM
```

- Overview window: **Screen size** in the New VM dialog (default 1920x1080; "Unchanged" is 640x480). For a running VM, right-click the card → **Screen size** (1280x720, 1600x900, 1920x1080, 2560x1440, 3840x2160).
- The overview card waits for the first frame, then displays its pixel dimensions before scaling. When the stream disconnects, the card clears both the picture and its dimensions.
- If the overview times out waiting for a size change, it reports that the result is unconfirmed. The change may still be in progress.
- The plain text output of `wintainer screenshot` shows the saved PNG dimensions alongside the path. For a single window this is the window image size. For several windows drawn together it is the canvas size.
- A virtual monitor (Wintainer Display, an IddCx driver) is attached inside the VM and set to that size. Each VM has its own, so several VMs run at different sizes, and a VM without a desktop (`--no-desktop`, app-window view) works too. The first time takes about 10 seconds, including the driver installation. A later change takes a few seconds.
- The driver is installed only inside the VM. It is signed with a one-time certificate that is made in that VM (the key is deleted after signing, and the certificate is only in the trust list of that VM). Nothing is installed on this PC.
- For a size that is not in the list, the virtual monitor is attached again with that size. The record inside the VM is `C:\Windows\DBI\display\last-result.json`.
- This feature needs `WintainerDisplay.exe` and `WintainerDisplay.dll` in the package (the build needs the WDK NuGet package, `scripts/fetch-wdk.ps1`). The earlier method (a hidden RDP connection, for one desktop VM only) remains as the launcher option `-ResolutionVia rdp`.

### Language and theme

Wintainer speaks Korean and English. In the settings (gear) menu of the overview window, choose **Language** and **Theme** (Automatic, Light, Dark). The chosen values are kept in `<root>.launcher\settings.json` next to the work folder. The command line (`wintainer config language`) uses the same file.

This is the order of precedence. An earlier item wins.

1. The environment variables `WINTAINER_LANG` (`ko`, `en`) and `WINTAINER_THEME` (`light`, `dark`). They apply only in that shell.
2. `language` and `theme` in `settings.json`.
3. The Windows settings. The language follows the display language, and the theme follows the app mode (light or dark).

A VM window (DbiView) that is opened from the overview window uses the same language and theme as the overview window.

## wintainer.ps1 (the old form)

```powershell
.\wintainer.ps1 start -Trial -Name report -Share "C:\data|C:\data\note.txt" -ShareWritable "C:\results"
.\wintainer.ps1 status
.\wintainer.ps1 demo                      # AI control demo
.\wintainer.ps1 stop
.\wintainer.ps1 cleanup                   # show only
.\wintainer.ps1 cleanup -Execute          # delete old layers and the disks of ended VMs (type 'delete')
.\wintainer.ps1 cleanup -All -Execute     # delete everything (uninstall)
.\wintainer.ps1 start -Trial -AutoDelete on   # policy: delete the disks of VMs that a restart ended, without asking
```

`Get-Help .\wintainer-core.ps1 -Detailed` shows all options.

## dbictl

`dbictl` is the low-level command that the launcher uses. Its results are JSON, and the schemas are in [`schemas/`](../../schemas). Every command that changes state requires a `--confirm-*` option.

**Read-only**

```text
dbictl inspect [--json] [--out NEW.json]                 host inspection
dbictl sandbox status [--out NEW.json]                   whether the user's Windows Sandbox runs
dbictl profile generate | refresh                        the observed profile of this PC
dbictl image plan [--json] [--require-ready]             the image plan and what blocks it (exit code 0/1/2/3)
dbictl image layers [--root DIR]                         the container layers of the whole PC and their owners
```

**Work environment (broker)**

```text
dbictl workspace start --root DIR [--memory-mb 512..131072] [--viewer] [--trial-unverified-build]
                       [--kernel-debug --confirm-kernel-debug] --confirm-start
dbictl workspace list | status --id GUID | stop --id GUID --confirm-stop   --root DIR
dbictl workspace control --root DIR --id GUID --action ACTION.json
dbictl workspace share   --root DIR --id GUID --path DIR [--writable] --confirm-share
dbictl workspace shares  --root DIR --id GUID
dbictl workspace unshare --root DIR --id GUID --share-id GUID --confirm-unshare
dbictl workspace window  --root DIR --id GUID              DbiView window
dbictl workspace view    --root DIR --id GUID [--port N]   view in a local browser (loopback + token)
dbictl workspace viewer  --root DIR --id GUID [--console ...]   WindowsSandboxClient window
dbictl workspace desktop-logon --root DIR --id GUID [--report FILE] [--accept-unverified-part]   the VM logs on to its console by itself (real desktop).
                                                          --accept-unverified-part: log on also with a UserOOBE.dll that was not checked (the launcher adds it only during the check and on a PC that passed the check)
dbictl workspace reconcile --root DIR --dry-run | --confirm-delete-storage --expect-storages GUID,...|none
dbictl workspace shutdown --root DIR --confirm-stop        end an idle broker
```

If `--memory-mb` is larger than the memory of this PC (the larger of the installed amount and the amount that Windows sees), the request is refused with `memory_exceeds_host` and no broker is started.

Examples of requests for `workspace control`:

```json
{"cmd":"windows"}
{"cmd":"capture"}
{"cmd":"capture","hwnd":262256,"pid":4000}
```

The other requests are `click`, `move`, `drag`, `scroll` (coordinates), `type` (text), `key` (virtual key), `run` (program), `clipboard_get`, `clipboard_set` and `info`. The accepted fields are defined by `validate_action` in `src/native/runtime/workspace.cpp`. A `capture` of one window also works in a VM without a desktop.

**For development and experiments**

`image build`, `instance *`, `storage create-cms`, `container create-cms` and `orchestrate` are for development and for checks in the lab. The product path is `workspace`. `dbictl --help` lists everything.
