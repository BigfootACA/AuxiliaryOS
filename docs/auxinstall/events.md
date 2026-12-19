# Installer service contract, draft version 1

This document specifies the service-owned event stream, module host ABI, and
transaction journal. Manifest and provider formats are defined separately by
libauxinstall. These interfaces are a draft and must be versioned together.

## Command event stream

Every command writes UTF-8 JSON objects, one per line, on stdout, including
errors. A line is at most 8192 bytes including its newline. JSON strings are
escaped normally, including control characters; strings have at most 4096
UTF-8 bytes before escaping. stderr is diagnostic only. Unknown object fields
must be ignored, but unknown event types or versions must not be interpreted as
success. A command emits exactly one final `result` event when it can write to
stdout. Loss of the stream is not evidence of success; reconnect for status.

Every event has `v:1`, `t`, `seq` and `install_id`. `seq` is a nonnegative
integer, increasing within a transaction; persisted transaction events receive
their sequence only after the corresponding journal record is durable.
Preflight or errors before an install id is known use `install_id:null` and a
command-local sequence. Otherwise the id is the canonical lowercase UUID.
Sequence gaps are permitted after reconnection and do not imply lost writes.

* `step`: `id` is one of `preflight`, `prepare`, `partition`, `write`, `verify`,
  `windows`, `set_active`, `complete`; `state` is `pending`, `running`, `done`
  or `failed`. A step may recur for different plan items. Optional `item` is
  the unsigned plan-item index.
* `progress`: `done` and `total` are unsigned 64-bit byte counts with
  `done <= total`; both are zero when the total is unknown. Optional `item`
  identifies the plan item. Counts describe the current operation, not an
  assertion of durable verification. Receivers must preserve 64-bit integers
  without rounding, including when running in JavaScript.
* `log`: `level` is `debug`, `info`, `warn` or `error`; `msg` is a string.
  Never include keys, tokens, signed URLs or unmasked serial numbers.
* `result`: `ok` is a boolean and `code` is the exit code below. `ok` is true
  exactly when `code` is zero. Optional `message` is a safe diagnostic.

```json
{"v":1,"t":"step","seq":1,"install_id":"00112233-4455-6677-8899-aabbccddeeff","id":"write","state":"running","item":0}
{"v":1,"t":"progress","seq":2,"install_id":"00112233-4455-6677-8899-aabbccddeeff","item":0,"done":1048576,"total":2097152}
{"v":1,"t":"log","seq":3,"install_id":"00112233-4455-6677-8899-aabbccddeeff","level":"info","msg":"Write verified"}
{"v":1,"t":"result","seq":4,"install_id":"00112233-4455-6677-8899-aabbccddeeff","ok":true,"code":0}
```

Process exit codes: 0 success; 2 usage; 3 manifest or signature; 4 device or
module incompatibility; 5 policy rejection; 6 provider, storage or other I/O;
7 readback or content verification; 8 concurrent transaction; 9 journal or
recovery state; 10 module load, ABI or execution; 11 aborted; 12 internal
failure. A successful abort command returns 0 and persists an aborted
transaction result of 11. A result event and process exit code agree for the
command; status reports the persisted transaction result separately.

## WASM host ABI

The service also emits the report attestation described below. Modules
cannot emit an attestation or access the report key.

The module exports `aux_install_main` with signature `(i32) -> i32`. Its
argument is ABI version 1; it returns zero on success or a negative host error.
All imports come from module `auxinstall`; WASI, network, process, arbitrary
filesystem, and raw device imports are unavailable. The host rejects unknown
imports, incompatible signatures, unsupported ABI versions, unsupported module
declarations, and any module which has not passed the applicable manifest,
signature, decryption and hash checks. Module execution is resource bounded.

