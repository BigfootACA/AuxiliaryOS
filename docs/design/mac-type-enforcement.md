# MAC type enforcement

The MAC module assigns stable 32-bit SIDs to normalized contexts. An SID is
never recycled during a boot. Policy replacement resolves its context names
against the replacement policy, so reordering type indices cannot change an
existing object's identity. A context which the new policy cannot resolve
does not gain access. The SID table holds at most 4096 contexts, each shorter
than 512 bytes; MCS category names use lexical order, independent of policy indices.
Context strings are allocated on demand and remain immutable for the boot.
Allocation never reclaims memory inside an RCU read section; exhaustion fails
without changing an existing SID.

The policy format is specified in [security-policy.md](security-policy.md).
The loader validates every section before publication, including generated
class/permission identities, strings, references, reserved fields, typed
postfix expressions and context keys. It bounds both allocation sizes and
comparison work. Conditions and constraints have at most 64 nodes and 16
stack slots. Access rules are indexed by source type, target type and class.
Each immutable policy snapshot owns its boolean values and a generation;
replacement and boolean updates publish one snapshot and retire its
predecessor through RCU.

Each CPU caches 512 access vectors keyed by source SID, target SID and class.
A hit reuses the allowed, auditallow and dontaudit masks and the source
domain's permissive flag. Checks apply the current mode and lock to that
vector on every request. Policy and boolean publication invalidate all older
generations. A missing cache falls back to policy evaluation. Proposed
contexts that do not yet have a SID are checked without populating the cache.

## Labels and checks

Credentials carry the process SID and pending exec, fscreate and sockcreate
contexts. Fork preserves them. A prepared executable carries an immutable
module identity snapshot captured before the scheduler-locked credential
hooks. A transition checks process transition permission and the destination
domain's entrypoint permission on that executable. No matching transition
keeps the current domain; fileless images require execmem and cannot select
an exec transition. Attribute callbacks use bounded stack storage and do not
sleep. The Linux process attribute interfaces accept a context with an
optional terminating NUL or newline.

The canonical inode label is `security.auxlabel`. Stored values are context
bytes without a terminating NUL. The module reads shared inode xattrs rather
than caching a proposed label in an open file. Relabeling is therefore visible
through other handles, and an unlinked inode retains its own label while a
new inode reuses its pathname. Missing labels use the filesystem policy;
malformed stored contexts resolve to unlabeled. The security xattr interface
also exposes policy labels for immutable KIFS objects and unlabeled-on-disk
files. Generic security xattrs and POSIX ACLs retain their own storage.

Forced mount contexts require filesystem relabel permission and take precedence.
Otherwise an explicit fscreate label
or a type transition selects a newly created inode's label. Initial creation
by kernel_t, including initramfs extraction, can then use file_context prefixes;
ordinary creation on xattr-labeled filesystems inherits its parent if neither
explicit mechanism applies. Device nodes and other filesystems use the policy's
default labels without requiring xattr storage.
Non-default labels are persisted through the filesystem's xattr operation.
Creation fails if the filesystem cannot store the selected non-default label.
Immutable KIFS labels use filesystem-relative genfs rules, independent of a
mount alias. `confctl policy relabel PATH` applies the current file context
through the kernel IPCBUS endpoint, with CAP_MAC_ADMIN and relabelfrom/relabelto
authorization.

IPCBUS names use policy prefixes, named type transitions and parent inheritance.
Deferred requests retain an immutable module identity and effective capability
snapshot from their original sender. Rechecking a pending request uses that
snapshot. UNIX endpoints preserve their socket and peer identities, including
accepted sockets and socketpairs. Device opens resolve the registry device's
context; subsequent I/O keeps that identity even through another device node.

## Authenticated policy updates

Before starting userspace, the kernel loads `/kifs/etc/security/policy.bin`
from the authenticated system image through the immutable KIFS image accessor,
before ordinary file access requires an active policy. Runtime policy files
belong to confd's private namespace directory as `mac-policy`: a 64-byte detached Ed25519
signature followed by the policy container. The file is root-owned, mode
0600, with one link, in the private confd directory.

