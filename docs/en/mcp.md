English | [한국어](../mcp.md)

# Connecting AI tools (MCP)

`wintainer-mcp.ps1` is a stdio MCP server. When it is registered in an AI tool that uses MCP (Model Context Protocol), that tool can start Wintainer VMs, run programs in them, see the screen, click and type, and copy files in and out.

> [!NOTE]
> This feature was added on 2026-12-03. It is unit-tested (`launcher-mcp-offline-tests`) and was checked in a lab VM with a scripted client (the list, `vm_exec`, a screenshot, copies, refusals). On 2026-12-08 a real AI tool (Claude Code 2.1.339) was connected to the server with a stand-in in place of the command line: it listed the 17 tools, called 11 of them, read the text in the returned screenshot and got the refusal for a path outside `-AllowHostPath`. Later that day Claude Code drove a real VM through the server in a lab: it started a VM and waited for the desktop, ran programs, looked at screenshots (the first one showed the Start menu over the console window, so it pressed Esc and looked again), clicked, typed a command and pressed Enter, copied the file that command made out to the allowed folder, got the refusal for a path outside `-AllowHostPath`, and stopped the VM. In that test the AI tool ran on another machine than the server, and a small relay joined it to the server's standard input and output. Other MCP clients have not been tried.

> [!WARNING]
> This server works only in an AI tool that was started with administrator rights. All tools of that AI tool then run with administrator rights. Read [Residual risks](#residual-risks) before you register it. Do not register this server in an AI tool that you do not want to run elevated.

## What it is

- The AI tool talks to this server over standard input and output (stdio).
- The server runs the `wintainer.ps1` next to it with `--json` and returns the result. That is all it does. It does not depend on another MCP product.
- The package folder has `wintainer-mcp.ps1` and `wintainer-mcp.cmd`. In the development tree the file is `scripts\wintainer-mcp.ps1`.

## Registering

Write this in the MCP server settings of the AI tool.

| Item | Value |
|---|---|
| Command | `powershell.exe` |
| Arguments | `-NoProfile -ExecutionPolicy Bypass -File <folder>\wintainer-mcp.ps1 -AllowHostPath C:\work` |

`<folder>` is the folder that holds `wintainer-mcp.ps1` (the package folder). `C:\work` is a folder of this PC that you open to the AI ([below](#paths-of-this-pc--allowhostpath)).

With Claude Code, for example, you register it like this.

```powershell
claude mcp add wintainer '--' powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\path\to\wintainer-mcp.ps1 -AllowHostPath C:\work
```

Keep the quotes around `--`. PowerShell drops a bare `--` when `claude` is a script, as it is after an npm install, and the command then fails with `unknown option '-NoProfile'`. With the quotes it works for both kinds of install (checked with Claude Code 2.1.339 on 2026-12-08).

This is one example. Other MCP clients take the same command and arguments in their own settings.

### Server options

| Option | Meaning |
|---|---|
| `-AllowHostPath folder[;folder...]` | Folders of this PC that are opened to the AI. Without it every path of this PC is refused. [Below](#paths-of-this-pc--allowhostpath) |
| `-AllowKeptRemove` | Offers the tool `vm_remove`, which deletes a kept VM together with its disk. Without this option the server has no such tool and a kept VM is deleted by a person (`wintainer rm <NAME>`) |
| `-MaxVms N` | `vm_run` and `vm_start` start no VM while N VMs already run. The default is 4 (1 to 64). Each VM takes memory of this PC |
| `-MaxMemoryGb N` | The most memory (in GB) that `vm_run` gives one VM. The default is 128 (1 to 128). With a value below 4, a VM that names no memory of its own gets this much instead of 4 GB |
| `-MaxOutputChars N` | The largest number of characters that `vm_exec` returns for standard output and for standard error, each. The default is 60000. The middle is cut out of longer output |
| `-ExecDefaultSeconds N` | The time (in seconds) that `vm_exec` gives a program when the caller names none. The default is 120 |
| `-ExecMaxSeconds N` | The longest time (in seconds) that a caller may ask `vm_exec` for. The default is 3600 (up to 86400) |
| `-RunLimitSeconds N` and the like | The time limit of each tool, in seconds. See [the table below](#time-limits) |

The person who registers the server sets these limits. The AI tool cannot change them; it reads the current values in the tool descriptions and in the server's instructions. An example:

```powershell
claude mcp add wintainer '--' powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\path\to\wintainer-mcp.ps1 -AllowHostPath C:\work -MaxVms 2 -MaxMemoryGb 8 -ExecMaxSeconds 600 -RunLimitSeconds 1800
```

## Administrator rights

**Start the AI tool from an administrator terminal.**

- Wintainer itself needs administrator rights.
- The server has exactly the rights of the tool that starts it. The server does not raise its own rights.
- In a tool that was started without administrator rights, every tool call only answers with the command line's own message ("Run this in an administrator PowerShell").
- Starting the AI tool as administrator elevates all of its tools, not only this server ([Residual risks](#residual-risks)).

## Paths of this PC: -AllowHostPath

The tools that take a path of this PC work only inside the folders named with `-AllowHostPath`.

- These tools are `vm_copy_to`, `vm_copy_from`, `vm_mount` and the mounts of `vm_run`.
- Without `-AllowHostPath`, these tools refuse every path of this PC.
- A path outside the named folders is refused.
- A path that goes through a link (junction, symbolic link) is refused.
- Separate several folders with `;`. The environment variable `WINTAINER_MCP_ALLOW_HOST_PATH` can also give them.
- Write each folder as a full path. A drive root (`C:\`) or a network path is not accepted and is ignored.
- An entry that overlaps Windows, ProgramData, Program Files or the server's own folder is ignored too. This means an entry that is one of these folders, holds one of them, or lies inside one of them.

```text
-AllowHostPath C:\work
-AllowHostPath C:\work;D:\data
```

When you type the value directly in PowerShell (as with `claude mcp add` above), put a value that contains `;` in quotes: `-AllowHostPath "C:\work;D:\data"`.

The reason: the server runs with administrator rights. So nothing of this PC is opened to the AI except the folders that a person named. The place where the AI works is the VM.

A named folder becomes a place that the AI can write to. The AI can take files from it into a VM and can put what it copied out of a VM into it. Name only work folders.

## Tools

There are 18 tools, and 19 when the server is started with `-AllowKeptRemove`. Each one has a `wintainer` command that does the same work ([Commands](cli.md)).

| Tool | What it does | Same command |
|---|---|---|
| `vm_list` | Lists the VMs | `ps` |
| `vm_run` | Starts a new VM. By default it opens no window on this PC. It starts no VM while `-MaxVms` VMs already run. It answers as soon as the VM runs, and `desktop` in the answer tells the state of the desktop ([below](#the-answer-of-vm_run-and-the-desktop)) | `run` |
| `vm_start` | Starts a kept VM again: one that `vm_run` made with `keep: true` and that has stopped. It runs on its own disk. It takes the arguments of `vm_run` except `keep`, and answers the same way | `start` |
| `vm_stop` | Stops a VM. Everything inside the VM is discarded, unless it is a kept VM: that one is shut down and keeps its disk | `stop` |
| `vm_remove` | Only with `-AllowKeptRemove`. Deletes a stopped kept VM together with its disk. A name that is not a kept VM's is refused | `rm` |
| `vm_exec` | Runs a program inside a VM and returns its exit code and output. The default time limit is 120 seconds (at most 3600; server options change both) | `exec` |
| `vm_screenshot` | Captures the VM screen (or one window) and returns it as an image | `screenshot` |
| `vm_windows` | Window list (HWND, PID, title, class, position, size) | `windows` |
| `vm_click` | Click | `click` |
| `vm_move` | Moves the pointer | `move` |
| `vm_scroll` | Turns the wheel | `scroll` |
| `vm_drag` | Drag | `drag` |
| `vm_type` | Types text | `type` |
| `vm_key` | One key or a combination (`enter`, `ctrl+s`, `alt+f4` …). `win+l` is refused | `key` |
| `vm_clipboard_get` | Reads the VM's own clipboard | `clipboard get` |
| `vm_clipboard_set` | Puts text on the VM's own clipboard | `clipboard set` |
| `vm_copy_to` | Copies a file or folder of this PC into the VM. Only paths inside the allowed folders | `cp` |
| `vm_copy_from` | Copies a file or folder of the VM out to this PC. Only paths inside the allowed folders | `cp` |
| `vm_mount` | Mounts a folder or file of this PC into a running VM. Only paths inside the allowed folders | `mount` |

## Value checks

What a caller (the model) sends never becomes PowerShell code. The script that the server runs is always the same text. The values go to it as data and become arguments of the command line. In addition, these checks are made.

| Value | Rule |
|---|---|
| `vm` | A VM name or the start of an ID. A value that could be read as an option or a path is refused: a value with a leading `-`, or a value that contains any of `\ / : * ? " < > \|`. At most 64 characters |
| `vm_path` | A full path in the VM (for example `C:\Users\Public\in.csv`). A path with a `.` or `..` part is refused |
| `name` (`vm_run`) | The name of the new VM. The same rule as `vm` |
| `name` (`vm_run` with `keep: true`, `vm_start`, `vm_remove`) | The name of a kept VM: 1 to 32 characters of `a-z`, `0-9`, `-` and `_`, starting with a letter or a digit |
| `network_allow` (`vm_run`) | Host names (`github.com`, `*.example.org`, optionally followed by `:port`) |
| `cwd` (`vm_exec`) | A full path in the VM |
| `vm` of the clipboard tools | A VM named `get` or `set` is refused, because the command line cannot tell it from the action. Use the start of its ID |
| `keys` | Letters, digits and `+` only |
| `window` | HWND or HWND:PID (digits) |
| A path of this PC | A full path inside a folder named with `-AllowHostPath`. A path through a link is refused |

One call carries about 20000 characters of text at most. A longer call is answered with a request to send the text in parts.

## Time limits

Each tool has a time limit. After that time the server stops waiting and ends the command line and the programs it started on this PC. The process that holds the VM (the broker) and the VM's windows are not ended. The server never stops a VM because of a time limit. The command line is ended in the middle of its work, so it is not known whether its request was carried out. Work that had begun on the VM side (a VM being started, a program in the VM, a copy) may still be under way, so check the state with `vm_list` before you try again.

| Tool | How long the server waits (default) | Server option that changes it |
|---|---|---|
| `vm_run`, `vm_start` | 2 hours (7200 seconds). The first start on a PC prepares an image and takes long | `-RunLimitSeconds` (60 to 86400) |
| `vm_copy_to`, `vm_copy_from` | 1 hour (3600 seconds) | `-CopyLimitSeconds` (30 to 86400) |
| `vm_exec` | The time limit of the program (`timeout_seconds`, default 120 seconds) plus 3 minutes | `-ExecDefaultSeconds`, `-ExecMaxSeconds` (1 to 86400) |
| `vm_stop`, `vm_remove` | 15 minutes (900 seconds) | `-StopLimitSeconds` (30 to 86400) |
| `vm_screenshot` | 5 minutes (300 seconds) | `-ScreenshotLimitSeconds` (10 to 86400) |
| `vm_mount` | 5 minutes (300 seconds) | `-MountLimitSeconds` (10 to 86400) |
| The other tools (`vm_list`, `vm_windows`, the click, input and clipboard tools) | 2 minutes (120 seconds) | `-ToolLimitSeconds` (5 to 86400) |

When `-ExecDefaultSeconds` is more than `-ExecMaxSeconds`, the value of `-ExecMaxSeconds` is used for both.

Sometimes the command line has ended, but a program that it left running (a helper of the VM) still holds its output pipe. The server does not wait for that program: it answers with what the command line wrote (2026-12-08).

## The answer of vm_run and the desktop

When the client requests progress, `vm_run` and `vm_start` first acknowledge that they are checking the request. On first use or after a Windows update, compatibility checks can take 15 minutes or more. A temporary VM closes automatically before the requested VM starts.

During the desktop check, progress messages report elapsed time about every 30 seconds. For example, `00:30 / 12:00` means 30 seconds have elapsed in a 12-minute observation period. The final start result arrives separately. Progress messages require a client-supplied `_meta.progressToken`. Other calls on the same connection wait for the current request to finish.

The VM makes the real desktop by logging on by itself after it has started, which takes up to about one minute. `desktop` in the answer tells its state.

The server gives every VM a screen of 1280x800 unless `resolution` names another size (the VM's own screen is 640x480, too small to work in). The size is set after the logon, so with a size `vm_run` and `vm_start` answer when the desktop is ready and the screen has its size. Only without a size would `vm_run` answer as soon as the VM runs; the command line does that (`run` without `--resolution`).

| `desktop` | Meaning |
|---|---|
| `ready` | The desktop is ready |
| `preparing` | The logon is under way. Until it is done, `vm_screenshot` returns a picture with the shown windows drawn together, and says so |
| `skipped` | The logon was not tried (another VM holds the desktop of this PC, or the user's Windows Sandbox runs). `desktop_reason` gives the reason |
| `unavailable` | The desktop cannot be used on this Windows build (the result of the check) |
| `failed` | The logon did not make the desktop |
| `none` | No desktop was asked for (`desktop: false`) |

`wait_desktop: true` asks for the answer only when the desktop is ready (`run --wait-desktop` on the command line). Because of the default size the server's answer already waits for the desktop.

## Good to know

- A program that `vm_exec` runs is run as the SYSTEM account inside the VM. Its input (stdin) is empty. A console program is waited for, and a window program is only started ([exec](cli.md#exec)).
- Without a time limit of its own, `vm_exec` uses 120 seconds. The longest limit is 3600 seconds (server options change both values). After the limit the program and what it started are ended.
- Control characters (escape sequences and the like) and characters that reorder text are taken out of the program output and error text that `vm_exec` returns. In values returned as JSON (window titles, the clipboard) such characters are written as `\uXXXX`.
- `vm_run` starts no new VM when the running VMs cannot be counted (`-MaxVms`).
- `vm_run` opens no window on this PC by default. A person who wants to look opens one with `wintainer view <VM>` or `wintainer gui`.
- Coordinates are pixels of the image that `vm_screenshot` returned.
- The VM image has no apps such as Notepad or a browser. To use a program of this PC in a VM, its folder must be inside an allowed folder (`vm_mount`, `vm_copy_to`).
- Messages for the AI tool are in English by default. If the server process has the environment variable `WINTAINER_LANG=ko`, they are in Korean.
- In a VM that was started by another version of Wintainer, `vm_exec` and the copy tools answer "This VM was started by another version and does not know this command. Stop it and run a new one." Stop that VM and run a new one.

## Residual risks

These risks are not removed by the rules above. Read them before you register the server.

- **The administrator rights are not only this server's.** Starting the AI tool as administrator elevates all of its tools.
- **Everything that comes from a VM is untrusted text.** The content of program output, window titles, the clipboard and screenshots reaches the model (only control characters are taken out). Text in them may try to steer the model.
- **The tools act on every VM of this work folder.** Not only on the VMs this server started: a VM a person started by hand is stopped by `vm_stop` too (what was in it is gone), and is a target of `vm_exec` and the copy tools. A kept VM a person made can be started with `vm_start` and changed from inside. With `-AllowKeptRemove` the model can also delete any kept VM of the work folder, and a deleted disk cannot be brought back.
- **The model opens the network.** With `network_allow` of `vm_run`, the VM can open HTTPS to the hosts that the model names.
- **Folders given with `-AllowHostPath` are writable by the model.** The model also decides whether such a folder is mounted writable into a VM. Files received from a VM carry no Mark of the Web.
- **Link checks are made at one moment.** A link that is made or changed after the check is not seen.
- **Tool calls have side effects on this PC.** The first `vm_run` prepares a container layer and writes the consent record.
- **Messages may show paths of this PC.** Paths in errors and notices reach the model.

Do not register this server in an AI tool that you do not want to run elevated.

## If something goes wrong

- Every tool only answers with the administrator PowerShell message → start the AI tool again from an administrator terminal.
- A path of this PC is refused → check that you named the folder with `-AllowHostPath` when you registered the server, and that the path does not go through a link.
- A value is refused or a call does not end in time → see the table in [Troubleshooting](troubleshooting.md#an-mcp-tool-refuses-a-value-or-does-not-end-in-time).

More details are in [Troubleshooting](troubleshooting.md#every-mcp-tool-only-answers-with-the-administrator-powershell-message) and in the [Security model](security-model.md#mcp-server).
