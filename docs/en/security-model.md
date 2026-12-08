English | [한국어](../security-model.md)

# Security model

The purpose of Wintainer is to keep the work of an AI away from the host OS and the user's data. This document describes the boundaries, the defaults, and what stays on the host.

> [!IMPORTANT]
> Wintainer is a trial. The boundaries below describe the design and what was checked on the development PC. There was no external security audit.

## Boundaries

```mermaid
flowchart LR
    subgraph Host["Host"]
        U["User files"]
        S["Shared folders<br/>(read-only by default)"]
        B["broker<br/>administrator rights"]
    end
    subgraph VM["VM (Hyper-V isolation)"]
        A["Programs the AI started"]
        AG["Guest agent"]
    end
    S -->|VSMB share| A
    B <-->|"Hyper-V socket<br/>fixed requests only"| AG
    A -.->|"blocked by default"| N["Network"]
```

| Boundary | How |
|---|---|
| Execution isolation | Programs run inside a Hyper-V VM. They are separate from the host kernel and the host processes |
| Files | The VM does not see the host file system. It sees only the folders and files that the user mounted with `-v`. The default is read-only |
| Network | By default there is no network device. Proxy mode sends only HTTPS to the allowed names and logs the connections |
| Control channel | Host and guest communicate only over a Hyper-V socket. The broker sends only fixed requests (capture, input, run, copy, share and so on) |
| Lifetime | A VM is used once and then thrown away. `stop` deletes the VM disk |

## Defaults

- **No network.** Traffic goes out only when you give `--network proxy --allow …`.
- **Shares are read-only.** The VM can write only with `:rw`. When you mount a file, a copy is mounted, not the original.
- **The window is optional.** AI control works without a window. The VM continues after the window is closed.
- **Trial consent.** On a Windows build that is not verified or is a trial, nothing starts without consent. Installing Wintainer counts as that consent. The first use reports this once and records it. `config trial off` withdraws it. The engine takes the consent flag (`--trial-unverified-build`) with every request.
  - Even with the consent, these are still asked separately: automatic disk deletion (`-AutoDelete on`), layer deletion (typing 'delete' for `cleanup -Execute`), network (`--network proxy --allow`), kernel debugger (`--kd`).
