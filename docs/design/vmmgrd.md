# vmmgrd: VM ownership, lifecycle and resource management

Date: 2026-11-15. Status: approved replacement specification.
Base: `cdec75dca3` on `feat/vmmgrd`.
This document records new decisions where the original virt specification is
missing; it does not claim to reproduce that specification or describe a
completed implementation.

## Delivery contract, 2026-11-17

This section records the dispatch owner's explicit scope decision and takes
precedence over the original integration gates below. The original sections
retain the broader target contract; they are not a claim that every target
feature is implemented.

The first native runtime accepts one arm64 vCPU, private host RAM, a raw
kernel descriptor and at most one polled PL011 or NS16550. Serial backends
are `null` or a manager-created `console`. Unsupported image formats,
initrds, devices, host paths and secondary CPU power management return
ENOTSUP. Platform publication applies these service restrictions to the
kernel platform. No raw VM capability, run page or privileged bus is returned
to a client. `Console` takes the same epoch/instance/request identity as VM
controls and returns `{stream:FD}`; the descriptor carries only serial data.

Create adds `lifetime:{path:S,member:S}`. It must name a method owned by the
kernel-stamped calling bus. The common #149 lifetime implementation
subscribes before checking that owner. Its asynchronous registration and
refresh use 100 ms List deadlines; the manager reads the shared owner state
around worker preparation and before controls. UP refreshes that state;
HANGUP or authoritative absence/replacement establishes death. Failed,
negative or malformed List replies leave ownership unknown. Controls return
EAGAIN without changing VM state or revision; no lease is revoked. Create
defers its own reply while querying, and EAGAIN retains its request and lease
for retry. Unknown during either core owner check retains `creating`, its
instance and all reservations. An in-flight lookup keeps the deferred reply
until its callback; a completed unknown lookup returns EAGAIN. Recovery
resumes the same instance, preparing and publishing each resource once.
Authoritative death rolls back the reservation. Abandoned pending VMs and
leases expire with their bounded operation records after 60 seconds. Pending
and prepared leases share the two-per-uid and eight-global admission bounds.
Other clients continue to be dispatched while a query waits. Removing the member
or closing its connection destroys its VMs. Ordinary creator process exit
closes those resources and is tested. A same-uid control connection cannot
renew or replace the creator's lease.

**Later: authenticated caller pin.** A published member is not a pinned
process instance. Inherited descriptors can prolong it; credential changes
are not independently tracked. This delivery does not claim inherited-FD,
PID-reuse or credential-revocation coverage. The current kernel disables
noninitial user namespaces. Enabling them requires a new authenticated
host-identity gate before this service can accept their callers; a mapped
uid 0 must never be treated as initial-namespace uid 0.

Workers are forked only through a fixed internal entry, close unrelated
capabilities, join their native process group before image preparation and
use a private bus method authenticated to the manager's connection. A launch
pipe reports readiness and its other pipe end revokes the worker if the
manager dies. Images are copied in the worker before Create commits and kept
for cold restart; changing the source descriptor does not change that copy.

Finite admission reserves VM/vCPU counts and guest RAM plus snapshot/overhead
allowances before spawning. Kernel guest allocation is bounded by that RAM
request; image capture and devices are bounded too. RLIMIT_NOFILE=64 is
actually enforced. **Later: CPU/memory/pids controllers and charge owners.**
The existing native cgroup API supplies grouping and recursive signaling,
not those controllers. CPU quota values are not advertised as enforced;
nondefault quota requests are rejected. memory.max and pids_max in the target
contract must not be confused with implemented cgroup controller limits.
Usage reports accounting as unavailable and exposes the reserved memory;
zero-valued CPU/memory/pids samples are not reported as measured usage.

Actions currently execute synchronously with bounded native stop/launch
waits. Private operation records retain exact normalized requests and pinned
image identities for 60 seconds, with at most 32 records per uid and 128 in
total. A retryable Create keeps its image descriptor only while it still owns
a lease or pending instance; completed records retain Status and Cancel only.
Repeating an identical request on its original connection returns the same
result; changed arguments return EEXIST. Terminal Cancel returns EALREADY.
Private destroyed VM records remain bounded tombstones for 60 seconds and
retain Status and idempotent Destroy; other control and event members are
closed after the current bus dispatch. Create returns EAGAIN before admission
if 32 manager file descriptors cannot be reserved for setup and cleanup.
Deferred Creates repeat this reservation immediately before resource
preparation, so a group of owner lookups cannot consume the setup budget
between admission and resume. An unavailable resume budget returns EAGAIN
while retaining the operation and lease.
Start/Stop/Destroy reserve four descriptors for their operation and cleanup.
An undeliverable Create reply invokes the same resource teardown.

