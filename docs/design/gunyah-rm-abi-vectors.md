# Gunyah RM ABI golden vectors

This document records the W0 wire facts used by the common RM v1 parser.  The
modern values come from `gunyah/gunyah_hypercall.c` and
`gunyah/rsc_mgr_rpc.c` in the reference tree; the downstream values come from
the corresponding `gunyah61/` files.  The vectors are also asserted by the
`gunyah-rpc` selftest.

## Hypercall IDs

The reference wrappers use SMCCC 64-bit calls (`type=fast`, `owner=vendor
hyp`, function number shown in the low 16 bits).  Both wrappers provide the
common calls below:

| operation | modern and downstream reference ID |
| --- | --- |
| identify | `c6008000` |
| bell send | `c6008012` |
| bell set mask | `c6008015` |
| message queue send | `c600801b` |
| message queue receive | `c600801c` |
| vCPU run | `c6008065` |
| address-space info area | `c600806a` |

Modern-only reference calls are address-space map/unmap `c600802b`/
`c600802c`, VMMIO range `c6008060`, memory-extent donate `c6008061`, and
address-space modify pages `c6008069`.  The downstream reference does not
provide these wrappers.  This kernel's downstream compatibility entry points
use raw HVC IDs `6000` (identify), `6012` (bell), `601b`/`601c` (message
queue), and `6065` (vCPU run); these entry IDs are kept separate from the
reference SMCCC constants.

| capability | modern reference | downstream reference |
| --- | --- | --- |
| identify, bell, message queue, vCPU | yes | yes |
| direct HVC message queue wrapper | yes | no; mailbox-backed wrapper |
| info-area discovery call | yes | yes (wrapper retained) |
| memory extent/address-space resources | yes | no |
| address-space map/unmap, VMMIO, donate, modify pages | yes | no |
| RM share/lend/reclaim and VM lifecycle RPCs | yes | yes |
| demand paging/address layout/auth image/get log RPCs | yes | no |

## RM IDs and status values

Both implementations use the RM v1 envelope: an 8-byte little-endian header
in a 240-byte packet, 232 bytes per fragment, and at most 62 continuation
fragments.  Common VM IDs are:

```
ALLOC 56000001  DEALLOC 56000002  START 56000004  STOP 56000005
RESET 56000006  CONFIG 56000009    INIT 5600000b  RESOURCES 56000020
GET_VMID 56000024  BOOT_CONTEXT 56000031
```

The modern set additionally defines AUTH `5600000a`, FIRMWARE_MEM
`56000032`, DEMAND_PAGING `56000033`, ADDRESS_LAYOUT `56000034`, and GET_LOG
`00000005`.  Memory calls are LEND/SHARE/RECLAIM/APPEND
`51000012/51000013/51000015/51000018`; VM status and memory notifications are
`56100001/56100008` and `51100011/51100012/51100013`.

RM errors are OK `0`, unimplemented `ffffffff`, then NOMEM/NORESOURCE/DENIED/
INVALID/BUSY/ARGUMENT_INVALID/HANDLE_INVALID/VALIDATE_FAILED/MAP_FAILED/
MEM_INVALID/MEM_INUSE/MEM_RELEASED/VMID_INVALID/LOOKUP_FAILED/IRQ_INVALID/
IRQ_INUSE/IRQ_RELEASED `1..17`.  Hypercall queue-empty and queue-full status
values are `60` and `61`.  VM status values are no-state/init/ready/running/
paused/load/auth/init-failed/exited/resetting/reset/reset-failed
`0/1/2/3/4/5/6/8/9/10/11/12`.

Resource entry records are 44 bytes.  The fields are type (0), reserved (1),
partner VMID (2), resource handle (4), label (8), capability (12), IRQ
handle (20), virtual IRQ (24), base (28), and size (36).  Types are bell TX/RX
`0/1`, message queue TX/RX `2/3`, vCPU `4`, memory extent `9`, and address
space `10`.

## Share request vectors

The sample uses memory type `1`, append flag `2`, label `0x11223344`, ACL
entries `{0x0123, 0x07}` and `{0x0045, 0x04}`, regions
`(0x100000000,0x2000)` and `(0x400000000,0x3000)`, and an empty attribute
section.  Both vectors are 60 bytes; the bytes are equal for this valid small
count, while the count field layout remains ABI-specific.

Modern (`__le16 n_entries`, `__le16 padding`):

```
01 00 02 00 44 33 22 11 02 00 00 00 23 01 07 00
45 00 04 00 02 00 00 00 00 00 00 10 00 00 00 00
00 20 00 00 00 00 00 00 00 00 00 04 00 00 00 00
30 00 00 00 00 00 00 00 00 00 00 00
```

Downstream (`__le32 n_entries`):

```
01 00 02 00 44 33 22 11 02 00 00 00 23 01 07 00
45 00 04 00 02 00 00 00 00 00 00 10 00 00 00 00
00 20 00 00 00 00 00 00 00 00 00 04 00 00 00 00
30 00 00 00 00 00 00 00 00 00 00 00
```

The structural width discriminator is `78 56 00 00` for a modern ACL
section and `78 56 34 12` for a downstream ACL section.  That discriminator
is not a valid request count; it prevents the two layouts from being silently
treated as interchangeable when a future codec validates bounds.

## Resource, config, paging, and layout vectors

Resource response entry (44 bytes):

```
04 00 01 00 78 56 34 12 f0 de bc 9a ef cd ab 89
67 45 23 01 40 30 20 10 2a 00 00 00 00 00 00 00
01 00 00 00 00 00 20 00 00 00 00 00
```

The config-image request (40 bytes) is VMID `0x1234`, auth mechanism `2`,
handle `0xabcdef01`, image offset/size `0x1000/0x200000`, and DTB
offset/size `0x400000/0x10000`:

```
34 12 02 00 01 ef cd ab 00 10 00 00 00 00 00 00
00 00 20 00 00 00 00 00 00 00 40 00 00 00 00 00
00 00 01 00 00 00 00 00
```

Modern demand-paging and address-layout requests are 24 bytes each:

```
34 12 00 00 01 00 00 00 00 00 00 80 00 00 00 00
00 20 00 00 00 00 00 00

34 12 00 00 01 00 00 00 00 00 00 40 00 00 00 00
00 00 10 00 00 00 00 00
```

These bytes are facts from the reference declarations.  They do not enable a
modern-only operation on the downstream ABI; capability dispatch remains a
later adapter/codec task.

## Qualification record

Runtime qualification records one row for each entry (`SMCCC`, `raw`), RM wire
profile (`common-v1`, `modern`, `6.1`), source (`info-area`, live mainline DT,
live downstream DT, boot-info DTBO), and transport (`direct-msgq`, `mailbox`).
Each row records build and FDT hashes, firmware identity, feature words,
capability pair, IRQs, GET_VMID status, inventory validation, empty VM
allocation/deallocation, and remaining ownership state. A row without matching
firmware is **未驗證**; model or QEMU results do not satisfy the firmware row.

The guest gate requires a guest-generated RAM result, then STOP/RESET, RM parcel
reclaim, SCM owner restoration, IRQ retirement, and a second create/boot/teardown.
Unsupported bell or MMIO capabilities are recorded as **不適用**, while a
firmware-advertised but unexecuted resource is **未驗證**.
