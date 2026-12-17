# Optional Vibelight remote recovery (experimental)

This adapter is for the Linux **machine session controller** layout only. It is not installed by default and does not change sshd, sudoers, the controller, package installation, or the GPU shutdown policy. It works with Vibelight PR #58 and conventional OpenSSH over a trusted LAN or Tailscale network. Older per-user services need a different reviewed adapter.

The session controller already reconciles stopped hosts automatically when the desktop is eligible. Do not add a competing watchdog, start the machine host directly, force-kill it, or clear a sticky display fence remotely. This helper is an explicit manual recovery path for the controller, not a guarantee of streaming readiness.

## Administrator-reviewed installation

Confirm the running host uses `vibepollo-session-controller.service` and `vibepollo.service`. Install the reviewed script from this repository as root-owned executable:
```sh
sudo install -D -o root -g root -m 0755 packaging/linux/vibelight-recover /usr/local/libexec/vibelight-recover
```
The file and all parent directories must be administrator-controlled. Use a dedicated unprivileged SSH account with a dedicated key. Disable password login, interactive shells, forwarding and alternative authentication routes for this account. Restrict SSH to authorized devices/private network with firewall and SSH policy. Do not expose SSH publicly. For the dedicated public key use `restrict,command="/usr/local/libexec/vibelight-recover"` in its authorized_keys; enforce the same forced command with a server-side Match policy after reviewing sshd configuration. This is conventional OpenSSH, not Tailscale SSH policy.

With visudo, grant only the exact privileged invocation:
```sudoers
vibe-recovery ALL=(root) NOPASSWD: /usr/local/libexec/vibelight-recover --restart
```
Do not grant generic sudo/systemctl access. The helper uses Python isolated mode, fixed absolute executable paths, minimal environment, fixed service names and an exclusive root-owned lock. The read-only status request needs no sudo. The privileged operation refuses unknown or transitional service states and never retries automatically. An explicit restart can disconnect other clients; client-side busy checks do not prove that no other stream exists.

Set up the client's OpenSSH alias and verify the host key independently. Before any restart, use Vibelight's Check recovery connection button or `ssh -o BatchMode=yes -o StrictHostKeyChecking=yes home-recovery vibelight-status`. Exit codes: 0 both units active, 10 inactive/failed, 11 transition, 12 unknown, 126 denied. A successful restart exit means the controller job completed, not that video is ready. A timed-out job may still be running. Inspect the controller journal and host state before retrying. No physical display fence recovery is exposed.

## Validation and removal

Run `python3 tests/unit/platform/linux/test_vibelight_recovery.py` for mocked protocol and command safety tests; these never run real systemctl or sudo. Live tests must verify rejected commands, SSH authentication, active/failed/transition status, safe restart while no one is streaming, and readiness on the actual installed host. If a restart fails, leave the existing controller's cleanup policy intact.

Revoke the dedicated key and exact sudoers rule before removing the helper. No service overrides were added by this design.