Native execution is validated on .56 using QEMU TCG with
`-M virt,virtualization=on -cpu max`. QEMU supplies EL2; our kernel's own
virtualization engine creates and executes the guest. This is a test-machine
choice, not a product fallback to software emulation. .52 KVM cannot expose
EL2 and runs the complete regression suite only. The original section 8
prohibition on substituting a model does not forbid this EL2 test platform.

## 1. Authority and scope

The surviving namespace/cgroup specification, section 12.4, requires
`user/vmmgrd/{Makefile,main.c,cgroup.c,worker.c,vmmgrd.h}`,
`user/vmmgrd/tests/cgroup.c`, an esysmgr unit, one contained worker domain per
VM, native resource management and charged guest execution/memory. It defers
the VM service ABI to the missing virt specification. The multicall review,
lines 20 and 59, requires vmmgrd to replace the standalone `virt-vmm` binary.
Exact recovered-source paths are retained in the local round record.

The IPC rules in [form-factor.md](form-factor.md), section 5.1, apply here:
properties describe state, methods perform actions, and channels carry
events. Properties have fixed contents for all authorized readers. Private
lists use authenticated query methods, never caller-filtered properties or
broadcast payloads. The cgroup specification remains authoritative for
`/kernel/cgroup` and its controller schemas; this service does not redefine
that interface.

vmmgrd is the single userspace authority for managed VMs. Version 1 supports
ephemeral, client-owned VMs, create/start/stop/destroy, bounded resources and
automatic cleanup. It has no persistent/autostart VMs, owner transfer,
adoption, arbitrary host command execution, host device passthrough, migration
or untrusted device plugins. Unsupported features fail explicitly.

### 1.1 Inspected base and implementation gaps

| Source at the base | Consequence |
| --- | --- |
| `kernel/virt/core/bus.c`, `include/kernel/virt/bus.h` | `/kernel/virt` already provides Version, Platform and Create; VM objects provide configuration, memory, CPU, boot and teardown methods. Create requires uid 0. VM actions require the matching owner FD and creator uid/gid/address space. Preserve these checks. |
| `kernel/virt/core/vcpu-bus.c` | Each vCPU has a kernel worker and a shared run page. Existing execution counters do not prove scheduler or cgroup charging. |
| `include/stdc/aux/ipcbus-virt.h` | Native run-page and IRQ records already exist; reuse their versions, sequence/cancellation protocol and validation. |
| `include/stdc/aux/virt.h`, `user/virt-vmm/main.c` | The legacy fixture uses AUX_VIRT ioctls through `/dev/virt`; this is not the new management transport. |
| `user/vm-host/{json,layout,dtb}.c`, `vm-host.h` | Configuration/layout/DTB code exists. Several declared bus, builder, backend and runner helpers have no implementation at this base. A declaration is not a completed runtime. |
| `user/esysmgr/cgroup.c` | Existing containment uses compatibility files. Native cgroup launch/delegation and enforced controllers are integration dependencies, not assumed complete. |
| `include/stdc/sys/ipcbus.h`, `include/stdc/ipcbus.h` | Calls have kernel-stamped credentials and bus IDs. The inspected userspace ABI lacks the race-free caller lifetime facility required in section 3.3. Kernel-only `ipcbus_kcall_watch_bus` is insufficient for a userspace daemon. |
| `user/Makefile`, `kernel/fs/kifs/contents.h`, `initramfs/Makefile` | The old standalone binary and fixtures must be migrated with their callers and suite expectations. |

## 2. Components and trust boundary

`user/vmmgrd/main.c` owns the public bus, caller authorization, reservations,
VM records and supervision. `cgroup.c` uses the native cgroup API and retained
group identities. `worker.c` launches one fixed worker process per VM and
supervises its vCPU/emulator/helper descendants. Additional method, policy and
test files may separate these responsibilities; do not build a second manager.

Reuse `user/vm-host` as shared parser/layout/DTB and runtime support code,
completing its missing helpers as necessary. It is not another public daemon
or a separately installed VM-management executable. The manager validates the
request and policy; the worker independently validates its bounded launch
description, images and guest address ranges before using kernel resources.

The public executable is `/bin/vmmgrd`: normal invocation runs the daemon;
`vmmgrd vmctl ...` is a native bus client. Internal worker entry requires a
manager-created launch gate and authenticated private control endpoint; a
user-supplied PID, path, environment variable or `--worker` argument cannot
establish that relationship. No arbitrary executable path is accepted.
The worker control protocol uses ipcbus and passed capabilities, not a new
management socket. Console/image descriptors are data-plane resources.

