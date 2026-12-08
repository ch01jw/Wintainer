English | [한국어](SECURITY.ko.md)

# Security policy

## Supported versions

Wintainer is a trial. Security fixes go only into the latest code of the `main` branch.

## Reporting a vulnerability

**Do not open a public issue.** Use **Security → Report a vulnerability** in the GitHub repository (a private security advisory). If you cannot use it, contact the repository maintainer in private.

It helps to include:

- Impact: what becomes possible (for example: a program in the VM reads a host file)
- Conditions: the Windows build, the build information in the package's `manifest.json`, the commands
- Steps to reproduce (working exploit code only when it is really needed, and as little as possible)

After a report arrives, it is checked, and you are told the scope and the schedule of the fix.

## In scope

- Code in a VM reaches host files, processes or the network beyond what was allowed
- A VM can change a read-only share
- A VM with the network off talks to the outside, or gets past the proxy's allow list
- Another user or a low-integrity process can use the broker's named pipe
- The MCP server reads or writes a path of the host outside the folders it was allowed (`-AllowHostPath`)
- Cleanup deletes a resource Wintainer did not make (the user's Sandbox, another VM, a layer)
- Credentials are left in records or logs

## Out of scope

- Vulnerabilities of Windows, Hyper-V or Windows Sandbox themselves. Report those to the Microsoft Security Response Center (MSRC).
- What an attacker who already has administrator rights can do on the host
- Files a VM wrote into a folder shared with `:rw` (allowed by design)
- Changes of host values while a VM with the kernel debugger is on (documented in [Kernel debugger](docs/kernel-debugging.md#호스트-영향), Korean)
