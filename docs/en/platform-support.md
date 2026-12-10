English | [한국어](../platform-support.md)

# Platform support

## Confirmed environments

| Environment | Windows | Role |
|---|---|---|
| Developer PC | Windows 11 Pro 26300.9974 x64 (since 2026-11-13; 26200.9711 before that), Korean | Confirmed in real use. On 26200.9711 the guest reported itself as 26100 |
| Lab | 26300.9974 (nested Hyper-V VM; 26300.9711 until 2026-11-15) | Where risky tests are run first |

Other PCs, other editions and other languages have not been checked yet. The lab figures (time, memory) come from a nested environment, so do not read them as real-PC performance.

## Profiles and run contracts

Every time it starts, Wintainer queries the host and checks it against two records.

| Record | Folder | Meaning |
|---|---|---|
| Observed profile | `profiles/`, and this PC's `profiles.local/` | Build, UBR, edition, architecture, recipe, and the hashes of the servicing files |
| Run contract | `contracts/`, and this PC's `contracts.local/` | How far image building, booting and sessions have been confirmed on that build |

- Each part of a contract is either `verified` or `trial`. If any part is `trial`, trial-stage consent is required (on by default through installation; see below).
- The contract files currently in the repository: `windows-26200.9457-x64`, `windows-26200.9711-x64`, `windows-29683.1000-x64`. For 26200.9711 every part is `trial`.
- On a build with no matching contract, `qualify` validates this PC and writes a trial-stage record to `contracts.local/`. Such a record can never make any build `verified`.

## Trial stage

Trial-stage consent means you run it knowing that, on this build, the behavior has only been tested on the developer's PC or in the lab. Installing Wintainer (using this package) is taken as that consent.

- The first time a command that needs consent runs (run, gui, qualify, cleanup), it tells you once and records `"source": "install"` in `<root>.launcher\cli.json`.
- To turn it off: `wintainer config trial off`. After that, add `--trial` to each command. To turn it back on: `config trial on`.
- For one shell only: `WINTAINER_TRIAL=1` (on) / `0` (off). This leaves no record.
- The engine (`dbictl workspace start`) still takes `--trial-unverified-build` on every request. The front end (`wintainer`) adds it on your behalf under this consent.

```powershell
wintainer run --name report          # consent is on through installation
wintainer config trial off           # turn off (then: run --trial ...)
```

## Windows Update

Wintainer does not pin a Windows build. When the host updates, it behaves as follows.

1. If the build or UBR differs from the profile (`profile_stale`), it blocks a new `start`.
2. If a servicing file or the configuration changed (`file_identity_mismatch`, `environment_drift`), it blocks a new `start`.
3. `qualify` re-validates this PC. `run --trial` does this automatically first when needed.
4. It builds a fresh layer for the new build. The old layer is removed with `cleanup -Execute`.

If there is a bigger problem, such as a pending reboot, `qualify` stops too. The design makes the outcome "stop and re-validate" rather than "break silently." That said, a case where a function keeps its name but its arguments or a struct change cannot be caught by the name check; it shows up only in `qualify`'s own test, which actually boots a VM.

`wintainer prepare` does this re-validation ahead of time, before a VM starts. The overview window does it on its own when it opens and every 30 minutes.

The real desktop relies on the guest's `oobe\UserOOBE.dll` (an OOBE watcher that can restart the VM after logon). Wintainer keeps the hash of the DLL it has confirmed, and when an update changes this DLL it behaves as follows.

- A `run` that wants the desktop sees that the DLL in the qualification record differs from the current one and re-validates on its own. It holds the desktop for 12 minutes and watches whether the VM restarts (longer than the longest known timer, 10 minutes). If it passes, that PC uses the desktop as before. About 15 minutes, once, when the DLL changes.
- On a PC that has not passed that validation, the VM does not get a desktop logon. `run` explains why and starts it in the program-window view instead.
- If the DLL actually registers the watcher task, the VM refuses as before (error 1306). In that case a new build of Wintainer that has confirmed that DLL is needed.
- The hold check is one observation of one VM on that PC. If the new DLL has a timer longer than 12 minutes, it will not be caught.

### Cumulative updates and layers