Initially the daemon and trusted workers use the existing privileged service
credential needed by the kernel virt frontend. Logical VM ownership is the
authenticated client uid, not the worker's service uid. This does not claim
that the worker runs as the client or that guest execution is a host-root
process. Keep workers in a dedicated, restricted service domain and close
unrelated inherited FDs. Do not weaken the kernel's uid/gid/mm checks to make
credential dropping appear to work. A later nonroot worker needs a separately
reviewed scoped kernel grant; it is outside version 1.

The kernel VM owner capability, vCPU run pages, IRQ/event FDs and worker
control endpoint stay inside the trusted worker/manager boundary. A public
reply never hands an untrusted client a raw VM/vCPU FD or a root bus FD.
Guest input cannot select host code, backend paths, bus names or cgroup targets.

## 3. Ownership and caller lifetime

### 3.1 Principal and authorization

`owner_uid` is the kernel-authenticated effective uid of Create's caller,
stored immutably in the host user-namespace identity space. Version 1 accepts
initial-user-namespace callers only. Noninitial namespace uid 0 is not host
root. If transport metadata cannot establish that identity, fail closed;
never infer it from a request uid, PID, proc file or a caller-owned property.
Do not recycle a uid for another account while that uid has VM reservations,
workers, tombstones or outstanding cleanup.

An authorized service client may create VMs only for itself. VM access also
requires the service/domain policy; matching uid does not override MAC or a
revoked grant. There is no `owner`, `uid`, `gid`, `parent_cgroup` or
`run_as` option in Create. Unknown keys are rejected.

Creation is granted by a trusted service-policy uid allowlist, default `{0}`,
combined with domain permission. Only host administration can change it;
clients cannot enroll themselves. Unprivileged-owner tests explicitly grant
two test uids through fixture policy. Admission still charges each real caller
uid separately, including uid 0; the allowlist grants no cross-uid controls.

| Caller | Create | Read/list | Start, stop, destroy |
| --- | --- | --- | --- |
| Allowed client uid U | Own uid only, within U's budget | U's VMs only | U's VMs while their creator lease is live |
| Different process of uid U | Creates its own lease | Same uid's VMs | Allowed after a fresh authenticated call; does not inherit or renew the creator lease |
| Client uid V != U | Its own uid only | U's private objects denied/omitted | U's VMs denied, even with a guessed path, request ID or passed client FD |
| uid 0 using ordinary client methods | uid 0 only | Same query filtering | No service-level cross-uid override |
| vmmgrd/esysmgr supervisor | Internal cleanup within their explicit grant | Required supervision metadata | May force cleanup; not a public impersonation API |

No public admin override is included. Host administration and a fully
privileged kernel/service compromise remain outside this boundary: existing
root DAC bypass means this is not confidentiality against host root. The
daemon nevertheless rechecks uid on every public query and action, including
root-originated calls, instead of treating bus DAC as its complete policy.

### 3.2 Bus object permissions

Reserve `/system/vmmgrd` and its descendants for the service before publishing
anything. Clients cannot preclaim or replace its members. Every property,
method and channel stays service-owned. Private members grant only the VM's
uid the required read/execute permission through explicit ACLs, plus trusted
service supervision rights. Do not chown a read-only property to the client:
the bus property owner can still write it. Public properties contain no VM
names, owner lists, images, command lines, request history or usage counts.

Check kernel-stamped credentials at method dispatch and again before a queued
operation commits. A cached bus/PID-to-uid map is not authority: a connection
can be inherited and callers can change credentials. Subscriptions retain
the bus core's credential and revocation semantics. If they do not meet the
required namespace/credential guarantees, private publication is gated off.

### 3.3 Creator lease and required native primitive

Every VM has exactly one creator lease, bound to both the initiating process
instance and its bus connection instance. Death of that process OR loss of
that connection revokes the lease, even if a child holds an inherited bus FD
or another same-uid process has been controlling the VM. A transient control
client's death does not revoke a VM created by another live client. There is
no detach, lease transfer, heartbeat renewal or adoption operation.

Before accepting Create, pin the pending call's kernel-authenticated process,
credential/user-namespace identity and connection, and install loss/death
notification atomically with checking that they are still live. The needed
generic ipcbus facility must resolve the caller from the service's live call
handle, not caller-provided numeric IDs. It must retain a process identity
across PID reuse, report already-dead peers, and let a lost notification be
reconciled through authoritative liveness. Credential/namespace changes that
invalidate the lease revoke it. Reuse the common lifetime implementation when
available; do not invent a virt-only process watcher or a competing bus ABI.

