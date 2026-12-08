English | [한국어](../getting-started.md)

# Getting started

This document covers the steps from the build to starting and stopping the first VM. Run every command in **Windows PowerShell 5.1 with administrator rights**. If you received a release zip and do not build, do only steps 1 and 2 of [1. Prepare](#1-prepare) and then go to [Installing from a zip](#installing-from-a-zip).

## 1. Prepare

1. Check that the PC runs Windows 11 x64 Pro or Enterprise (`winver`).
2. Turn on the Windows Sandbox feature. Skip this step if it is already on.

   ```powershell
   Get-WindowsOptionalFeature -Online -FeatureName Containers-DisposableClientVM
   # If State is Disabled (a restart is needed):
   Enable-WindowsOptionalFeature -Online -FeatureName Containers-DisposableClientVM -All
   ```

3. Build tools: install the "Desktop development with C++" workload of Visual Studio 2022 or Build Tools. CMake and Ninja are installed with it.

> [!NOTE]
> You turn the feature on yourself. Wintainer does not turn Windows features on or off.

## 2. Build

```powershell
cd wintainer
.\scripts\build-dbi.ps1            # configure + build + test
.\scripts\build-dbi.ps1 -SkipTests # build only, without the tests
```

- The results are in `tmp\build\windows-x64-debug\`. CMake stops if the build folder is outside `tmp\` of the repository.
- Some tests use a real broker and a named pipe. If another Wintainer VM runs, `owned_workspace_and_real_ipc` can fail. In that case stop the VM and run the tests again.

## 3. Make a package

```powershell
.\scripts\package-wintainer.ps1                         # → tmp\dist\Wintainer-<time>
.\scripts\package-wintainer.ps1 -Root D:\Wintainer\root # to choose the work folder (root) yourself
```

The package contains these files:

| File | Role |
|---|---|
| `wintainer.ps1`, `wintainer.cmd` | Docker-style command line (`.cmd` is for cmd.exe) |
| `wintainer-core.ps1` | Launcher (the same content as `scripts\dbi-workspace.ps1`) |
| `wintainer-mcp.ps1`, `wintainer-mcp.cmd` | MCP server for AI tools. [Connecting AI tools](mcp.md) |
| `dbictl.exe` | Broker and low-level commands |
| `wintainer-gui.exe`, `DbiView.exe`, `GuestControl.exe` | Overview, VM window, AI control |
| `WorkspaceAgent.exe`, `WorkspaceSession.exe`, `GuiProbe.exe` | Guest programs that are attached when a VM starts |
| `DbiBoot.exe` | Bootstrap that goes into the layer |
| `profiles\`, `contracts\` | Build profiles and execution contracts |
| `wintainer.json` | Work folder (root) |
| `manifest.json` | File hashes, layer fingerprint, build information |

If `DbiBoot.exe` differs from the pinned value in `scripts\layer-inputs.json`, no package is made. This does not depend on the location of the repository. Usually the MSVC version is different. For a test package, add `-NewLayer`. The reason and what to do are in the [development document](../development.md#레이어-입력-고정) (Korean).

```powershell
.\scripts\package-wintainer.ps1 -NewLayer   # make a test package with a DbiBoot.exe that differs from the pinned one
```

### A package for other people (release)

```powershell
.\scripts\build-dbi.ps1 -Configuration Release
.\scripts\package-wintainer.ps1 -Build "$PWD\tmp\build\windows-x64-release" -NewLayer -Zip -Root '%LOCALAPPDATA%\Wintainer\root'
```

- `-Configuration Release` builds the optimized programs into `tmp\build\windows-x64-release`. Give that folder with `-Build`.
- `-Root` is the work folder (root) that is written into the `wintainer.json` of the package. It may contain environment variables, and they are expanded on the PC that runs the package. So one zip works on any PC, and every user gets one fixed work folder. Without `-Root`, a path of the build PC is written.
- Why `-NewLayer` is needed: the bootstrap program (`DbiBoot.exe`) of a Release build differs from the pinned Debug one. A PC that never ran Wintainer prepares its layer anyway.
- `-Zip` also makes `<folder>.zip` and `<folder>.zip.sha256` next to the package folder. `.zip.sha256` holds the SHA-256 of the zip, so the receiver can compare it with the result of `Get-FileHash`.

### Installing from a zip

These are the steps for using a release zip without building. Steps 1 and 2 of [1. Prepare](#1-prepare) are still needed. The build tools are not needed.

1. Unpack the zip to a folder of your own. Do not unpack it under Program Files or Windows.
2. Open an administrator PowerShell in that folder.
3. Run `.\wintainer run`. The rest is the same as [4. First run](#4-first-run).

> [!NOTE]
> The programs are not code-signed. Windows SmartScreen may warn about a downloaded zip. Unblock the zip in its Properties window before you unpack it, or build from source.

## 4. First run

```powershell
cd tmp\dist\Wintainer-<time>
.\wintainer run --name first      # trial consent is on with the install (turn it off: .\wintainer config trial off)
```

- The first time on this PC and Windows build, Wintainer first checks this PC (`qualify`). Then it makes the layer for this build. Together this can take more than 10 minutes.
- After that the same layer is reused, so a VM starts in tens of seconds.
- The real desktop (taskbar, Start menu) appears about one minute after `run`.
- With `-d` no window is opened. AI control works with or without a window.

### The one-time Windows Update question

After the first `run` has started the VM, Wintainer asks one question, once (only when a person ran the command in a console).

- What it asks: a Windows cumulative update is not installed while this PC holds more than one container layer (error 0x8000ffff). The Wintainer image is that second layer. The question is whether Wintainer may delete its own image by itself to clear the way, when an update is blocked in that way and no VM runs.
- 'yes': Wintainer does so. The next `run` after the update prepares the deleted image again (a few minutes). 'yes' covers this Windows build and later Windows builds, and from then on Wintainer deletes without asking again.
- 'no': nothing is deleted. A blocked update is only reported, and you clear the way yourself with `wintainer yield -Execute`. '아니오', '아니요' and 'no' all count as no.
- The answer is recorded together with the Windows build that the question named. If you give no answer, nothing is decided and the next `run` asks again. Until it is decided, the feature is off.
- To change it later: `.\wintainer config autoclean on` or `off`.

## 5. Use it

```powershell
.\wintainer ps                                  # running VMs
.\wintainer exec first cmd.exe /c dir C:\Users\Public                # the output appears in this window, and the command ends with that exit code
.\wintainer cp C:\data\in.csv first:C:\Users\Public\in.csv           # copy a file in
.\wintainer exec first cmd.exe /c "type C:\Users\Public\in.csv"      # read the copied file inside the VM
.\wintainer cp first:C:\Users\Public\in.csv C:\results\out.csv       # copy it out (the folder C:\results must exist)
.\wintainer screenshot first -o screen.png
.\wintainer view first                          # open the window (the VM continues after it is closed)
.\wintainer mount first C:\data                 # mount a folder into a running VM (Y:, Z: … inside the VM)
```

- `exec` waits until a console program ends and shows its output. A window program is only started. To show a program on the VM desktop without waiting, write `exec -d first cmd.exe`.
- `cp` copies a file or folder into or out of a running VM, once. Write the path on this PC as a full path. A file that is already there is replaced. Links (junctions, symbolic links) are not copied.
- In a VM that was started by another version of Wintainer, these two commands stop with the message "This VM was started by another version and does not know this command. Stop it and run a new one." Stop that VM and run a new one.
- The options are described in [Commands](cli.md#exec). How to connect an AI tool is described in [Connecting AI tools](mcp.md).

The VM image has no Notepad. If you need Notepad, start the VM with `--app notepad`, or mount it into a running VM with `wintainer mount first --app notepad`. The Notepad of this PC is copied at that time, and the copy is deleted when the VM is stopped.

## 6. Stop

```powershell
.\wintainer stop first
```

A VM is used once and then thrown away. `stop` deletes the files inside the VM. Save results that you want to keep in a host folder mounted with `:rw`, or copy them out with `cp` before you stop the VM.

## 7. Delete (uninstall)

```powershell
.\wintainer images                              # show the layers and folders Wintainer made on this PC (deletes nothing)
.\wintainer.ps1 cleanup -Execute                # delete only the layers of other Windows builds (confirm by typing 'delete')
.\wintainer.ps1 cleanup -All -Execute           # delete everything. Stop all VMs first
```

`cleanup` deletes only resources that Wintainer made. It does not touch the user's Windows Sandbox or its resources.

## Next

- [All commands](cli.md)
- [Connecting AI tools (MCP)](mcp.md)
- [Troubleshooting](troubleshooting.md)
- [Security model](security-model.md)
