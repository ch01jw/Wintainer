# UEFN in Wintainer

Use an existing Fortnite installation that includes **Unreal Editor for Fortnite**. This recipe mounts that installation read-only, gives the VM 16 GB of RAM, and places the editor's cache, settings and logs on its own writable disk. It does not install or update Fortnite on the PC.

From a built Wintainer package, in an administrator PowerShell:

```powershell
.\apps\uefn\Start-UEFN.ps1 -FortnitePath 'D:\Epic Games\Fortnite'
```

The default VM name is `uefn`. It is a **kept VM**: its disk remains after `wintainer stop uefn`. Open it again with the recipe so the guest networking and editor are started too:

```powershell
.\apps\uefn\Start-UEFN.ps1 -FortnitePath 'D:\Epic Games\Fortnite' -Resume
```

`-Name`, `-MemoryGb` (16–32), `-Resolution`, `-NoView`, and `-CachePath` can be supplied. `-Temporary` creates a disposable VM instead; copy projects out before stopping it. When running the recipe from a source checkout, `-Launcher 'C:\Wintainer\wintainer.ps1'` selects a built package. A kept VM has the same Windows-update restrictions as other kept Wintainer VMs; export projects independently of the VM.

## Creating a project

Use **New Project** and choose a template. The recipe defaults to 1600×1000 so the dialog's bottom controls fit. If a running VM still uses a smaller desktop, run `.\wintainer.ps1 resolution uefn 1600x1000` with its VM name.

Save projects on the writable guest disk. When the editor preferences file is absent, the recipe initializes the project location to `C:\WintainerApps\UEFN\User\Projects`. Existing preferences are preserved. If the dialog shows a relative location such as `Fortnite Projects`, enter that full guest path manually. A read-only installation mount does not copy projects back to the PC.

## Epic sign-in

UEFN may take several minutes to load. When it requests device authentication, the recipe opens the official Epic activation page in the guest's logged-on desktop account. Sign in and approve it yourself. Wintainer does not copy host credentials, supply an account, or skip Epic authentication. A CAPTCHA or a second factor requires your input. Complete the request before Epic's device code expires; an expired request requires another editor launch.

If the VM is still running, dismiss the editor's login failure dialog and wait for UEFN to close. Run the following with the original VM name and installation path. A fresh request opens in a new guest browser window. Use that window even if an older login tab is still visible.

```powershell
.\apps\uefn\Start-UEFN.ps1 -FortnitePath 'D:\Epic Games\Fortnite' -Name uefn -Retry
```

`-Retry` checks the live VM, read-only mount and pinned guest helper before starting the editor again. It keeps the VM, files and network settings in place. Use `-NoView` if the viewer is already open. It never closes an active editor. For a stopped kept VM, use `-Resume` instead. The guest file `C:\WintainerApps\UEFN\signin-status.json` reports launch progress and detected expiration. A browser launch does not prove account approval.

The allow list covers Epic's own sign-in page and CAPTCHA assets. A third-party social sign-in provider may need additional domains. You can instead use the official activation link in your own browser. Do not publish editor logs or activation URLs: they can contain account information and temporary codes.

## How networking works

UEFN includes components that do not use an HTTP proxy setting and that check Windows' network status. This recipe adds a virtual adapter and local name mapping **inside this VM**. Its only outbound is the existing Wintainer loopback relay: connections still pass through the host's domain allow list, destination-address checks and connection log. The compatibility helper does not install or change a host adapter, NAT, route, firewall rule or driver. Windows still manages the ordinary platform resources associated with running a VM.

The optional helper is the official [Mihomo v1.19.36 release](https://github.com/MetaCubeX/mihomo/releases/tag/v1.19.36), downloaded on first use and checked against the archive and executable SHA-256 values in [mihomo.json](mihomo.json). It is a separate GPL-3.0 program, run only inside the VM. Its license is downloaded and copied beside it; [corresponding source](https://github.com/MetaCubeX/mihomo/tree/v1.19.36) is available upstream. Wintainer does not redistribute that binary or link it into its own programs.

This path supports TCP through HTTP CONNECT. It does not provide UDP/QUIC or unrestricted Internet access. The Windows connectivity check uses the real `www.msftconnecttest.com` HTTP endpoint. Closing the editor leaves the guest adapter running for that VM; stopping the VM ends its helper. Wintainer's ordinary `none` and `proxy` modes are unchanged.

## Current validation

On host 26300.10251 and guest 26100.10251 with 16 GB guest memory, UEFN 43.00 launched from a read-only mount and completed Epic sign-in after a retry. We created a basic island, turned off **Visible in Game** on a player spawn pad and saved locally. After closing and reopening the project in the same editor process, the setting was still off.

The tested installation reported an available update and an unavailable server. Online playtesting, publishing, backup and sync remain unverified. The recent-projects web panel also reported a tunnel error. The recipe now allows its specific HTTPS endpoint on VM start. The endpoint change and initial preference file have offline tests only. The live test used the project location and resolution above, set manually.

Earlier regression runs passed 49 CTest tests with the viewer closed and 33 read-only CLI checks. Live checks covered window capture and input (including Korean text), clipboard, file-copy hashes, read-only file transfer cleanup, a simultaneous network-disabled VM, automation after closing its viewer, and persisted files after stopping and resuming a kept VM. The guest agent also resumed the mounted installation twice successfully. These checks cover the exercised configurations.
