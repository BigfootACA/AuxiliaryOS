# Offline userspace fastboot

Run `fastbootd IMAGE _a|_b [--write]` as root with stdin and stdout connected
to **one already authorized recovery client**. It speaks the Android fastboot
TCP v1 protocol (FB01 handshake, 8-byte big-endian packet lengths). The
launcher supplies the connected stream; the program opens no listener and
is not started at boot. Keep stderr separate from the protocol stream.
For example, an esysmgr socket unit with `accept: true` passes its connected
socket as fd 3. Its service can exec `/bin/fastbootd /recovery/super.img _b
--write <&3 >&3` through the shell. Access to such a socket grants access
to the selected image: publish it only on an authenticated recovery channel.

Supply a raw, offline, regular super image and give the process exclusive
access for the session. Queries are enabled by default. The local operator
must pass `--write` for create, resize or delete. The peer cannot select an
image, slot, partition group or broader access. Physical block devices are
unsupported until recovery has an authoritative unlock and unmount policy.
One session at a time holds `/run/fastbootd.lock`. After an unclean exit
the recovery operator must confirm the process has exited and check the
image before removing the stale lock directory.

Supported fastboot commands:

- `getvar:version`, `getvar:is-userspace`, `getvar:current-slot`.
- `getvar:is-logical:NAME`, `getvar:has-slot:NAME` and
  `getvar:partition-size:NAME` (hex bytes).
- `create-logical-partition:NAME:SIZE` (default group),
  `resize-logical-partition:NAME:SIZE`, `delete-logical-partition:NAME`.
  Sizes are decimal or 0x-prefixed hex bytes, aligned to the image's
  logical block size. A failed allocation does not publish an empty partition.

Names use up to 36 ASCII letters, digits or underscores. An explicit _a/_b
suffix must match the selected slot. Protected names and unsupported metadata
are handled by the same editor as android-images. Flash, download, erase,
slot switching and reboot are outside this subset.
