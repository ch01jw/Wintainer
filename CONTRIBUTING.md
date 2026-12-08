English | [한국어](CONTRIBUTING.ko.md)

# Contributing

Thank you for your interest in Wintainer. This document says how to open an issue and how to send a change.

## Before you start

- Wintainer is a **trial** and uses undocumented Windows internal interfaces. Read [Platform support](docs/platform-support.md) (Korean) first.
- Tests that start and delete VMs change the state of the host. Do them **in a nested Hyper-V VM (a lab) first, not on the PC you work on**, and make a checkpoint before a destructive test. See [the lab section of Development](docs/development.md#실험실) (Korean).
- Do not use the user's Windows Sandbox and its resources as a test target.

## Issues

- **Bugs**: use the [bug report form](.github/ISSUE_TEMPLATE/bug_report.md). The Windows build (`winver`), the build information in the package's `manifest.json`, and the commands with their output make a fix faster.
- **Feature requests**: use the [feature request form](.github/ISSUE_TEMPLATE/feature_request.md). Write the goal first: what you want to do.
- **Security problems**: do not open a public issue. Follow [SECURITY.md](SECURITY.md).
- Hide user names, paths and credentials that show in logs or screenshots.

The forms are written in Korean. You can answer in English.

## Sending a change

1. Agree on the direction in an issue first. A small fix can go straight to a pull request.
2. Make a branch and change the code.
3. Build and run the tests.

   ```powershell
   .\scripts\build-dbi.ps1
   ```

4. Fill in the checklist of the pull request form. Above all, say **where you tested** (offline tests only, a lab, a real PC) and the Windows build.

## What a change must meet

- `build-dbi.ps1` builds without a warning and ctest passes (`/W4 /WX`).
- A change of output JSON comes with a change of `schemas/` and the tests.
- A change of the launcher comes with new or changed offline tests in `tests/launcher/`.
- A change of VM lifetime or cleanup order comes with tests of the failure paths (a failure in the middle, a retry, a failed cleanup).
- New behaviour is documented as it is. Do not write that something works where it was not tested.

## What does not go in

- Copies of Windows binaries or Microsoft files (DLL, EXE, symbols, decompiler output).
- Passwords, tokens, credentials.
- Build output (`tmp/`).
- Code that turns a Windows feature of the user's PC on or off, or restarts a host service.

## License of your contribution

Wintainer is licensed under the [Apache License 2.0](LICENSE). A change you send is taken under the same license (section 5 of the license). There is no separate agreement to sign. Send only what you wrote yourself or have the right to pass on under that license, and say so in the pull request when a part comes from somewhere else.

## README translations

`README.md` is English and `README.ko.md` is Korean. When you change one, change the other too, and keep the commands, links and numbers the same in both.

## Code rules

Follow [the code rules in Development](docs/development.md#코드-규칙) (Korean). In short: C++20, warnings are errors, resource lifetimes are held by RAII, and PowerShell 5.1 scripts with Korean text are saved as UTF-8 with a BOM.

## Record numbers in comments

Code comments, contracts and profiles carry numbers such as `D-20261129-01` or `I-156`, and paths under `research/raw/`. They point to the author's development records (decisions, observed facts, sealed evidence), which are not part of this repository. You can ignore them. When a comment does not make sense without one, ask in an issue.

## Commit messages

- The first line says shortly what changed (Korean or English).
- The body says why, and how it was checked.