This is a hard integration gate. `pidfd_open(msg.pid)` after delivery, a
client-supplied pidfd, monitoring a client-selected name and polling
`kill(pid, 0)` cannot substitute for an authenticated pinned caller. Until
the generic facility is available, Create returns ENOTSUP and no VM runs.
The CLI that creates a VM therefore stays connected and alive as its owner;
short-lived CLI invocations may control an existing VM but cannot create a
detached VM accidentally.

## 4. Public ipcbus contract, version 1

### 4.1 Types, identity and recovery

Use STRING `S`, signed int64 INTEGER `I`, BOOL `B`, MAP, ARRAY, NULL and FD;
no floating-point IDs or pointer-shaped integers. Sizes/counts are nonnegative
and checked for overflow; IDs/revisions are positive and at most INT64_MAX.
Times are monotonic nanoseconds unless a field explicitly ends in `_ms` or
`_us`. All properties are client-read-only. Methods return status 0 with a
typed reply or negative errno, never success with an embedded failure.

`epoch:I` is a kernel-authenticated, nonreused service connection incarnation
within the current boot. Reboot invalidates every handle. VM `instance:I` and
operation IDs are allocated monotonically within that epoch, never reused;
names are display labels, not authority. All VM mutations include epoch and
instance; an old incarnation returns ESTALE. Path existence alone is not
proof of the same VM. Revision is per-object committed state revision.

Watch properties before reading their snapshot. Status is one MAP containing
the cross-field authoritative state. On LOST, sequence gap, UP/HANGUP or
epoch change, reread Status and query outstanding requests. Do not destroy a
VM merely because a lossy event was missed. Actual creator lease loss uses
section 3.3's authoritative identity, not a public observer's subscription.

Maximum encoded property/reply size is 32 KiB, also within the shared 48 KiB
design budget. Lists are paged, at most 64 rows; return EMSGSIZE rather than
truncate. Request IDs are nonempty ASCII strings of at most 64 bytes, unique
within the creator/control caller's pinned process and connection lifetime.
Unknown/duplicate keys, wrong types, embedded NULs and unsupported options
are rejected. No descriptor may be accepted after FD truncation.

### 4.2 Objects and members

| Object | Properties | Methods / channels |
| --- | --- | --- |
| `/system/vmmgrd` | `Info:{version:1,epoch,ready:B,platform_generation:I,features:[S]}` and `Platform:MAP` containing validated nonprivate guest-platform capabilities | `Create`, `List`, `GetLimits`, `FindRequest`; no public global VM event stream |
| `/system/vmmgrd/vms/<id>` | `Identity:{epoch,instance,owner_uid:I,name:S}`, `Status`, immutable `Configuration`, effective `Limits`, sampled `Usage:{sample_ns,cpu_ns,memory_bytes,pids}` | `Start`, `Stop`, `Destroy`; private receive-only `Events` |
| `/system/vmmgrd/operations/<id>` | `Status:{epoch,instance,revision,state:S,result:MAP-or-NULL,error:MAP-or-NULL}` | Owner-uid-only `Cancel`; no duplicate completion channel |

VM Status is
`{epoch,instance,revision,state,desired,active_operation:S-or-NULL,
last_exit:MAP-or-NULL,last_error:MAP-or-NULL}`. Last exit contains a bounded
kind, reason/code and monotonic timestamp. Errors contain a bounded stage,
positive errno and nonsecret message. Configuration contains only that VM's
validated guest layout and resource manifest, never raw descriptors or host pointers.
Operation and VM members are private even if their numeric path is guessed.

`Events` carries discrete `guest-exit`, `oom` and final `removed` facts:
`{epoch,instance,revision,sequence,monotonic_ns,kind,operation:S-or-NULL,
detail:MAP}`. Detail is bounded and excludes guest memory and host paths.
In this minimal native runtime, `oom` is emitted only after a worker-side
allocation failure is reported and its VM group is drained; manager admission
failures remain ordinary failed operations with `last_error.stage:manager`.
An authoritative cgroup/virt adapter may emit the same worker fact when its
OOM counter changes.
State changes, usage samples and operation completion are property watches,
not duplicate channel messages. Last exit/error remains in authoritative
Status/operation results so dropped events never lose the only diagnosis.
Kernel cgroup/virt event adapters consume their existing contracts without
copying legacy state-change broadcasts into this public channel.

### 4.3 Method schemas