Confd verifies the signature using the 32-byte public key at
`/kifs/etc/security/policy.pub`. It checks that the opened key belongs to the
immutable KIFS filesystem. Configure that public key with
`MAC_POLICY_PUBLIC_KEY=/path/to/public-key`; a build without a key cannot
authenticate runtime replacements. The bootstrap policy is already part of
the authenticated image and does not require a separate runtime signature.

The signed bytes are copied into a memfd sealed against size changes and
further seals. Confd sends the authenticated header digest with each kernel
request. The kernel checks that digest against its copied header and validates
the content checksum before publication, binding its snapshot to the signed
bytes even if a writable alias changes the file. Regular files additionally
use the existing read guard. Confd asks the kernel to validate the snapshot,
persists the signed record,
then requests publication. A rejected publication restores the previous store.
The kernel requires an increasing serial, effective CAP_MAC_ADMIN, the MAC
load_policy permission and the trusted confd service identity. Those checks
also apply in permissive or disabled mode. A privileged caller cannot submit
an unsigned policy directly through Load.

Load and Validate take `fd` and a 32-byte `digest` blob containing the checksum
field of the verified container header.
Method success is status zero; failures use negative errno values.

The primary interfaces are on `/kernel/security`:

| Interface | Meaning |
| --- | --- |
| Load / Validate | Publish or validate fd plus signed header digest; trusted verifier only |
| SetBoolean | Atomically change a declared boolean through trusted confd |
| Relabel | Apply a file context to the inode supplied by fd |
| Mode | `disabled`, `permissive` or `enforcing`; writable values are the latter two |
| Serial | Exact unsigned policy serial as a decimal string |
| Generation / Denials | Published policy generation and denial counter |
| AvcStats | Read-only map of total SID-vector cache `hits` and `misses` |
| Locked | Whether the current boot has locked policy administration |

User tools use confd's `/system/config/security` Install and SetBoolean
methods. The original caller needs CAP_MAC_ADMIN and request_policy access;
confd performs the authenticated kernel request in its own domain.

```
confctl policy install policy.bin policy.sig
confctl policy set-boolean permissive_sshd_t true
confctl policy mode enforcing
confctl policy relabel /data/service/config
```

## Modes and validation

The initial mode is selected by `sec.mode=disabled|permissive|enforcing`.
Disabled mode keeps label tracking and administrative authentication while
bypassing ordinary access decisions. Each denied permission, including a
cache hit, creates a labeled `AVC_DENIED` record for Events and Replay.
Its result is zero when permissive admits the request and EACCES when
enforcement blocks it. Explicitly audited grants use `AVC_GRANTED_AUDIT`.
An enforcing domain can be made permissive by a
declared boolean named `permissive_TYPE`. Runtime boolean values are ephemeral
until the next policy load or boot.

A true policy_locked boolean forces enforcing and prevents mode changes,
boolean updates and further policy replacement for the rest of that boot.
A locked bootstrap policy overrides a disabled command line before userspace
starts. A signed stored policy whose default is locked restores that lock
when confd authenticates it at startup.

The base policy grants development access to kernel, init and system service
domains and keeps user_t separate. It supplies KIFS, proc, sysfs, tmpfs, ext4,
IPCBUS and device labels. It is intended for collecting a zero-denial baseline
before narrower service rules are introduced.

Host tests exercise the compiler and malicious loader corpus under ASan/UBSan.
The dedicated MAC guest fixture also verifies signed confd updates, malformed
and unauthenticated candidates, RCU replacement with reordered type indices,
device aliases, deferred sender identity, enforcing denials and locking. Build
that fixture with `TEST_FIXTURES=1 MAC_POLICY_TEST_KEY=1`; the latter installs
an explicitly public RFC8032 test key and requires fixture mode. Production
builds cannot enable it, and it cannot be combined with a custom public key.
Signed candidates live in `test-mac-initramfs.cpio`, which the harness supplies
to the enforcing profile. The immutable KIFS image contains the public key.
Run its separate group with `MAC_ENFORCING_TEST=1 RUN_TEST_GROUPS=mac`.
Ordinary permissive suite profiles reject any logged permissive denial.
