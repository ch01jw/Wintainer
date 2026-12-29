<div align="center">

<img src="docs/images/logo.png" alt="Wintainer logo" width="96">

# Wintainer

Disposable Windows 11 VMs for AI agents, booted from the Windows already on your PC.

**English** · [한국어](README.ko.md)

<img src="docs/images/hero.png" alt="A terminal running wintainer commands next to the VM they control: a Windows 11 desktop with the Start menu open" width="920">

</div>

Wintainer starts a clean Windows 11 VM with one command. The VM boots from the Windows files already on your PC, the same way Windows Sandbox does, so there is no ISO to download and nothing to install. An AI agent or a script then drives it from the command line or over MCP: it takes screenshots, clicks, types, runs programs and copies files. When you stop the VM, its disk is deleted.

Wintainer is experimental and has only been tested on one PC. Read [Limitations](#limitations) before you depend on it.

## Features

- Boots from the Windows you already have. No ISO, no image to build.
- A VM starts in 20 to 60 seconds and is deleted when you stop it.
- Screenshots, mouse, keyboard and clipboard work without opening a window.
- `exec` returns stdout, stderr and the exit code. `cp` copies files in and out.
- An MCP server with 17 tools, for Claude Code and other MCP clients.
- Several VMs at once, each with its own name, memory size and screen resolution.
- A VM has no network and sees none of your files until you allow it. Folders are mounted read-only by default.
- Docker-style commands (`run`, `ps`, `exec`, `cp`, `stop`, `logs`), with `--json` output for scripts.

## Usage

<p align="center"><img src="docs/images/demo-loop.gif" alt="Eight steps on one VM: a screenshot, a program run with its output and exit code, starting a console, listing the windows, a click, typing, a screenshot of one window, and reading the result back" width="920"></p>

The frames above are real output and screenshots from one VM. An agent usually repeats the same steps: take a screenshot, decide, click or type, check the result. Each step is one command, and with `--json` every answer is one line of JSON.

```powershell
wintainer run --name agent                 # start a VM
wintainer exec agent cmd.exe /c ver        # run a program and get its output
wintainer screenshot agent -o screen.png
wintainer click agent 320 240
wintainer type agent hello
wintainer cp C:\work\in.csv agent:C:\Users\Public\in.csv
wintainer stop agent                       # delete the VM and its disk
```

A VM is thrown away when it stops. To keep what you installed in one, make it a kept VM:

```powershell
wintainer run --keep --name dev            # a VM whose disk stays when it stops
wintainer stop dev                         # shut it down; the disk stays
wintainer start dev                        # the same VM again, with what you installed
wintainer rm dev                           # delete it together with its disk
```

Some other things you will probably want:

```powershell
wintainer run --name work -v C:\data -v C:\results:rw          # mount folders (read-only unless :rw)
wintainer run --name big -m 8g --resolution 1920x1080          # memory and screen size
wintainer run --name web --network proxy --allow github.com    # HTTPS to the listed hosts only (trial feature)
wintainer view work                                            # watch one VM in a window
wintainer gui                                                  # all VMs in one window

# a VM that shows one program of this PC
wintainer run --name code --program "$env:LOCALAPPDATA\Programs\Microsoft VS Code\Code.exe"
```

<p align="center"><img src="docs/images/overview-three-vms.png" alt="Three VM tiles of the overview window: coding in VS Code, Wikipedia in Edge, and a full desktop" width="920"></p>

<p align="center"><sub>Three VMs in the overview window (<code>wintainer gui</code>): VS Code, Edge limited to allowed sites, and a full Windows desktop.</sub></p>

Closing a window does not stop the VM or whatever the agent is doing in it. All commands are in [Commands](docs/en/cli.md), and [Usage and recipes](docs/en/recipes.md) has worked examples with VS Code, a browser and four VMs.

## MCP

`wintainer-mcp.ps1` is a stdio MCP server. Register it with your AI tool. For Claude Code:

```powershell
claude mcp add wintainer '--' powershell.exe -NoProfile -ExecutionPolicy Bypass `
    -File C:\path\to\wintainer-mcp.ps1 -AllowHostPath C:\work
```

Keep the quotes around `--`. PowerShell drops a bare `--` when `claude` is a script, as it is after an npm install, and the command then fails with `unknown option '-NoProfile'`.

<details>
<summary>JSON configuration for other clients</summary>

```json
{
  "mcpServers": {
    "wintainer": {
      "command": "powershell.exe",
      "args": ["-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "C:\\path\\to\\wintainer-mcp.ps1", "-AllowHostPath", "C:\\work"]
    }
  }
}
```

</details>

The tools mirror the command line: `vm_run`, `vm_start`, `vm_stop`, `vm_list`, `vm_exec`, `vm_screenshot`, `vm_windows`, `vm_click`, `vm_move`, `vm_scroll`, `vm_drag`, `vm_type`, `vm_key`, `vm_clipboard_get`, `vm_clipboard_set`, `vm_copy_to`, `vm_copy_from` and `vm_mount`. `vm_run` with `keep: true` makes a kept VM and `vm_start` runs it again. Deleting a kept VM (`vm_remove`) is offered only when the server is started with `-AllowKeptRemove`.

Before you register it:

- Wintainer needs administrator rights, so the AI tool has to be started from an administrator terminal. The server has the same rights as the tool that starts it.
- Files move only inside the folders you pass with `-AllowHostPath`.
- The number of VMs, the memory per VM and the time limit of each tool are server options.
- Text that comes back from a VM (program output, window titles, the screen) can try to steer the model. [Connecting AI tools](docs/en/mcp.md) covers this and the other residual risks.

## How it works

Windows Sandbox does not carry a second copy of Windows. It builds a thin layer that points at the system files of the host (a dynamic base image, or DBI — the name you see in Wintainer's own scripts, such as `build-dbi.ps1`) and boots a VM from that. Wintainer uses the same Windows components to build one such layer per Windows build, and then starts as many VMs on it as you ask for. The VMs share the layer read-only. Each one keeps what it writes on a disk of its own, and `stop` deletes that disk.

A small agent inside each VM talks to the host over a Hyper-V socket, so screenshots, input, `exec` and `cp` work even when the VM has no network. On the host, `wintainer` and the MCP server go through a broker process, which talks to the Windows Sandbox platform and to the agents.

[Architecture](docs/architecture.md) (Korean) has the details.

## Security

Programs run only inside a VM that Hyper-V isolates. By default the VM has no network and cannot see any file of the host, and the folders you mount are read-only unless you say otherwise. The host and the VM exchange a fixed set of requests (capture, input, run, copy). `cp` does not follow or accept junctions and symbolic links. Inside the VM programs run as SYSTEM, because the VM itself is the boundary.

Wintainer has had no external security audit. The [security model](docs/en/security-model.md) describes the boundaries and what stays on the host. Please report vulnerabilities the way [SECURITY.md](SECURITY.md) describes, not in a public issue.

## Building from source

There is no release to download yet, so you build Wintainer yourself. You need Visual Studio 2022 or Build Tools with the "Desktop development with C++" workload.

```powershell
git clone https://github.com/ch01jw/Wintainer.git
cd Wintainer
.\scripts\build-dbi.ps1                # build and run the tests
.\scripts\package-wintainer.ps1        # writes a runnable package to tmp\dist\Wintainer-<time>
```

Then run `.\wintainer` from the package folder, in an administrator PowerShell. The PC needs Windows 11 Pro or Enterprise with the Windows Sandbox feature turned on. The first `run` takes 10 minutes or more, because Wintainer prepares its base layer. [Getting started](docs/en/getting-started.md) has every step.

The package script stops when `DbiBoot.exe` does not match the pinned hash, usually because the MSVC version is different. On a PC that has never run Wintainer, pass `-NewLayer` to go on. [Development](docs/development.md) (Korean) explains why.

## Limitations

- Wintainer uses undocumented interfaces of the Windows Sandbox platform (CmService), and a Windows update can change them. So far it has been tested on one PC and a nested VM on that PC, with Windows 11 builds 26200.9711 and 26300.9974. When the Windows build changes, Wintainer checks the PC again before it starts another VM.
- While the Wintainer image exists, a Windows cumulative update can fail with error 0x8000ffff, because Windows gives up when the PC holds more than one container layer. `wintainer yield -Execute` removes the image so that the update installs, and the next `run` prepares it again. After the first `run`, Wintainer asks once whether it may do this by itself. See [Platform support](docs/en/platform-support.md).
- A kept VM belongs to the Wintainer image it was made on. While a kept VM exists, `yield` cannot remove that image, so a blocked cumulative update stays blocked until the kept VMs are deleted with `wintainer rm`. After a Windows update that changes the build, a kept VM made before it does not start. Keep nothing in a kept VM that you cannot install again.
- Only one VM at a time can have the full desktop with the Start menu and taskbar. The other VMs show program windows.
- A VM has no apps, not even Notepad. Mount a program folder of the PC, or install inside the VM.
- Graphics support depends on the host and guest drivers. On the tested PC we signed in to a read-only mounted UEFN installation, created a project, edited a spawn pad and verified the saved change after reopening the project. Online playtesting remains unverified. See the [UEFN recipe and its validation limits](apps/uefn/README.md).
- The Windows in the VM is always the same version as the host.
- A command takes 1 to 5 seconds, which is too slow for fast, continuous input.

## Documentation

- [Getting started](docs/en/getting-started.md): installing, the first run, stopping, removing
- [Usage and recipes](docs/en/recipes.md)
- [Commands](docs/en/cli.md)
- [Connecting AI tools (MCP)](docs/en/mcp.md)
- [Security model](docs/en/security-model.md)
- [Platform support](docs/en/platform-support.md): Windows updates, trial builds, and the dependence on private interfaces
- [Troubleshooting](docs/en/troubleshooting.md)

In Korean only for now: [Architecture](docs/architecture.md), [Development](docs/development.md) and the [Changelog](CHANGELOG.md).

## Contributing

Issues and pull requests are welcome. Please read [CONTRIBUTING.md](CONTRIBUTING.md) first. If you experiment with code that starts VMs, do it in a nested Hyper-V VM and not on the PC you work on.

## License

[Apache License 2.0](LICENSE). Copyright 2026 The Wintainer Authors (see [NOTICE](NOTICE)).

The virtual display driver (`src/guest/WintainerDisplay/driver.cpp`) is a modified Microsoft sample and stays under the [MS-PL](src/guest/WintainerDisplay/LICENSE-MSPL.txt). [nlohmann/json](https://github.com/nlohmann/json) (MIT) is compiled into the executables, and its license ships in every package as `THIRD-PARTY-NOTICES.txt`. [NOTICE.md](NOTICE.md) (Korean) has more.

Wintainer is not affiliated with or endorsed by Microsoft or Docker, Inc. Windows, Windows Sandbox and Hyper-V are trademarks of the Microsoft group of companies, and Docker is a trademark of Docker, Inc. This repository and its build output contain no Windows binaries: Wintainer uses the Windows that is already installed on the PC it runs on.