| Method | Request | Success reply / effect |
| --- | --- | --- |
| `Create` | `{version:1,request:S,platform_generation:I,name:S,config:MAP,resources:MAP,images:MAP<S,FD>}` | `{vm:S,epoch,instance,operation:S}` after lease, budget and private records are installed; completion means created and stopped, not running |
| `List` | `{cursor:S-or-NULL,limit:I,epoch:I-or-NULL,revision:I-or-NULL}` | `{items:[{path:S,instance:I}],next:S-or-NULL,epoch,revision}`; authenticated uid filter before pagination; revision is that uid's collection revision |
| `GetLimits` | `{}` | `{epoch,policy_revision:I,limits:MAP,reserved:MAP}` for this uid only; reports effective finite admission limits |
| `FindRequest` | `{request:S}` | `{operation:S,vm:S-or-NULL,epoch,instance}` for the same authenticated caller lifetime, or ENOENT |
| `Start` | `{epoch,instance,request:S,expected_revision:I}` | `{operation:S}`; schedule boot of a created/stopped VM |
| `Stop` | `{epoch,instance,request:S,timeout_ms?:I}` | `{operation:S}`; bounded whole-VM stop and memory/backend release |
| `Destroy` | `{epoch,instance,request:S}` | `{operation:S}`; stop if needed, release everything, retain bounded tombstone |
| `Cancel` | `{epoch,instance}` naming the operation | NULL; best effort before commit, never reverses a completed action |

List cursors are service-issued, bound to uid/epoch/revision and cannot select
another uid. A changed collection returns ESTALE. Nonowners get EACCES on a
known private object; listings omit it. Missing objects return ENOENT and
retired incarnations ESTALE where a retained tombstone establishes identity.

Each accepted long action has states `pending,committed,failed,cancelled`.
`committed` means the requested postcondition is observed, not merely queued.
Within the 60-second retained history, the same caller-lifetime/request with
identical method, target and validated arguments returns the same operation;
changed arguments return EEXIST. This includes the same retained image file
identities, not merely reused integer FD slots. Call timeout is not rollback:
query FindRequest/Status before retrying. A failed undelivered Create reply
must revoke its provisional lease and roll back, leaving no orphan VM.

Keep at most 4 pending operations per uid, 16 globally, and 32 terminal
history entries per uid, 128 globally. Never evict pending work or unexpired
dedup history to admit more work; reject ENOSPC. A VM serializes transitions:
conflicting actions return EBUSY, except Destroy cancels/drains an in-flight
start and takes teardown precedence. A fresh Start on a running VM returns
EALREADY. Stop on a fully stopped VM and Destroy of a retained destroyed VM
complete idempotently. Authorization precedes state/error disclosure.
Cancel of a pending Create/Start unwinds its partial setup. Once Stop/Destroy
has begun fencing resources, Cancel returns EALREADY; it cannot abandon
teardown. Lease-death, OOM and supervisor cleanup are never client-cancellable.

### 4.4 Guest configuration and input authority

Version 1 config keys are `architecture:S="arm64"`, `cpus:I`,
`memory_bytes:I`, `memory_model:S="host"`, `format:S="raw"|"image"`,
`cmdline:S`, and `devices:[MAP]`. Guest addresses/layout and the DTB are
computed from the selected Platform by vm-host; arbitrary host addresses,
backend provider selection, CPU affinity outside policy and user DTBs are
not accepted. Name is a nonempty display label of at most 63 UTF-8 bytes,
without slash, NUL or control characters. Cmdline is at most 4095 bytes.
No autostart, restart command, path include or JSON merge directive is public.

`images` requires a readable regular-file `kernel` FD and permits an `initrd`
FD. They must be opened by the caller, which establishes filesystem access;
the privileged manager never opens a path supplied in config. Before any
guest instruction, the charged worker takes bounded immutable copies of
the selected image ranges, validates formats and computes the final layout.
Concurrent input mutation cannot change an already validated boot image;
oversize, truncated or inconsistent inputs fail. Retain snapshots for
stop/start, release source FDs after snapshot completion. Snapshot bytes are
included in the admission reservation and memory.max, not hidden in daemon
buffers. Initial Create may use up to two image FDs, well below IPCBUS_MAX_FDS.

Version 1 permits one in-kernel PL011 or NS16550 serial device with a null
backend and kernel-handled guest shutdown. Other devices, host files/block
devices, networks, stdio/PTY injection, shared/lent memory and passthrough
return ENOTSUP. vm-host's broader parser vocabulary is not an authorization
grant. Extend device types only with an explicit resource/permission contract
and negative tests; missing backends must not silently become null devices.

## 5. Resource policy and containment

