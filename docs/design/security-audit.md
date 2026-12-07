# Security audit disclosure and denial scope

The security Events channel and Replay method require CAP_AUDIT_READ. The
rate-limited `avc: denied` kernel log line is a separate, intentionally
less restricted interface: with the current syslog policy, any process may
use READ_ALL to inspect it. It exposes the permission or hook, PID, effective
UID, source and target security contexts, object class, permissive state and
result. It does not include the task command, executable, object or path.
Security contexts can identify policy domains and must be treated accordingly.

Capability checks and security-module access vetoes are audited. A failed
`PR_CAP_AMBIENT_RAISE` when a capability is absent from the permitted or
inheritable set is an invariant check on the caller's own capability sets,
not a capability authorization check. It does not emit a capability denial;
the securebits prohibition is likewise a local state restriction. A probe
whose answer only picks a default, such as whether a write clears set-id bits
for a caller without CAP_FSETID, uses `task_capable_noaudit()` and records no
denial either; the capability itself is decided as for any other check.

Each MAC policy denial enters the ring with its full source and target
contexts, class, permission and effective permissive state. A dontaudit
rule suppresses its kmsg copy; the normal per-domain kmsg limit still
applies. The ring and live channel have finite capacity; Replay reports
overwrites. A decision about sending an audit event is retained for replay
without sending it recursively through the same channel.

Before entering the ring, other denials from callers without effective
CAP_AUDIT_CONTROL are limited per effective UID to five per second. Additional
denials are represented by RATE_LIMITED records carrying the UID, exact count,
and first and last monotonic timestamps. A bounded overflow bucket combines
UIDs when the rate table is full and marks its UID as UINT32_MAX. Callers
holding CAP_AUDIT_CONTROL are trusted audit administrators and are not subject
to this record limit. The log daemon synchronizes each replay batch and before
rotation, instead of synchronizing each individual event.