The installer service owns the WAMR runtime. It calls
`wasm_runtime_full_init()` once per process with
`Alloc_With_Allocator` and `Mode_Interp`, before registering host symbols or
loading a module. The callbacks receive the WAMR allocation usage: runtime
objects use `Alloc_For_Runtime`, while linear memory uses
`Alloc_For_LinearMemory`. Runtime initialization supplies malloc, realloc and
free callbacks backed by the service allocator; it does not use the platform
`os_malloc` or `os_realloc` hooks. Linear memory growth calls the realloc
callback and deallocation calls free with the linear-memory usage. A module
does not initialize or destroy WAMR. A restricted helper that executes a
module starts a fresh process and performs the same initialization before
loading it; it does not reuse the parent's runtime state.

WASM failures retain a phase code and detail. Runtime initialization, module
loading, memory allocation, instantiation, entry validation, host action and
execution trap failures are reported in an error log event before the final
result event; the process exit code remains `10` for module failures.

All pointer arguments are unsigned offsets into the module's single wasm32
linear memory, never host pointers. The host checks the entire range for
overflow and bounds before use, copies inputs before side effects, and never
retains a guest pointer across calls. Strings are explicit-length UTF-8 without
NUL; names are at most 4096 bytes. Output integers are little-endian: handles
and lengths are u32, file size is u64, action state is u32. Reads are bounded
to 1 MiB per call. Host errors are negative values from `host-api.h`; zero is
success. Any unlisted value is an error, never success.

| Import | WASM signature | Meaning |
| --- | --- | --- |
| `version` | `() -> i32` | Return 1. |
| `command` | `() -> i32` | Return 1 preflight, 2 install, or 3 resume. |
| `file_open` | `(i32,i32,i32,i32) -> i32` | Name offset/length, output handle and size offsets. Open only a manifest-authorized auxfs name. |
| `file_read` | `(i32,i64,i32,i32,i32) -> i32` | Handle, offset, buffer offset/capacity, output length offset; zero length means EOF. |
| `file_close` | `(i32) -> i32` | Close the handle. Handles are scoped to this instance. |
| `action` | `(i32,i32) -> i32` | Action and signed-plan item index; run only an authorized operation. |
| `action_state` | `(i32,i32) -> i32` | Plan item and output state: 0 pending, 1 intended, 2 completed, 3 verified. |
| `request_set_active` | `() -> i32` | Request the plan's slot; the host enforces the verification and policy gates. |
| `event` | `(i32,i32,i32,i32,i64,i64) -> i32` | Kind, subtype, text offset/length, done and total. |

Action values are defined in `host-api.h`: partition, write and verify image,
wipe or shrink userdata, apply Windows, write ESP, install drivers and write a
boot entry. Each acts on an index in the verified plan; the module cannot supply
arbitrary paths, offsets, device identities or slots. The host independently
enforces inactive slot, LUN0 userdata boundary, denylist, plan bounds and
current disk identity for every mutation. Preflight cannot mutate. An
unsupported action fails closed. Userdata wipe includes the approved metadata
handling; shrink stays unavailable until its required verification is complete.
Windows parsing runs in the required restricted process.

Event kind 1 uses `subtype` as the step state and `text` as the exact step id;
kind 2 uses `done`/`total` as bytes and requires zero subtype and empty text;
kind 3 uses `subtype` as log level and `text` as the message. Unused arguments
are zero. The host validates all values and owns the final result event: a
module cannot claim successful verification or a successful transaction.

## Restricted parser helper

The service uses `aux_install_helper_spawn()` for native parsers such as
wimlib and ntfs-3g. Its caller supplies an absolute executable path, argv,
environment, one dedicated non-root uid/gid pair, and every descriptor the
child is allowed to inherit. The helper rejects uid or gid zero and duplicate
or invalid descriptors. Before `execve`, the child calls `setgroups(0, NULL)`,
`setresgid(gid, gid, gid)`, `setresuid(uid, uid, uid)`, and
`prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)`, then closes every descriptor except
the supplied list. Supplied descriptors have `FD_CLOEXEC` cleared so they are
available to the parser; no other descriptor survives exec. The spawn call
waits for the exec handshake and returns the setup or exec errno, while the
child pid is returned only after a successful exec. The caller reaps it with
`aux_install_helper_wait()` and must validate its exit status.