These are proposed finite version-1 defaults. A trusted service policy may
lower them; client requests cannot increase ceilings or set unlimited/null
limits. Effective limits are the minimum of policy, ancestors, enforced
controller capability and kernel Platform. Do not advertise unsupported
CPU/memory/pids enforcement or infer it from counters alone.

| Resource | Per VM | Per uid | Global managed pool |
| --- | --- | --- | --- |
| Existing/reserved VMs, including stopped/creating | 1 | 2 | 8 |
| Reserved vCPUs | 1 default, at most 2 | 4 | 8 |
| Guest RAM | 2 MiB minimum, at most 128 MiB and Platform maximum; honor Platform alignment | Charged through memory reservation | Charged through memory reservation |
| memory.max reservation | `2 * guest_RAM + 64 MiB` default, at most 320 MiB | 640 MiB | 2 GiB |
| Aggregate CPU quota / period | 100000 / 100000 us | 200000 / 100000 us | 400000 / 100000 us |
| CPU weight | 100 | 100 | 100 |
| Tasks/threads | 32 | 64 | 256 |
| Open worker FDs | 64 | Enforced by each worker | Enforced by each worker |

`resources` accepts only `memory_max_bytes`, `cpu_quota_us`, `pids_max`;
omitted fields use the defaults above. CPU period/weight and aggregate
ceilings are service policy, not client-provided cgroup maps. Positive CPU
quota must satisfy the controller's minimum; pids_max is 1..32 but launch
fails if the chosen limit cannot fit required workers. Memory max must cover
RAM, retained image snapshots and a 64 MiB overhead reserve, with all sums
and alignment checked. Total input image snapshots are at most guest_RAM.
Image/DTB/stage-2/run-page/pinning allocation must fit that real limit;
the overhead reserve is an admission allowance, not proof against OOM.

Reserve VM count, vCPU count and the full memory.max atomically before
spawning. Count pending creates and stopped VMs; failed creates release once
after verified cleanup. Concurrent requests cannot overcommit per-uid or
global budgets. Exhausted admission returns ENOSPC; invalid ranges EINVAL
or ERANGE; denied authority EACCES; unsupported enforcement ENOTSUP.
Lowering trusted policy blocks new admission until existing reservations fit;
it never silently moves a live VM or loses its existing charges.

The native hierarchy is an empty service domain with two subtrees:
`payload` for the daemon, and `vms/u<uid>/v<instance>` for workers. The VM leaf
is one process domain containing its worker, helpers and all vCPU execution.
Per-uid and managed-pool ancestors enforce aggregate limits. The daemon's
payload has its own 128 MiB/64-task budget outside every VM's limits; the
service ancestor must leave headroom for both payload and managed pool.
Do not put processes in distribution groups with domain controllers enabled.

`user/esysmgr/units/vmmgrd.yaml` starts `/bin/vmmgrd` as a foreground service
with startup-pipe readiness, logging, bounded restart and an explicit native
cgroup delegation/scope grant. Ordering requires bus policy, usable virt
Platform, caller lifetime support and CPU/memory/pids controllers before ready.
Use esysmgr's native unit resource schema from the cgroup contract; do not
pretend the inspected base already parses those keys. Delegation is only
the service's subtree, never all kernel writes or caller-selected host PIDs.

Launch ordering is mandatory: create groups; enable required ancestor
controllers; SetLimits; subscribe and snapshot State/EventsState; acquire
OpenDirectory; create worker with clone3 INTO_CGROUP. A staged pre-exec gate
may instead attach a pinned blocked child with AttachPidfd before releasing
it. Any failed step kills/reaps the blocked child and unwinds; no uncontained
fallback, cgroupfs writes or procfs discovery. Include memory.oom_group=true.
Translate CPU microseconds once to the native CpuLimits nanosecond schema.

VM RAM, image staging, pinning, stage-2 objects, run pages and attributable
backend allocations charge the VM memcg even when allocation executes in a
kernel callback. Keep explicit owner references where ambient current-task
accounting is insufficient, including `core/{vm,memory,user-memory,managed}.c`.
The kernel vCPU workers in `vcpu-bus.c` and provider run paths must execute
under that VM's CPU quota and accounting. A shared uncharged kernel worker
or a wall-time Usage counter does not satisfy this requirement. Retain the
charge owner until last unpin/free, uncharge exactly once, and prohibit live
group migration from transferring charges or evading a limit.

## 6. Lifecycle and reclamation