A Windows cumulative update will not install if this PC holds more than one container layer (error 0x8000ffff, observed on the developer's PC and in the lab). This happens even with just one Wintainer layer on top of the single default Windows Sandbox layer.

- `run`, `prepare` and `wintainer images` report the waiting update and the number of layers.
- `wintainer yield` lists the images in this working folder. `wintainer yield -Execute` removes them all after you confirm. The folder and the settings stay. After you install the update and reboot, the next `run` or `prepare` prepares the image again.
- On a PC where autoclean is on (`wintainer config autoclean on`), when no VM is running, `prepare` and the `stop` of the last VM remove the old layer an update left behind and, when conditions are met, yield to a blocked update on their own.
- Autoclean is off until a person decides. Until then it only notifies. Since 2026-12-03 Wintainer asks about this once, because on a PC with the Windows Sandbox feature on, Wintainer's first image creates a second layer, so anyone will run into this block.
  - When: after a `run` that a person started from the console brings up a VM. It asks only on a PC where no one has decided yet.
  - What: whether Wintainer may remove its own image on its own when an update is blocked and no VM is running. The next `run` prepares the removed image again.
  - The scope of "yes": this Windows build and future Windows builds. After that it does not ask again when removing. The question also states that, on this build, Wintainer's layer deletion is still at the trial stage.
  - "no" (and the Korean "아니오" / "아니요") all count as a refusal.
  - The answer is recorded together with the Windows build named in the question. With no answer, nothing is recorded and it asks again on the next `run`.
  - To change it later: `wintainer config autoclean on|off`.
- There can also be two images for the same build (after a configuration change and re-validation). The old one shows in `wintainer images` as "an old image of the same build" and is removed with `cleanup -Execute`.
- Turning the Windows Sandbox feature off (Turn Windows features on or off) removes every container layer on this PC. The Wintainer image goes with them, and a `run` or `prepare` after you turn the feature back on prepares it again. Do not turn the feature off while a cumulative update has been downloaded and is waiting to install. In the lab, turning it off and back on in that state failed twice (0x800f0922). Use `wintainer yield` to yield to an update.
- In the lab, once the Wintainer image was cleared so that only the single Sandbox default layer remained, the same update installed (26300.9711 → 26300.9974). Whether a later update passes with two Sandbox default layers present has not been checked yet.

## Dependence on private platform interfaces

Wintainer reuses the host's OS files (DBI). That path exists only in the Windows Sandbox platform, so it depends on the following private boundaries.

| Area | What it uses | Risk |
|---|---|---|
| VM lifetime and storage | the `Cms*` functions of `cmclient.dll` (CmService) | High |
| Image preparation | `CmsServicing*`, the servicing stack, CBS recipes | Medium |
| Opening and deleting layers | `CmsOpenLayer`, `CmsServicingDeleteLayer`, etc. | High |
| Real desktop | the guest Winlogon's one-time auto-logon (the LSA secret `DefaultPassword`), the console session's LogonUI | Medium |
| Window view and resolution (RDP) | System32 `WindowsSandboxClient.exe` and its RPC interface | Medium |
| Guest first logon | the User OOBE watcher task, WNF state | Medium |
| Waiting for a guest snapshot restore | WNF `WNF_CONT_RESTORE_FROM_SNAPSHOT_COMPLETE` | Medium |
| Detecting the user's Sandbox | process names, the Owner from HCS enumeration (public API) | Low |
| Shares and devices | public HCS APIs (`computecore.dll`, `computestorage.dll`) | Low |

- The function shapes and struct sizes were recovered from static analysis and from debugger observation in the lab. A call succeeding is not proof that the signature is correct.
- This dependence cannot be removed. Using only the public HCS APIs would require a separate, full Windows image, which would change the project's goal (a VM with nothing to install).
- So it is managed by **detection (profiles and contracts), blocking (stopping the start), and testing first (the lab, `qualify`)**.

## What not to use it with

- **Windows Sandbox**: it uses the same platform. See "Using it alongside Windows Sandbox" below.
- **The real desktop**: use only one VM per PC. To move to another VM, stop the one you were using. The platform counts logon sessions across VMs together. A second VM's logon, whether remote or on its own, is refused with `STATUS_REMOTE_SESSION_LIMIT`, and that VM loses its agent connection (observed in the lab on 26300.9711). Wintainer does not work around this limit; it takes the slot first and blocks the second attempt.

## Using it alongside Windows Sandbox

Confirmed in the lab (26300.9711, Windows Sandbox app 0.8.107.0) on 2026-11-07. The Sandbox window was opened with `wsb start` + `wsb connect`. Not confirmed yet on a user PC build (26200).

| Situation | Result |
|---|---|
| A Wintainer **desktop VM** is running and you open Sandbox | The Sandbox window ends with "The remote session is being logged off. The connection will close." No user is logged on inside Sandbox (`0x80070520`). The Wintainer VM is unaffected (desktop, new windows and capture all work) |
| Only a Wintainer **program-window VM** (`run --program`, `--no-desktop`) is running and you open Sandbox | Both are fine. Sandbox reaches its desktop within a dozen seconds or so |
| Sandbox is running and you start a new Wintainer VM | The VM starts. It skips the real desktop ("A user Windows Sandbox is running, so the real desktop is skipped"). Sandbox is unaffected |
| The first prepare / `qualify` / `cleanup` while Sandbox is running | Refused. Do it after closing Sandbox |

- To use Sandbox, first stop the desktop VM (`wintainer stop <VM>`). For work that does not need the desktop, use a program-window VM.
- While a failed Sandbox's error window is open, Wintainer treats Sandbox as running, because that window's process is still there. Clicking **Close** clears it.
- The reason Sandbox fails because of a desktop VM is taken to be the same logon limit as [the real desktop](#what-not-to-use-it-with) (inferred).

## When you need a VM of a different Windows version

The Windows in a Wintainer VM is the same as the Windows on this PC, because the VM has no image of its own and points straight at this PC's Windows files. So there is no "just the VM on Insider Canary" option, and no feature to choose the guest version. Such a feature would mean a separate, full Windows image, which would change the project's goal (a VM with nothing to install).

If you need a different version, use one of these.

| Method | What it is | Caveat |
|---|---|---|
| Put this PC on that version | If this PC is on Canary, the Wintainer VM is Canary too | Insider builds can change the private boundaries Wintainer relies on. Then `qualify` fails or the real desktop is refused. The confirmed builds are only those in the table above |
| A plain Hyper-V VM | Make a Hyper-V VM from that version's install image | Wintainer's features (no install, fast start, overview, AI control) are not in that VM |
| Wintainer inside a Hyper-V VM of that version | Install that version in a Hyper-V VM, then install and use Wintainer inside that VM. This project's lab is built this way | It needs the setup below. Being nested, it can be slower than a real PC |

Setup for the third method:

1. With the VM off, turn on nested virtualization: `Set-VMProcessor -VMName <VM> -ExposeVirtualizationExtensions $true`.
2. In the Windows inside the VM, follow the same steps as [Getting started](getting-started.md) to turn on the Windows Sandbox feature and use the Wintainer package.
3. If there is no run contract for that build, the first `run` validates on its own inside that VM (`qualify`). If validation fails, that build cannot be used yet.