Host actions use the same extension point. An extension object registers a
handler with `aux_install_host_action_register()` from its constructor or
service setup code. Action numbers below
`AUX_INSTALL_HOST_ACTION_EXTENSION_MIN` are reserved by the service, and a
number can be registered only once. The core calls
`aux_install_host_action_dispatch()` before its built-in write and verify
handlers; an unregistered action returns `AUX_INSTALL_HOST_E_UNSUPPORTED` and
the core continues with its built-in dispatch. A registered handler receives
an `aux_install_host_action_context`, containing the current item, a service
owned ESP directory fd, and getters for the verified boot metadata and the
current signed source artifact. The boot getter returns the disk GUID, target
partition GUID, ESP partition GUID, ESP partition number (the one-based Linux
partition number), ESP start LBA, ESP size in LBAs, and the already opened
target partition fd. For `INSTALL_DRIVERS`, `item` remains the signed
`driver-pack` item and `windows_target_partition_fd` is the separately opened
target fd for the signed `windows-image` item. The source getter returns the
current artifact's read-only plaintext fd and its signed `plain_size`. The
auxfs provider verifies the provider bytes against `cipher_sha256` before the
mount is exposed, then authenticates or decrypts each plaintext read. All
returned fds are borrowed service-owned descriptors: handlers must not close
them, mount from them, or retain them after the callback returns. The handler
must use `openat()` on the ESP fd and must not mount, open a device, or infer a
device path. The service accepts the ESP only when the signed plan names the `esp`
partition, the GPT entry is unique, and the mounted directory is root-owned
with mode 0700. A non-OK handler result makes the transaction interrupted.
This lets a Windows action file register `APPLY_WINDOWS`, `WRITE_ESP`,
driver, and boot handlers without changing the core action switch.

## Durable transaction journal

The service owns the journal; modules query state through `action_state` and
cannot edit records. A transaction is bound to its install UUID, SHA-256 of the
exact verified manifest envelope, its signing sequence, active and target
slots, stable LUN0 device identity, and signed plan. The host checks them
again on resume and before
every mutation. One transaction may mutate a device at a time. The journal must
live on durable storage outside the regions the plan can alter; if this cannot
be guaranteed, installation fails before the first mutation. It contains no
keys, tokens, signed URLs, or serial numbers. The completed manifest version
floor is stored at `/auxos_meta/auxinstall/version-floor` as a 48-byte
`AUXFLOOR` record: eight magic bytes, a big-endian u64, and the SHA-256 of the
first 16 bytes. A missing, malformed, truncated or unreadable floor fails
closed and rejects a new transaction. First install requires an explicitly
provisioned valid record containing zero.

Version 1 is an append-only sequence of records. All integers are unsigned
little-endian. Each record is a 24-byte header followed by UTF-8 JSON payload:
four ASCII bytes `AUXJ`, u16 version 1, u16 type, u32 payload length (maximum
65536), u64 sequence (starting at 1, strictly increasing), and u32 CRC32C of
the first 20 header bytes followed by the payload. CRC32C uses reflected
polynomial 0x82f63b78, initial and final XOR 0xffffffff. The entire header and
payload must be written completely and `fdatasync` or equivalent must succeed
before the record is durable. Creation and any atomic replacement also require
syncing the containing directory. Never acknowledge an intent or result before
it is durable.

Payloads are JSON objects; duplicate keys, invalid UTF-8, missing mandatory
fields, integer overflow, unknown versions and unknown record types fail
closed. The first record has type 1, with `install_id`, `manifest_sha256`
(64 lowercase hex), `manifest_version` (positive u64 signing sequence),
`active_slot`, `target_slot` and `device_id` (stable opaque non-secret identity).
Slots are `a` or `b` and must differ. The record types:

