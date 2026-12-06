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

## Durable transaction journal

The service owns the journal; modules query state through `action_state` and
cannot edit records. A transaction is bound to its install UUID, SHA-256 of the
exact verified manifest envelope, its signing sequence, active and target
slots, stable LUN0 device identity, and signed plan. The host checks them
again on resume and before
every mutation. One transaction may mutate a device at a time. The journal must
live on durable storage outside the regions the plan can alter; if this cannot
be guaranteed, installation fails before the first mutation. It contains no
keys, tokens, signed URLs, or serial numbers.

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
| 1 | binding fields above | Begin transaction, exactly once. |
| 2 | `item`, `action` | Intent, durable before a mutation. |
| 3 | `item`, `action` | Operation completed and storage flushed. |
| 4 | `item` | Readback against the plan passed and is durable. |
| 5 | `state`, and `code` for a terminal state | State transition: `running`, `interrupted`, `aborted`, `completed`, or `failed`. A terminal state carries the result `code` in the same record, so no cut leaves one without the other; a non-terminal state must not carry one. |
| 6 | none | Retired; the record is rejected. |
| 7 | `item`, `action` | Intent for a non-mutating verification. |
| 8 | event object | Persist an event with `seq` equal to this record's sequence. |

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
