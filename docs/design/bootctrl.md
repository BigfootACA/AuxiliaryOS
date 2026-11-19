# Qualcomm A/B boot completion

The esysmgr `bootctrl` oneshot runs after `default` reaches the active
state and the daemon, user, and network groups have settled. The default
group requires the base and system groups, and base requires the kernel
boot completion gate. The service does not hold up the default target.

Bootctrl reads `androidboot.slot_suffix` and `androidboot.slot` from
`/kernel/boot.CommandLine`. If both are present they must agree. The
oneshot does nothing without a slot. `bootctrl=off` disables the oneshot
and `bootctrl=dry-run` makes it report the proposed change.

The Qualcomm GPT attribute byte at bits 48–55 contains these fields.

| Bits | Field |
| --- | --- |
| 48–49 | Priority |
| 50 | Active |
| 51–53 | Retry count |
| 54 | Successful |
| 55 | Unbootable |

These fields follow Qualcomm `PartitionTableUpdate.h`. ABL selects and
decrements the slot using the entries named `boot_a` and `boot_b`. On the
tested SM8750 UFS layout, both boot entries shared one LUN. The active boot
entry had priority 3 and six retries, matching ABL's fastboot status.
Other A/B entries on multiple LUNs carried active or successful flags
with zero priority and retry fields.

AOSP's Qualcomm `mark_boot_successful` sets the successful bit and keeps
the retry count. Bootctrl also clears unbootable. It leaves the priority,
active bit, retry count, and unrelated attributes intact. Subsequent calls
skip a slot that is already successful and bootable.

Root may run `bootctrl status`, `bootctrl mark-successful`, or
`bootctrl set-active a|b`. Add `--dry-run` before the command to inspect
a mutation. The commands accept a list of whole disk paths after the
arguments. By default they discover nonremovable whole disks over IPCBUS.
The mark-successful operation needs only the current slot entry. A missing
inactive slot does not prevent an idempotent success result. GPT load or
entry errors on unrelated disks are reported and skipped, while the strict
libgpt validation still prevents any write to those disks. The slot entries
must be unique across the selected disks. The activation
command updates the two boot entries on media where a GPT attribute
change is sufficient. Firmware-managed UFS boot LUN switches and layouts
with unequal boot partition type GUIDs require the firmware's slot
activation procedure.

libgpt treats each whole disk independently. It verifies both headers
and arrays, requires the two copies to agree, and keeps the original
metadata bytes for rollback. A commit checks the original snapshot,
flushes and verifies the backup on disk, then flushes and verifies the
primary. A failed transfer triggers rollback and a second verification.
`EUCLEAN` indicates an I/O failure that prevented verified rollback.
Bootctrl serializes its own writers and rolls back earlier disks if a
later disk update fails.
