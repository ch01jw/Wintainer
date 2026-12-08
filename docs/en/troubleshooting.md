English | [한국어](../troubleshooting.md)

# Troubleshooting

For the detailed state, use `wintainer inspect <VM>` (JSON) and `wintainer logs <VM>`.

The messages below are quoted in English, as Wintainer prints them with `wintainer config language en`.

## A start is refused

| Message or code | Cause | Fix |
|---|---|---|
| `Run this in an administrator PowerShell` | The shell has no administrator rights | Run the command again in a PowerShell with administrator rights |
| `Wintainer is still a trial and needs the trial consent, but it ran without it` | The consent is off (`config trial off`) | `wintainer config trial on`, or add `--trial` to the command |
| New VM in the overview window fails after about 10 seconds | The window was opened while the consent was off | Close the window and open it again with `wintainer gui --trial`. Or run `wintainer config trial on` |
| `profile_stale`, `unsupported_host_profile` | Windows was updated, or the build has no profile | `wintainer run --trial` (it checks the PC by itself) or `wintainer qualify` |
| `file_identity_mismatch`, `environment_drift` | A servicing file or the configuration changed | The same as above |
| A restart is pending | An update waits for a restart | Restart the PC, then run the command |
| Windows Sandbox is running | The user's Sandbox uses the same platform. If the error window of a closed Sandbox is still open, Wintainer also treats Sandbox as running | Close Sandbox and that window, then run the command |

## The Windows Sandbox window closes with a message that the remote environment is being logged off

