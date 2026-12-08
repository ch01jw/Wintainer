English | [한국어](../recipes.md)

# Usage and recipes

A walk through everyday use, and examples of common setups. Every command and option is in [Commands](cli.md); connecting an AI tool is in [Connecting AI tools](mcp.md).

Run every command in an **administrator PowerShell**, after changing to the package folder (`tmp\dist\Wintainer-<time>`, or the folder where you unpacked a zip). In cmd.exe, `wintainer.cmd` in the same folder does the same work, as in `wintainer ps`. All options are in [Commands](cli.md).

## At a glance

| What you want | Command |
|---|---|
| Start a VM | `.\wintainer run --name report` |
| Start it without a window | `.\wintainer run --name report -d` |
| List the running VMs | `.\wintainer ps` (`-a` also lists stopped ones) |
| Put folders of this PC into the VM | `.\wintainer run --name report -v C:\data -v C:\results:rw` |
| Add a folder to a running VM | `.\wintainer mount report C:\more-data` |
| Run a program in the VM (you get its output and exit code) | `.\wintainer exec report cmd.exe /c dir` |
| Only show a program on the VM desktop | `.\wintainer exec -d report cmd.exe` |
| Copy a file or folder into a running VM | `.\wintainer cp C:\data\in.csv report:C:\Users\Public\in.csv` |
| Copy a file or folder out of a VM | `.\wintainer cp report:C:\Users\Public\out.csv C:\results` |
| A VM that shows one program only | `.\wintainer run --name code --program "C:\path\app.exe"` (New VM → "Program window" in the overview does the same) |
| Save the screen | `.\wintainer screenshot report -o screen.png` |
| List windows, click, type text, press keys | `.\wintainer windows report` / `click report 200 150` / `type report hello` / `key report ctrl+s` |
| Get the result as one line of JSON | `.\wintainer ps --json` |
| Connect an AI tool | The MCP server `wintainer-mcp.ps1`. [Connecting AI tools (MCP)](mcp.md) |
| Open the window of that VM | `.\wintainer view report` |
| See all VMs on one screen | `.\wintainer gui` |
| Make it the real desktop | `.\wintainer desktop report` |
| See the records | `.\wintainer logs report` / `.\wintainer inspect report` |
| Stop it | `.\wintainer stop report` |

`<VM>` is a name or the first characters (3 or more) of an ID. If you leave it out, the last VM started is used (not for `exec`, `type` and `cp`).

## 1. The first time

```powershell
.\wintainer run --name first     # trial consent is on with the install (turn it off: config trial off). The first time, this PC is checked and the layer is prepared (can take more than 10 minutes); after that, tens of seconds
```

After the VM has started, one question appears once. It asks whether Wintainer may clear the way by itself for a blocked Windows cumulative update. Answer 'yes' or 'no' (see 8 below).

## 2. Starting and stopping a VM

```powershell
.\wintainer run --name report -m 4g      # 4 GB of memory (the default). -d: no window
.\wintainer ps                           # name, ID, state, memory, network, mounts
.\wintainer stop report                  # stopping deletes the files inside the VM (the layer stays and is reused)
```

- A VM is used once and then thrown away. Save results that you want to keep in an `:rw` folder (see below), or copy them out with `cp` before you stop the VM.
- The real desktop (taskbar, Start menu) appears about one minute after `run`. The VM logs on by itself to make it, and the password does not leave the VM. This PC has one desktop, so the second and later VMs start with the app-window view. To start without a desktop from the beginning, use `--no-desktop`. To make `run` end only when the desktop is ready, use `--wait-desktop`.

## 3. Exchanging files

```powershell
.\wintainer run --name report -v C:\data -v C:\results:rw     # data is read-only; the VM can write to results
.\wintainer mount report C:\more-data:rw                      # add more to a running VM
.\wintainer cp C:\data\in.csv report:C:\Users\Public\in.csv   # copy in once, without mounting
.\wintainer cp report:C:\Users\Public\out.csv C:\results      # copy out of the VM (C:\results\out.csv)
```