VM states are `creating,stopped,starting,running,stopping,failed,
destroying,quarantined,destroyed`. Desired is `stopped,running,destroyed`.
Create commits stopped after validation, immutable input capture and contained
worker preparation; it executes no guest instructions. Start creates a fresh
kernel incarnation and boots the prepared image. Stop fences new runs,
cancels outstanding MMIO/run requests, stops all vCPUs, unregisters device/IRQ
bindings, reclaims guest memory and closes kernel VM resources. It retains
only bounded configuration/image snapshots and its stopped reservation.
Restart after Stop reconstructs a fresh kernel VM; it does not assume that a
native provider supports Reset. It is a cold boot, not suspend/resume.

Start/stop/destroy commit only after the worker reports the corresponding
postcondition and the manager verifies its identity and resource state.
Use kernel VM epochs to reject stale run completions after a restart.
Do not hold bus/global VM locks while waiting for worker/kernel completion.

Stop's default timeout is 5000 ms, accepted range 1..10000 ms. At the deadline,
escalate to native recursive Kill and join the worker; a timed-out stop is
not reported as a successful graceful stop. Enforced deadlines and waiting
for events are protocol behavior, not retry loops hiding a failed test.
Guest exit or worker failure never auto-restarts in version 1.
An ordinary guest shutdown follows Stop cleanup and commits stopped while
retaining last_exit and prepared inputs. A failed Start unwinds its partial
kernel incarnation and commits failed; only Stop (to recover stopped) or
Destroy is then accepted. An unexpected worker exit or OOM triggers full
destruction below rather than leaving a prepared worker falsely available.

Client lease death, Destroy, worker exit, OOM and daemon shutdown converge on
one reference-counted, idempotent teardown path:

1. Revoke further controls, mark desired destroyed, cancel pending start,
   and fence the worker's command/run generation.
2. Request virt Stop, cancel/wait for active runs and MMIO replies, then
   remove IRQ/ioevent/device registrations and reclaim/destroy kernel state.
3. Kill remaining worker/helper descendants through the retained VM cgroup
   identity, reap the worker and wait for populated=false. A direct child
   wait alone does not establish that double-fork helpers are gone.
4. Confirm VM capabilities/run mappings/pins/backend charges have drained;
   close snapshots and lease watches, remove empty groups bottom-up, and
   release admission reservations exactly once.
5. Commit destroyed, emit the removal event, and retain a private tombstone
   and terminal operation for 60 seconds. Keep only VM Status/Destroy and
   operation Status/Cancel members during that query window.

If pidfd_open fails after fork, release kills and synchronously waitpid()s the
worker before draining its group, unlinking the owner-death watch and clearing
the slot. Runtime sweep still checks waitpid() when the owner-dead flag is set,
so that flag cannot skip child reaping.

Steps whose ordering depends on a backend keep ownership until the backend
acknowledges reclamation. If memory cannot be safely returned, state is
quarantined, reservations/charge references remain held, and the operation
fails; never label an unsafe reclaim as destroyed or reuse its memory.
OOM kills only that VM's group; the manager and sibling VM remain usable.
LOST on cgroup/virt observations causes authoritative resnapshot with
Instance validation and preserves the VM record and reservations meanwhile.

Daemon death closes worker control, and workers fail closed. Kernel bus-loss
and owner-capability cleanup must also retire each kernel VM. esysmgr owns
the containing service subtree and kills/drains all descendants before
restarting the daemon. No new daemon adopts old workers by PID or path;
startup reconciles delegated group instances and refuses ready if old
resources cannot be proven drained. Epoch change invalidates all old clients.

## 7. Relationship to kernel virt and legacy frontends

The worker calls `/kernel/virt` Create and its returned VM object's Configure,
MemoryAllocate/Write, CreateCPU, Boot, Stop, Reclaim and Destroy methods.
It retains the kernel owner FD in the creating address space for every call.
Only trusted workers consume vCPU SHM/eventfds using
`include/stdc/aux/ipcbus-virt.h`. Do not relay native run pages as public
management properties or implement a second hypervisor interface.

`aux_virt_*` and `AUX_VIRT_*` in `include/stdc/aux/virt.h` describe the existing
ioctl compatibility frontend. Preserve existing ABI checks for remaining
compatibility tests; new vmmgrd/vmctl paths do not open `/dev/virt`,
`/dev/gunyah` or `/dev/kvm`. Linux `/dev/kvm` remains a compatibility frontend
over the same virt core, not the public service API. Raw frontend access is
privileged and must not let a managed client bypass uid policy or reservations.

Fold reusable legacy boot/exit/device handling into the worker/vm-host support
where needed. Move legacy fixture assertions to ktests/test-only support and
update their initramfs/suite entry points. Remove the standalone virt-vmm
KIFS/install target; do not rename its root ioctl program and call that a
manager. Any retained command alias dispatches to the same daemon/client
authorization path. Production adds one vmmgrd binary, no second vm-host VM
manager. Preserve valid Gunyah/native compatibility coverage while reporting
model-based tests separately from real guest execution.

