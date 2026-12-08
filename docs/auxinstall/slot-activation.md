# Verified slot activation API

`aux_slot_activate_verified()` is the W-A service boundary for the final
AuxiliaryOS slot selection. The service supplies the target suffix (`a` or
`b`), the 16-byte install transaction id, the SHA-256 digest of the signed
manifest, and the five partition rows that have completed `VERIFY_IMAGE`:
`boot`, `init_boot`, `vendor_boot`, `dtbo`, and `vbmeta`. Each row contains
the verified image length and digest plus the complete GPT partition length
and full-partition SHA-256.

The production request also supplies the device path. The library resolves
the UFS block object, opens the durable `auxos_meta` transaction journal, and
owns GPT, firmware, and UFS boot-LUN operations. A test may inject the
transaction operations through the optional `operations` member; a production
caller never implements GPT or UFS callbacks.

Before changing GPT attributes or `bBootLunEn`, the library reads and checks
all five target ranges against the request. The target must already be staged
inactive and unbootable by `bootctrl stage-verified`. It then uses the existing
verified-activation planner and transaction runner, preserving the Android
fallback until GPT and UFS readback complete.

## Idempotence and recovery

The transaction journal has a durable `AUXACT1` record after the firmware
records. It binds the target slot, install id, and manifest digest. The record
is written as `PENDING` before the first slot mutation and becomes `COMPLETE`
only after the transaction's terminal journal record is durable. A repeated
request with the same id and digest after completion returns `0` and sets
`already_done=true`.

A different id while `PENDING` returns `EBUSY`. The same id resumes from the
existing slot journal; if the process stopped before that journal existed, the
library rechecks the old GPT/LUN state and starts the transaction from its
durable pending record. A different digest or target for an existing id is
invalid. A completed record for a different id may be replaced by a new
pending transaction.

The public function returns positive `0`, `EBUSY`, `EINVAL`, `EIO`, or
`ENOTSUP`. Malformed ids, digests, target suffixes, or partition rows return
`EINVAL`; a missing A/B/UFS backend or `auxos_meta` returns `ENOTSUP`; device,
CRC, journal, verification, or rollback failures return `EIO`.

The API performs no dry-run. The service must call its dry-run/preflight path
before requesting activation and must durably advance its own SET_ACTIVE plan
state after this function returns success.