- A mounted folder appears on the VM desktop under the same name. It also gets a drive letter inside the VM (Z:, Y:, X: … in the order of mounting). `run` and `mount` report the letter.
- The default is read-only. Files that the VM writes into an `:rw` folder appear on this PC at once.
- When you mount one file, a copy goes in, not the original.
- `cp` copies a file or a whole folder. If the receiving side is an existing folder, the item goes into it under its own name. Otherwise the path you wrote becomes the new name. A file that is already there is replaced.
  - Write the path on this PC as a full path below a drive root. A path that overlaps Wintainer's own work folder or launcher folder is refused. A destination is also refused when it overlaps Windows, ProgramData or the folder Wintainer runs from.
  - Links (junctions, symbolic links) are neither copied nor followed. If what comes out of a VM holds a link, it is not received.
  - All rules: [cp](cli.md#cp)

## 4. Using programs in a VM

```powershell
.\wintainer exec report cmd.exe /c dir C:\Users\Public       # console program: the output appears in this window, and the command ends with that program's exit code
.\wintainer exec report cmd.exe /c "dir Z:\ > Y:\list.txt"   # with the example of 3: Z: is data, Y: is results (:rw)
.\wintainer exec report "C:\Program Files\App\app.exe"       # window program: only started, its pid is reported (--wait waits until it ends)
.\wintainer exec -d report cmd.exe                           # do not wait; show a cmd window on the VM desktop
```

- A console program is waited for (like docker exec). Its standard output is shown line by line as it comes, and its standard error goes to stderr.
- A window (GUI) program is only started, as before. Wintainer keeps none of the output of a program that is only started. `-d` does not wait for a console program either and shows it on the VM desktop. This is what `exec` did before 2026-12-03.
- There are `-w DIR` (working folder), `--timeout SECONDS` (after that time the program and what it started are ended, and the exit code is 124) and `--encoding utf8` (for a program that writes UTF-8). [exec](cli.md#exec)
- The program runs as the SYSTEM account inside the VM, and its input (stdin) is empty. You cannot answer a program that waits for input.
- If a start request gets no reply, Wintainer asks again. The program is still not started twice.
- In a VM that was started by another version of Wintainer (a VM started before Wintainer was replaced), `exec` with output and `cp` stop with the message "This VM was started by another version and does not know this command. Stop it and run a new one." Stop that VM and run a new one.

The VM image has no apps such as Notepad or a browser. Mount the ones that are installed on this PC.

**One program only**: if you name a program when you start the VM, the window of that program appears instead of the desktop. If it is a program of this PC, its folder is mounted read-only and the program runs from there. Choosing "Program window" in New VM of the overview (`gui`) and picking the program with "Browse..." does the same.

```powershell
.\wintainer run --name code --program "$env:LOCALAPPDATA\Programs\Microsoft VS Code\Code.exe"   # the folder is mounted as Z: and Z:\Code.exe runs
.\wintainer run --name shell --program cmd.exe                                                  # a program inside the VM runs as it is (a Command Prompt window appears)
```

**Notepad**

```powershell
.\wintainer run --name memo --app notepad -d        # copies the Notepad of this PC to the VM desktop as '메모장' (Korean for Notepad; the name is the same in every language)
.\wintainer exec memo "C:\Users\Public\Desktop\메모장.exe"
```

**Coding with VS Code**

```powershell
.\wintainer run --name code --no-desktop -v "$env:LOCALAPPDATA\Programs\Microsoft VS Code" -v C:\my-project -d
.\wintainer exec code Z:\Code.exe Y:\                  # open the project folder (Y:) with VS Code (Z:)
```

**Browser (Edge)**: mount the Edge folder of this PC read-only, and send HTTPS only to the allowed sites.

```powershell
.\wintainer run --name web --no-desktop -v "C:\Program Files (x86)\Microsoft\Edge\Application" --network proxy --allow ko.wikipedia.org,upload.wikimedia.org -d
.\wintainer exec web Z:\msedge.exe --allow-run-as-system --do-not-de-elevate --no-first-run --user-data-dir=C:\edge-profile https://ko.wikipedia.org
```

- `--allow-run-as-system` and `--do-not-de-elevate` are required. Programs in the VM run as the SYSTEM account. Without these two switches Edge ends at once without a window.
- While a browser VM runs, the automatic Edge update of this PC may be postponed. It continues when the VM is stopped.

## 5. Seeing the screen

```powershell
.\wintainer screenshot report -o screen.png   # the screen of a real-desktop VM as a PNG
.\wintainer view report                       # the window of that VM. The VM and the AI work continue after it is closed
.\wintainer gui                               # overview: all running VMs; a double-click opens the window of that VM
.\wintainer desktop report                    # make this VM the real desktop (if another VM has it, stop that VM first)
```

A `--no-desktop` VM has no desktop. There `screenshot` draws the windows that are shown into one picture and saves it. To capture one window only, use `screenshot --window HWND` (see 6 below).

## 6. Control by an AI (window list, capture, click, input)

The actions that an AI tool uses are also available as commands. Coordinates are pixels of the picture taken with `screenshot` (the VM screen).

```powershell
.\wintainer windows report                            # window list: HWND, PID, title, class, position, size
.\wintainer click report 200 150                      # click. --right: right button, --double: twice
.\wintainer move report 200 150                       # only move the pointer
.\wintainer scroll report 400 300 -3                  # turn the wheel 3 notches down (a positive number is up)
.\wintainer drag report 100 100 300 200               # drag
.\wintainer type report hello                         # type text
.\wintainer key report ctrl+s                         # keys: enter, esc, tab, alt+f4, win+r, f5, up …
.\wintainer clipboard report set text to paste        # the VM's own clipboard (read it with get)
.\wintainer screenshot report --window 131178 -o window.png   # capture one window only
```

- With `--window HWND` (or `HWND:PID`; `windows` shows both) the action goes to that one window, not to the screen. This also works in a VM without a logged-on desktop.
- With `--json` the result is one line of JSON, which is easy for a script to read. [--json](cli.md#--json)
- Text typed into a VM or put on its clipboard is not left in a file on this PC. The request file is removed after each call.
- For AI tools there is a server that offers these commands as MCP tools. [Connecting AI tools (MCP)](mcp.md)

At a lower level, you pass one line of JSON to `dbictl workspace control`. `<root>` is in the `wintainer.json` of the package, and `<ID>` is the `id` (the full ID) in the output of `.\wintainer inspect report`.

```powershell
.\dbictl.exe workspace control --root <root> --id <ID> --action request.json
```

| Request (JSON) | What it does |
|---|---|
| `{"cmd":"windows"}` | Window list (hwnd, pid, title) |
| `{"cmd":"capture"}` | The whole screen as a PNG (a real-desktop VM) |
| `{"cmd":"capture","hwnd":131178,"pid":712}` | That window only as a PNG (also works in a VM without a desktop) |
| `{"cmd":"click","x":200,"y":150}` | Click at screen coordinates |
| `{"cmd":"click","x":497,"y":409,"frame_width":656,"frame_height":488,"hwnd":262256,"pid":3580}` | Click in that window, with coordinates of the window capture |
| `{"cmd":"type","text":"안녕하세요\n두 번째 줄","hwnd":131178,"pid":712}` | Type text into that window (Korean text and line breaks work) |
| `{"cmd":"key","vk":13,"down":true}` | Press a key (`down:false` releases it) |
| `{"cmd":"run","exe":"C:\\Windows\\System32\\cmd.exe /c dir"}` | Start a program |

The result is JSON too. For a capture, `result.reply.saved` holds the path of the PNG.

## 7. Network

```powershell
.\wintainer run --name web --network proxy --allow example.com,*.github.com -d
.\wintainer logs web -n 50            # log of allowed and refused connections (root\workspaces\<id>\egress.jsonl)
```

- By default a VM has no network. Proxy mode sends HTTPS (443) only to the allowed names. Every other connection is refused and logged.
- This is a trial feature.

## 8. After a Windows update, and cleanup

```powershell
.\wintainer qualify --trial                     # once after an update (run --trial also does this by itself when needed)
.\wintainer images                              # show the layers and folders Wintainer made on this PC (deletes nothing)
.\wintainer.ps1 cleanup -Execute -Trial         # delete layers of other builds and old layers (confirm by typing 'delete')
.\wintainer.ps1 cleanup -All -Execute -Trial    # delete everything (uninstall)
```

- Deleting is refused while any VM runs. Stop all VMs first.
- Deleting is also refused while Windows Sandbox runs, or while the platform prepares its template right after the PC started. Try again a few minutes later.
- The user's Windows Sandbox and its resources are not deleted.
- A Windows cumulative update can be blocked while a Wintainer image exists. After the first `run` that a person started in a console has ended, Wintainer asks once: may it delete its own image by itself to clear the way, when an update is blocked and no VM runs? (The next `run` prepares the image again.)
  - 'yes' means doing this on this Windows build and on later Windows builds. From then on Wintainer deletes without asking again.
  - '아니오', '아니요' and 'no' all count as no.
  - The answer is recorded together with the Windows build that the question named. If there is no answer, the next `run` asks again. Until someone decides, the feature is off and Wintainer only reports the block.
  - To change it later: `wintainer config autoclean on|off`. [Platform support](../platform-support.md#누적-업데이트와-레이어) (Korean)

## Example: four VMs, each with a different job

These commands made the picture above (you can change the names).

```powershell
.\wintainer run --name work --no-desktop -v "$env:LOCALAPPDATA\Programs\Microsoft VS Code" -v C:\my-project -d
.\wintainer run --name memo --no-desktop --app notepad -d -m 2g
.\wintainer run --name web --no-desktop -v "C:\Program Files (x86)\Microsoft\Edge\Application" --network proxy --allow ko.wikipedia.org,upload.wikimedia.org -d
.\wintainer run --name desktop -d                    # the real desktop is this one VM
.\wintainer exec work Z:\Code.exe Y:\
.\wintainer exec memo "C:\Users\Public\Desktop\메모장.exe"
.\wintainer exec web Z:\msedge.exe --allow-run-as-system --do-not-de-elevate --no-first-run --user-data-dir=C:\edge-profile https://ko.wikipedia.org
.\wintainer gui
```