| Type | Payload | Meaning |
| --- | --- | --- |
| 1 | binding fields above | Begin transaction, exactly once. `version` is the signed manifest version. |
| 2 | `item`, `action` | Intent, durable before a mutation. |
| 3 | `item`, `action` | Operation completed and storage flushed. |
| 4 | `item` | Readback against the plan passed and is durable. |
| 5 | `state`, and `code` for a terminal state | State transition: `running`, `interrupted`, `aborted`, `completed`, or `failed`. A terminal state carries the result `code` in the same record, so no cut leaves one without the other; a non-terminal state must not carry one. |
| 6 | none | Retired; the record is rejected. |
| 7 | `item`, `action` | Intent for a non-mutating verification. |
| 8 | event object | Persist an event with `seq` equal to this record's sequence. |

For a new transaction the service requires `version` to be greater than the
durable floor before it writes type 1. Preflight and an in-progress install do
not update the floor. Resume accepts exactly the version in its type-1 record
when the install id matches; a different transaction must again be greater
than the floor. After the type 5 `completed` record with its result is durable,
the service writes the version to `version-floor`, syncs it, then syncs its
containing directory. The floor is never lowered by abort, failure, or resume.
A new install is admitted only when the journal is empty or its transaction is
terminal; otherwise it fails with the transaction exit code 9 and the
transaction must be resumed or aborted. For a terminal journal the service
first applies the floor of a `completed` transaction whose floor update was
cut short, then writes an empty journal beside the old one, syncs it, renames
it over the old one and syncs the directory, so a power cut leaves exactly one
of them.

An intent lacking completion represents an uncertain operation, never a
completed write. Recovery must revalidate the device, GPT and content and use
the underlying manager's recovery protocol; do not blindly replay uncertain GPT
or destructive operations. Completed writes without record 4 require readback
again. A truncated final record is discarded only after preserving the last
complete durable prefix; a CRC mismatch, gap, invalid transition, conflicting
binding or corruption before the tail fails closed. Abort durably records the
terminal state and result, stops further operations and never switches slots;
it does not promise to undo already completed writes.

Set-active is a host-owned mutation, never a module-selected slot. The host
first confirms that every required write in the plan was flushed and verified,
all transaction and boot-control constraints hold, and the current slot has
not changed. It then journals and syncs an intent before changing boot control,
reads it back, and journals completion before reporting success. For this
operation type 2 and 3 use `action:10` and `item:0`; it is not a guest-callable
action. On interruption the service reads boot-control state and resolves the
intent safely before continuing or reporting completion.

On success, the service also updates the durable manifest version floor
before returning. The [manifest specification](manifest.md) defines the
update order and resume checks.

## Report attestation

The root installer service emits an `attest` event at the end of
preflight and immediately before the final installation `result`
event. Use the corresponding command's result code and current durable
journal sequence. Use journal sequence zero before the journal exists.
The attestation uses its own event sequence and a non-null install id.
The next result event retains the normal event format.

```json
{"v":1,"t":"attest","phase":"result","seq":24,"install_id":"00112233-4455-6677-8899-aabbccddeeff","board_serial_sha256":"<64 lowercase hex digits>","result_code":0,"journal_seq":23,"mac":"<64 lowercase hex digits>"}
```

Compute HMAC-SHA-256 with the raw 32-byte report key from sealed stage2.
Concatenate the following bytes in order with no padding.

| Width | Value |
| ---: | --- |
| 10 | ASCII `AUXATTEST1` |
| 1 | Phase, 1 for `preflight` or 2 for `result` |
| 16 | Install UUID bytes in canonical network order |
| 32 | SHA-256 of the original UTF-8 board serial bytes |
| 4 | Signed i32 result code in big-endian two's complement |
| 8 | u64 big-endian durable journal sequence |
| 8 | u64 big-endian event sequence |

Encode the digest and MAC as lowercase hexadecimal in the event. The
receiver reconstructs the byte string from the parsed fields and checks
the MAC with the report key for that install id. Preserve both sequences
as unsigned 64-bit integers.