A Wintainer desktop VM is running. A PC has one logged-on desktop, so Sandbox cannot log on. (On Korean Windows the message is "원격 환경이 로그오프되고 있습니다".) Stop that VM (`wintainer stop <VM>`), close the error window, and open Sandbox again. Start a Wintainer VM that you want to use together with Sandbox as a program window (`run --program`). [Platform support](../platform-support.md#windows-sandbox와-같이-쓰기) (Korean)

## The first start takes a long time

The first time on this build, the check (`qualify`) and the layer preparation both run. This can take more than 10 minutes. After that the same layer is reused. The layer preparation has its own time budget of at most 1 hour, and the start of a VM at most 10 minutes.

## `screenshot` fails with `input_desktop_not_default`

The VM has no logged-on desktop (`--no-desktop`, `--program`, or another VM has the desktop). Since the 2026-11-17 version, `wintainer screenshot` draws the windows that are shown in such a VM into one picture and saves it. The error appears with an earlier version, or when you capture the whole screen directly with `dbictl`. Do one of these.

- Capture one window only (since the 2026-12-03 version): find the HWND of the window with `wintainer windows <VM>`, then run `wintainer screenshot <VM> --window <HWND> -o window.png`.
- Capture a named window: find the window with `dbictl workspace control --root <root> --id <ID> --action windows.json` (`{"cmd":"windows"}`) and capture it with `{"cmd":"capture","hwnd":…,"pid":…}`.
- Make the VM the desktop VM: stop the VM that has the desktop, then run `wintainer desktop <VM>`.

## The real desktop does not appear

- A PC has one desktop. If another VM has it, stop that VM.
- It takes about one minute after `run`.
- Look at `logon.error` in the desktop record that the launcher left (`<root>.launcher\desktop-*.json`).
  - After a failure with an uncertain result, such as `console_logon_logon_timeout`, that VM keeps the desktop place so that no other VM logs on (`claim_kept`). Run `wintainer desktop` for that VM again, or stop that VM.
  - `cleanup_incomplete: true` means that the automatic logon settings inside the VM were not all restored. Stop that VM and do not use it again.
- The record of a VM that was started before a PC restart is skipped at the next start. If the desktop is still blocked, look at the ended VMs with `wintainer.ps1 cleanup`.
- If the logon is refused at once with `viewer_initialization_failed` (Win32 1306), a Windows update changed `C:\Windows\System32\oobe\UserOOBE.dll` of this PC to a file that Wintainer does not know. The VM starts with the program-window view only. `run` and `qualify` say the reason. Change to a newer version of Wintainer that knows the file, then run `wintainer qualify` once. After a desktop check was recorded as failed, `run` alone does not try again.

## After a restart: disks of VMs that a restart ended are left

The message is "N disk(s) of VMs a restart or a crash ended are left." The PC restarted while a VM was running, and that VM cannot be started again.

```powershell
.\wintainer.ps1 cleanup                 # see what is left
.\wintainer.ps1 cleanup -Execute        # delete it (type 'delete')
.\wintainer.ps1 start -Trial -AutoDelete on   # from now on, let start delete such disks without asking
```

- If the VM was started with the kernel debugger, two host time-out values are left too. The same `cleanup -Execute` restores them. [Kernel debugger](../kernel-debugging.md#pc가-다시-시작됐을-때) (Korean)
- If the delete is refused with `storage_base_unexpected`, the version is older than the fix for this problem ([Changelog](../../CHANGELOG.md) (Korean), 2026-11-17). That version cannot delete the disk of a VM that was started after a PC restart. Change to a newer version and try again.

## A Windows cumulative update fails with 0x8000ffff

A cumulative update is not installed while this PC holds more than one container layer. `wintainer images` shows the number of layers and their owners.

```powershell
wintainer images            # see the number of layers
wintainer yield             # see the images that would be cleared
wintainer yield -Execute    # after a confirmation, clear all images of this work folder
```

After you installed the update and restarted, the next `run` prepares the image again. [Platform support](../platform-support.md#누적-업데이트와-레이어) (Korean)

Wintainer can also do this by itself. Answer 'yes' to the question that appears once after the first `run`, or turn it on with `wintainer config autoclean on`. Until a person decides, the feature is off and Wintainer only reports the block.

- The 'yes' of the question covers this Windows build and later Windows builds. From then on Wintainer deletes without asking again.
- '아니오', '아니요' and 'no' all count as no. The answer is recorded together with the Windows build that the question named.
- To change it later, use `wintainer config autoclean on|off`.

## A program does not start from a shared folder

A Node-based program such as VS Code cannot resolve a VSMB path (`\\?\VMSMB\…`) (`lstat 'C:\??'`). Run it through the drive letter that the share got, or through the link on the desktop (which points to the drive letter).

```powershell
wintainer run --name code -v "C:\Users\<me>\AppData\Local\Programs\Microsoft VS Code" -d
wintainer exec code "C:\Users\Public\Desktop\Microsoft VS Code\Code.exe"   # or "Z:\Code.exe"
```

For a window program such as VS Code, `exec` only starts it and reports its pid. To wait until it ends, add `--wait`.

## The browser does not appear

The Edge inside the VM image cannot be used, because its Store package registration is not finished. Mount the Edge installation folder of this PC read-only and run it from there.

```powershell
wintainer run --name web -v "C:\Program Files (x86)\Microsoft\Edge\Application" --network proxy --allow ko.wikipedia.org,upload.wikimedia.org -d
wintainer exec web Z:\msedge.exe --allow-run-as-system --do-not-de-elevate --no-first-run --user-data-dir=C:\edge-profile https://ko.wikipedia.org
```

- `exec` starts a program as the SYSTEM account inside the VM. Edge refuses to run as SYSTEM, so `--allow-run-as-system` is needed.
- An Edge that was started as administrator tries to start itself again with normal rights. A VM without a desktop has no Explorer to take that restart, so Edge just ends. That is why `--do-not-de-elevate` is added.
- Without the two switches, Edge makes no window and no profile and ends with exit code 0.
- Keep `--user-data-dir` on a path inside the VM. Do not mount the Edge user profile of this PC.
- While the folder is mounted, the automatic Edge update of this PC may be postponed (the share holds the folder). It continues when the VM is stopped.
- Addresses outside the allow list (`edge.microsoft.com`, `www.bing.com` and others) are refused and recorded in `egress.jsonl`.

## There is no Notepad

The VM image has no Notepad. Start the VM with `--app notepad`, or mount Notepad into a running VM with `wintainer mount <VM> --app notepad`.

## The first click in a new VM opens something else

Right after the logon, the desktop can show the Start menu or a notification. A `click` sent then lands on an item of that menu (for example File Explorer), not on the window below it (lab, 2026-12-03: a click at the centre of a console window opened File Explorer. The cause is an inference).

- Send `wintainer key <VM> esc` once before the click. After that, the same click activated the window, and `type` and `key enter` reached it.
- An AI tool should take a `screenshot` before it clicks.
- To send input to one window whatever has the focus, use `--window HWND`.

## `exec` shows no output

- **The VM was started by another version of Wintainer.** The message is `This VM was started by another version and does not know this command. Stop it and run a new one.` and the command stops. This happens with a VM that was started before Wintainer was replaced (updated). The `exec` that returns output and an exit code exists since the 2026-12-03 version. Move the files that you want to keep into an `:rw` folder, stop the VM (`wintainer stop <VM>`) and run a new one (`wintainer run ...`).
- **It is a window (GUI) program.** The message is `A window program: only started (pid …). To wait for it to end, add --wait.` It is normal that a window program is only started. The output of a program that is only started is not kept. To wait until it ends, add `--wait`.
- **You added `-d`.** `-d` does not wait and only shows the program on the VM desktop. Leave it out to get the output.
- **The characters are wrong.** By default the output is read in the console code page (`oem`). For a program that writes UTF-8, add `--encoding utf8`.
- **The beginning of the output is missing.** If the program writes more than about 4 MB faster than it is read, the oldest output that was not yet read is lost. The command says how many bytes were lost. For a large output, write it to a file inside the VM and copy the file out with `cp`.

## `exec` ends with 124, 125 or 127

Usually `exec` ends with the exit code of the program that it ran. The three codes below come from `exec` itself.

| Exit code | Cause | Fix |
|---|---|---|
| 124 | The time given with `--timeout` passed, and the program and what it started were ended | Give more time. Also check whether the program never ends because it shows a window or waits for input (input cannot be given) |
| 125 | The request did not reach the VM (the VM is stopped, the VM does not answer, and so on) | Read the message that came with it. Check with `wintainer ps` that the VM runs, then try again |
| 127 | The VM could not start the program (a wrong path, or a program that the VM does not have) | Read the Windows error in the message and check the path inside the VM. For a program of this PC, mount its folder and run it through that drive letter |

## `cp` is refused or reports links

| Message | Cause | Fix |
|---|---|---|
| `This PC has no such path` | The path of the file or folder to copy in is wrong | Check the path |
| `The folder to copy into does not exist on this PC` | When copying out, the receiving folder on this PC does not exist | Make the folder first |
| `This path is not used for cp (…): only a full local path of this PC works (for example C:\data\in.csv)` | The path on this PC is not a full local path (a network path, for example) | Use a full path that starts with a drive letter |
| `This path is not used for cp (…): a drive root is never used` | The path on this PC is a drive root (`C:\`) | Name a folder below it |
| `This path is not used for cp (…): only a path on a disk of this PC works (…)` | The path on this PC starts with the letter of a network drive or with a drive letter that `subst` gave to a folder. A drive letter that does not exist gives the same message | Give the real path of that folder (for example `C:\data\out`) |
| `A link where the copy lands stopped the copy: …` | A junction or a symbolic link is already inside the destination folder | Copy into a folder that holds no link |
| `This path is not used for cp (…): it overlaps a protected folder (…)` | The path on this PC overlaps Wintainer's work folder or launcher folder. For a destination, it also happens when the path overlaps Windows, ProgramData or the folder Wintainer runs from. "Overlaps" means a path that is one of these folders, holds one of them, or lies inside one of them | Use a work folder that does not overlap |
| `A path in the VM takes no . or .. part` | The VM path has a `.` or `..` part (for a copy in or out) | Write the full path without that part |
| `The last name of the VM path cannot name what is received (it must end in a file or folder name)` | You copy out into an existing folder, and the VM path ends in text that cannot be a name | Write the VM path up to a real file or folder name |
| `The place to receive it goes through a link (junction or symbolic link), which is not used` | A folder on the way to the destination on this PC is a junction or a symbolic link | Name the real folder the link points to |
| `The place to receive it is a link (not used)` | A link with the same name already exists at the destination on this PC | Receive it under another name or in another folder |
| `A folder of that name is in the way`, `A file of that name is in the way` | You receive a file, but a folder with that name exists (or the other way round) | Receive it under another name, or remove the existing item first |
| `Another cp of this VM has not finished` | Only one `cp` at a time runs for one VM | Try again after the earlier `cp` has ended |
| `This VM was started by another version and does not know this command. Stop it and run a new one.` (or `This VM's agent does not know this command`) | The VM was started by another version of Wintainer (a VM started before Wintainer was replaced) | Stop the VM and run a new one |
| `(N link(s) skipped)` at the end of the result | The copied folder held links (junctions, symbolic links). This is the number that the agent inside the VM skipped, and it usually appears when you copy out of a VM. It is not an error. Links are neither copied nor followed | If you need what a link points to, `cp` that real folder separately |
| `What the VM left holds a link, so it was not received.`, `What the VM left is a link, so it was not received.`, `A link stopped the copy` | What came out of the VM held a link. The check after the move out of the transfer folder, or the check during the copy to the destination, stopped it | Not receiving it is the correct behaviour. Try the `cp` again |
| `The copy in the VM did not finish (…)` | The path in the VM does not exist, the path itself is a link, a folder would be copied into itself, or the VM cannot read or write there | Read the Windows error and the path in the message |

A file that is already there is replaced without a question. Received files are plain files, and hidden and system marks that a VM set are not carried over.

In `<VM>:<path>`, the `<VM>` part must have two or more characters. One character is read as a drive letter of this PC (`C:\…`).

## Every MCP tool only answers with the administrator PowerShell message

The AI tool calls a tool such as `vm_list`, and only `Run this in an administrator PowerShell` comes back (or `관리자 PowerShell에서 실행하세요` if the server was started with `WINTAINER_LANG=ko`). The AI tool was started without administrator rights. The MCP server has exactly the rights of the tool that starts it, and Wintainer needs administrator rights. End the AI tool and start it again **from an administrator terminal**. [Connecting AI tools (MCP)](mcp.md)

## An MCP tool refuses a path of this PC

`vm_copy_to`, `vm_copy_from`, `vm_mount` and the mounts of `vm_run` take only paths inside the folders that were named with `-AllowHostPath` when the server was registered.

| Cause | Fix |
|---|---|
| The server was registered without `-AllowHostPath`. Then every path of this PC is refused | Add a folder at the end of the registered arguments, as in `-AllowHostPath C:\work`, and start the AI tool again. Separate several folders with `;`. The environment variable `WINTAINER_MCP_ALLOW_HOST_PATH` can also give them |
| `-AllowHostPath` names a drive root (`C:\`) or a network path. Such a value is ignored | Write the full path of a folder (for example `C:\work`) |
| `-AllowHostPath` names a folder that overlaps Windows, ProgramData, Program Files or the server's own folder (a folder that is one of them, holds one of them, or lies inside one of them). Such a value is ignored too | Name a separate work folder |
| The path is outside the named folders | Move the file into such a folder, or add its folder to `-AllowHostPath` |
| The path goes through a link (junction, symbolic link) | Use the real path that does not go through a link |

This rule is intended. The server runs with administrator rights, so nothing of this PC is opened to the AI except the folders that a person named. [Security model](security-model.md#mcp-server)

## An MCP tool refuses a value or does not end in time

The messages of the MCP server itself are in English.

| Message | Cause | Fix |
|---|---|---|
| `vm must be a VM name or the start of an ID as vm_list shows them …` | The `vm` value could be read as an option or a path. It has a leading `-` or contains one of `\ / : * ? " < > \|` | Use the name or the start of the ID that `vm_list` shows |
| `vm_path must be a full path in the VM …`, `vm_path must not contain . or .. parts` | `vm_path` is not a full path in the VM, or it has a `.` or `..` part | Use a full path in the VM, such as `C:\Users\Public\in.csv` |
| `keys is one key or keys joined by + (letters and digits only) …` | `keys` contains something other than letters, digits and `+` | Write it like `ctrl+s` or `enter` |
| `window must be HWND or HWND:PID from vm_windows` | `window` is not a number (HWND or HWND:PID) | Use a value that `vm_windows` shows |
| `N VM(s) already run and this server starts no more than M (-MaxVms). Stop one first.` | The number of running VMs reached `-MaxVms` (default 4) | Stop a VM. If you need more, add `-MaxVms N` to the arguments that register the server |
| `This call carries too much text for one request (about 20000 characters at most). Send it in parts.` | One call carried too much text | Send it in parts |
| `The command line did not end within N s and was ended in the middle of its work, …` | The time limit of the tool passed, and the server stopped waiting and ended the command line. The server does not stop the VM. It is not known whether the request was carried out, and the work that was begun (a VM being started, a program in the VM, a copy) may still be under way | Check the state with `vm_list`, then try again |

The time limits are listed in [Connecting AI tools (MCP)](mcp.md#time-limits).

## SmartScreen warns about a downloaded zip

The programs are not code-signed. So Windows SmartScreen may warn when you unpack a downloaded zip and run the programs. Do one of these.

- Unblock the zip in its Properties window before you unpack it. To check that you received the right zip, compare the `.zip.sha256` file next to it with the result of `Get-FileHash <zip> -Algorithm SHA256`.
- Build from source. [Getting started](getting-started.md)

Unpack the zip to a folder of your own. Do not unpack it under Program Files or Windows.

## The test `owned_workspace_and_real_ipc` fails (ctest)

If another Wintainer VM runs, its broker holds the window place and the test fails. Stop the VM and run the test again.

## A kernel debug VM does not stop

A VM that is stopped in the debugger takes a few minutes. If it waits at the `kd` prompt, continue it with `g` first, then wait. A forced stop can leave the wait-without-limit values on the host. [Kernel debugger](../kernel-debugging.md#호스트-영향) (Korean)

## Reporting an issue

In the [bug report form](../../.github/ISSUE_TEMPLATE/bug_report.md) (Korean), give the Windows build (`winver`), the build information from `manifest.json` in the package, the command that you ran and its output, and the result of `wintainer inspect`. Hide user names and paths if they show.