- **Automatic disk deletion is off.** The disk of a VM that a restart ended is not deleted before the user agrees.
- **Automatic layer cleanup is off until a person decides.** Wintainer asks once, after the first `run` that a person started in a console. Only on a PC where the answer was 'yes' does Wintainer clear the way by itself for a blocked Windows cumulative update (it deletes its own image when no VM runs).
  - 'yes' covers this Windows build and later Windows builds. From then on Wintainer deletes without asking again. The question says this.
  - '아니오', '아니요' and 'no' all count as no. With no answer the feature stays off, and Wintainer asks again the next time.
  - The answer is recorded together with the Windows build that the question named. `wintainer config autoclean on|off` changes it later.
  - [Platform support](../platform-support.md#누적-업데이트와-레이어) (Korean)

## Rights

- The launcher and the broker need administrator (High) rights. The VM and storage APIs of the Windows Sandbox platform require them.
- The broker checks the real token (SID, integrity level) of a named pipe connection. It does not trust the owner or the VM ID that a request states.
- The guest agent runs with SYSTEM rights inside the VM. The VM itself is the isolation boundary, and the design lets apps run without restrictions inside the VM. A program started with `exec` runs as SYSTEM too.
- The control helper (`GuestControl`) is put in a job object that limits its lifetime and resources.
- The MCP server (`wintainer-mcp.ps1`) has exactly the rights of the AI tool that starts it. See "MCP server" below.

## exec, cp, MCP server

This section describes how the features added on 2026-12-03 meet the boundaries above. These features are unit-tested and were checked in a lab VM (2026-12-03, Windows 26300.9974). In that check a program in the VM (SYSTEM) could not make a junction, a directory symbolic link or a file symbolic link in a folder mounted writable (tried with `mklink`; a hard link worked).

### exec

- `exec` is a request to run a program inside the VM. It is not a way to run a command on this PC.
- The program runs as the SYSTEM account inside the VM. It has no restrictions inside the VM, and the only ways out of the VM are the boundaries above (mounted folders, the allowed network).
- The input (stdin) of the program is empty. Keys typed on this PC do not go to the program.
- The output of the program is text that comes from inside the VM. Before the launcher prints this text on the administrator console, it removes control characters and escape sequences. An escape sequence can redraw the console screen or reach the clipboard.
- With `--json` the text is returned as it is, without removing anything. The caller that prints the text must filter it.
- If a start request gets no reply, the same request is asked again. Each request has a token, so the program is not started twice.
- A window program that is only started is released. Wintainer keeps none of its output.
- After `--timeout` the program and what it started are ended.
- The request file that holds the command line is removed when the call ends. A file left by a call that was cut off from outside is removed the next time a command runs.

### Input commands

- Text typed into a VM (`type`) or put on its clipboard (`clipboard set`) is not left in a file on this PC. The request file is removed after each call.
- The clipboard is the VM's. The clipboard of this PC is neither read nor changed.
- Text that comes from the VM (window titles, clipboard content) is printed on the console after control characters are removed, like the output of `exec`. With `--json` it is returned as it is.

### cp

- `cp` does not open a folder of this PC to the VM directly. Below the launcher folder (`<root>.launcher`) there are two transfer folders per VM, and only these two are shared with the VM while it runs.
  - Into the VM: shared read-only. What goes in is copied here, and the agent inside the VM takes it from here.
  - Out of the VM: shared writable. The agent inside the VM puts here what comes out. While the VM runs, the VM can write to this folder, as it can to a folder mounted with `:rw`.
- There are rules for the path on this PC.
  - It must be a full local path below a drive root. The letter of a network drive and a drive letter that `subst` gave to a folder are not used, because they would be another spelling of a protected folder.
  - A path that overlaps Wintainer's own work folder (root) or launcher folder is refused. This means a path that is one of these folders, holds one of them, or lies inside one of them.
  - A destination is also refused when it overlaps the Windows folder, ProgramData or the folder Wintainer runs from.
  - The rules look at the path Windows really uses: trailing dots and spaces are dropped and a short (8.3) name becomes the long one before the check. The protected folders and the path you give are also compared by their real place, with links followed.
  - A destination that goes through a junction or a symbolic link is refused. A junction or a symbolic link that is already inside the destination folder is not written through either (the copy stops when it meets one).
- When you copy out of a VM into an existing folder, the item is named after the last name of the VM path. It must be a real file or folder name. A VM path with a `.` or `..` part is refused, for copies in and out. This keeps the destination inside the folder that you named.
- Links (junctions, symbolic links) are neither copied nor followed in either direction. Links that are skipped when copying out of a VM are counted and reported.
- What comes out of a VM is received in these steps. The launcher runs with administrator rights, so it must never follow a link that the VM made to read or write another place on this PC.
  1. First it is moved out of the transfer folder that is shared with the VM. After the move the VM cannot reach the folders. A file the VM made a second name for (a hard link) can still be written to, but only the content that is received changes.
  2. It is copied to the destination entry by entry. A link stops the copy, whether it is in what came out or in the destination.
  3. Received files are plain files. Hidden and system marks that a VM set are not carried over. A file that is already there is replaced.
- A folder is never copied into itself.
- Only one `cp` at a time runs for one VM.
- When the launcher folder or a transfer folder below it is a link (junction, symbolic link) or is reached through one, nothing is written or deleted there. The launcher writes and deletes in these places with administrator rights.
- What remains: the transfer folder for what comes out has no size limit, so a program in the VM can fill the drive that folder is on. In the lab a program in a VM could not make a junction or a symbolic link in a shared folder with `mklink` (2026-12-03). Whether another way exists was not checked; if one does, a short gap remains between the checks above and the copy. A link in the destination is looked for once, right before the write, so a link that another program on this PC makes in between is not caught.

### MCP server

- The MCP server has exactly the rights of the AI tool that starts it. Wintainer needs administrator rights, so the AI tool must be started from an administrator terminal, and the server then runs with administrator rights too.
- So the tools that take a path of this PC (`vm_copy_to`, `vm_copy_from`, `vm_mount`, the mounts of `vm_run`) work only inside the folders named with `-AllowHostPath`. Separate several folders with `;`. The environment variable `WINTAINER_MCP_ALLOW_HOST_PATH` can also give them.
  - Without it, every path of this PC is refused.
  - A path that goes through a link is refused.
  - An entry that overlaps Windows, ProgramData, Program Files or the server's own folder is ignored (an entry that is one of these folders, holds one of them, or lies inside one of them). Drive roots and network paths are ignored too.
  - The meaning is one thing: nothing of this PC is opened to the AI except the folders that a person named.
- A named folder becomes a place that the AI can write to. The AI can take files from it into a VM and can put what it copied out of a VM into it. Name only work folders.
- The server only runs `wintainer.ps1` with `--json`. It does not depend on another MCP product.
- What a caller sends never becomes PowerShell code. Arguments go to the command line as data.
  - A `vm` value that could be read as an option or a path is refused (a value with a leading `-`, or a value that contains any of `\ / : * ? " < > |`).
  - `vm_path` must be a full path in the VM without `.` or `..` parts. `keys` takes letters, digits and `+` only. `window` takes HWND or HWND:PID only.
  - One call carries about 20000 characters of text at most.
- `vm_run` opens no window on this PC by default. It starts no new VM while `-MaxVms` (default 4) VMs already run.
- Each tool has a time limit. After it the server stops waiting and ends only the command line and the programs that it started on this PC. Whether the command line started a program is decided from the parent process number and the start time together. The process that holds the VM (the broker) and the processes that keep a VM's window or desktop are not ended. `vm_exec` also has a default time limit of 120 seconds for the program (at most 3600).

Risks remain even with these rules. Starting the AI tool as administrator elevates all of its tools, and text that comes from a VM reaches the model as it is. The list is in [Residual risks in Connecting AI tools (MCP)](mcp.md#residual-risks). Do not register this server in an AI tool that you do not want to run elevated.

How to register the server and the tool list are in [Connecting AI tools (MCP)](mcp.md).

## What stays on the host

| What | When it is made and when it is deleted |
|---|---|
| DBI layer (registered with CmService) | One per Windows build. Deleted only by `cleanup -Execute` |
| VM storage (writable disk) | One per VM. Deleted by `stop`. One that a restart left is cleaned up by the next start or by `cleanup` |
| Work folder (root) | Records, captures, copies of shared files, image cache. Deleted by `cleanup -All -Execute` |
| `cp` transfer folders | Two per VM below the launcher folder (`<root>.launcher`). They are made at the first `cp` for that VM and deleted, with the other file copies of that VM, after the VM has ended |
| Check records of this PC | `profiles.local\` and `contracts.local\` next to `dbictl.exe` in the package folder (written by `qualify`) |

Wintainer does not use the user's Windows Sandbox, its layers, templates and storage, or other Hyper-V VMs as its own resources, and it does not delete them. While the user's Sandbox runs, Wintainer postpones deletion, the check, the preparation of a new layer and the automatic cleanup.

### When the kernel debugger is on

While a VM started with `--kd` exists, the platform changes two host-wide values to wait without limit (0xFFFFFFFF). Details are in [Kernel debugger](../kernel-debugging.md#호스트-영향) (Korean).

## What Wintainer does not do

- It does not turn Windows features of the host on or off. It does not restart host services.
- It does not force the processes of the user's Sandbox or the platform services to end.
- It does not leave passwords or tokens in records or logs.
  - The VM logs on to the real desktop by itself. The password of the guest account does not leave the VM. The automatic logon value is kept as an LSA secret, not in the registry, and is deleted right after the logon. The password is changed again at once.
  - If the agent ends on the way, the next start sees the mark that was left and does the same cleanup.
  - Credentials for the viewer window (`viewer`) are passed in memory, only while they are needed.
- It does not make an interface that passes arbitrary commands or addresses of internal functions. The broker takes only fixed requests.

## Known limits

- After a share is removed (`unshare`), handles that are already open can still be used until they are closed. To cut the access for certain, stop the VM.
- Files that a program in the VM wrote into a shared folder stay on the host as they are. Use `:rw` only with folders that you can trust.
- Wintainer depends on undocumented platform interfaces, so a Windows update can change its behaviour. When the build or the configuration changes, Wintainer stops new starts until the PC is checked again. [Platform support](../platform-support.md) (Korean)
- The threat model and the default policies for shares and network are still being refined.
