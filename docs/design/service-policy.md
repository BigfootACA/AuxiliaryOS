# System service MAC policy

The policy compiler combines `data/security/00-classes.te` and the ordered
fragments in `data/security/policy/`. KIFS embeds the resulting policy, and
the kernel loads it before creating PID 1. A managed service selects its domain
with `service.security.domain` in its immutable KIFS unit. The manager sets
`LSM_ATTR_EXEC` in the start child; the kernel checks both the transition and
the executable's entrypoint. Other actions in the unit keep the manager's
domain. This distinguishes applets that share the `nettools` executable.

| Domain | Main grant | Example denial in enforcing mode |
| --- | --- | --- |
| `init_t` | Service transitions and startup | Read confd's labeled private store |
| `confd_t` | Its private store and authenticated policy updates | TCP or UDP socket creation |
| `netd_t` | Network control, TCP/UDP and ordinary network state | Read labeled SSH host keys |
| `dhcpd_t`, `dnsd_t` | DHCP packet sockets or DNS TCP/UDP respectively | Change the loaded MAC policy |
| `sshd_t` | TCP listener, credentials and its host keys | Read confd's labeled private store |
| `httpd_t` | TCP listener and read-only packaged web content | Write packaged web content or exec another program |
| `adb_shell_t` | Shell and ordinary read access | Read labeled private stores or administer MAC |
| `logd_t` | Log IPC, kernel log reads and the security event store | Read confd's labeled private store |

A managed SSH connection drops to `user_t` after authentication and after
changing Unix IDs, before launching a command or entering SFTP. The session
can query service status and read SSH session status subject to IPCBUS access
checks; it cannot manage service scopes. The kernel's
ADB shell and exec requests select `adb_shell_t` before starting the shell.
ADB transport and the separate reboot request keep their existing checks.

Setting an IPCBUS name rule takes `CAP_SYS_ADMIN`, which confd and logd do not
have. Their units declare their prefixes and the manager installs the rules
before any service starts; the daemons only check that the rule over their
prefix is theirs. Started by hand they install it themselves, or fail.

New default confd and SSH directories get a persistent label on creation;
children inherit that label. The packaged HTTP document and script trees get
their label on initramfs extraction. For an existing default store made before
these rules, apply `confctl policy relabel PATH` to its root and existing
contents before using enforcing mode. Custom stores are covered only after
explicitly assigning their labels. The Unix ownership and mode checks still
apply.

`sec.mode=enforcing` enables the restrictions. The boot default remains
permissive during rollout. Unconverted services still use the development
profile; this change does not replace service account and capability setup,
SSH privilege separation, ADB authentication or ADB shell UID policy.

`RUN_TEST_GROUPS=mac` checks the boot policy's allowed and denied decisions
and starts the services in QEMU with enforcement enabled. The existing signed
policy update test remains available with `MAC_ENFORCING_TEST=1`.
