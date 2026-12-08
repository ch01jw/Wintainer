<!-- English or Korean, either is fine. 한국어로 써도 됩니다. -->

## What changed

<!-- A summary of the change and why. Related issue: #number -->

## How it was checked

- [ ] `.\scripts\build-dbi.ps1` builds and ctest passes
- [ ] If the launcher changed: an offline test in `tests/launcher/` was added or updated
- [ ] If the output JSON changed: `schemas/` and the tests were updated with it

Where it was tested (all that apply):

- [ ] Offline tests only
- [ ] A lab (nested Hyper-V VM), Windows build:
- [ ] A real PC, Windows build:

## Checklist

- [ ] No Windows binaries, symbols or decompiler output are included
- [ ] No passwords, tokens or credentials are in the code, logs or test data
- [ ] Nothing Wintainer did not create is touched (the user's Sandbox, other VMs, layers)
- [ ] The documents do not say "works" about something that was not tested
- [ ] If behaviour a user sees changed: `docs/` and `CHANGELOG.md` were updated