## 8. Implementation order and acceptance gates

Implement in bounded slices:

1. Integrate generic authenticated caller lifetime/identity, native cgroup
   delegation/launch and real CPU/memory/pids enforcement. Unit-test failures
   at every setup step before enabling Create.
2. Add the service/unit, private objects, uid checks, atomic admission and
   operation/tombstone management. Exercise with a deterministic fake backend
   for fault injection; do not claim guest execution from those results.
3. Integrate the real worker and vm-host helpers, owner charging and teardown;
   migrate the standalone binary/fixtures without a compatibility bypass.
4. Boot under QEMU with KVM acceleration and run a real guest through Create,
   Start, Stop, Start again and Destroy. The machine must expose the execution
   level required by the arm64 virt provider. Record the actual QEMU command,
   acceleration, host architecture and provider; a TCG run or Gunyah logic
   model does not satisfy the requested KVM execution gate. Inability to get
   that environment is unverified work, not permission to substitute a model.
5. Run focused regressions and the full existing suite with the dispatch
   rules' O= build, full_defconfig, fixtures/providers, ADB_KEYS and
   RUN_TEST_GROUPS=all. Preserve unrelated assertions and fix regressions.

The approved staging order permits slice 2 before the shared lifetime
dependency in slice 1 is ready. In that stage, exercise admission and private
objects with a test-only fake backend; public Create returns ENOTSUP and
spawns no worker. The common ipcbus death-notification work owns caller
lifetime support. Record native cgroup gaps rather than substituting
compatibility files. Real creation remains gated on all required primitives.

### 8.1 Required evidence

| Test group | Required checks |
| --- | --- |
| Real lifecycle | No guest execution before Start; guest execution/known exit evidence after Start; Stop ends execution; second Start is a cold boot; Destroy removes kernel VM, FDs, helpers, groups, pins and reservations. |
| Creator death | Kill creator during create, start, active run, pending MMIO, stop and reply delivery; close its bus; retain inherited descriptors in a child. Each loses exactly its own lease and leaves zero orphan VMs. A short-lived noncreator controller does not kill the creator's VM. |
| Every denied route | Distinct uid A/B: B cannot read/watch A's private properties/events/operations, cancel its operations, find its requests or start/stop/destroy its VMs. A's list excludes B. Test all methods individually with guessed paths, passed unrelated FDs and forged payload identities. |
| Same uid and privilege | A second same-uid process can control but cannot adopt a lease; uid 0 ordinary methods have no cross-uid override; noninitial namespace uid 0, changed credentials and a stale/recycled PID do not acquire authority. |
| Policy and input | Deny reserved-name spoofing, client property writes, revoked grants, raw kernel/frontend access, unapproved devices/paths/commands, malformed/oversize maps and truncated FDs. No failed request changes VM state or consumes resources. |
| Limits | Boundary/overflow and simultaneous creates enforce VM/vCPU/memory aggregate reservations; measure real CPU throttling, pids denial and OOM. Guest RAM/stage-2/run-page/backend charges survive group-move attempts; unpin/destroy restores baseline. Manager/sibling survive one VM's OOM. |
| Races and recovery | Lease death versus successful reply; destroy versus start/exit; duplicate/changed request; retained timeout query; credential change; worker/daemon crash; LOST and group Instance replacement; stuck provider quarantine. No double-uncharge, stale control, unsafe reuse or hidden retry. |
| Packaging and compatibility | Exactly one production manager; vm-host parser/layout tests pass; kernel owner-FD/mm/uid negative tests and Linux KVM compatibility still pass. Test-only legacy behavior cannot open a production authorization bypass. |

Keep tests in `user/vmmgrd/tests/` with `cgroup.c` for placement/accounting and
dedicated ownership/lifecycle/fault-injection tests. Integrate the user tests
through ktests and `utils/run-tests.sh`; kernel hooks belong to the relevant
existing virt/cgroup tests. Assert resource baselines using native identities
and counters, not only log strings. Every policy denial must assert the
expected errno and unchanged state/resource totals.
Real execution evidence includes a deterministic guest-written progress
marker and expected guest shutdown. A test-only worker/kernel observer may
inspect that marker; do not add a public guest-memory-read bypass for tests.

Design-only evidence as of 2026-11-15: sources and recovered fragments were
inspected. Implementation, build, QEMU/KVM guest boot, lifecycle, permission
denials, limits and physical hardware are **未验证**. No suite result or READY
status is claimed by this document.
