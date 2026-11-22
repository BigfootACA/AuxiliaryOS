# EFI protocol gap status

This inventory tracks the Linux handoff, TPM and Bluetooth portions of the
EFI protocol gap work. A GUID definition or a kernel backend does not by
itself mean that an EFI protocol is provided.

| Area | Component | Status and remaining work |
| --- | --- | --- |
| Linux handoff | EFI loader reservations | The loader removes all FDT memory-reservation entries in reverse order, leaving the UEFI memory map as the source of reserved regions. The four-entry regression and the loader selftest pass on QEMU KVM SMP1/SMP4. Physical hardware remains unverified. |
| Linux handoff | LoadFile2 initrd | `34e3e6e41` carries the duplicate-path regression fixture. QEMU focused SMP1/SMP4 probes pass for size negotiation, BootPolicy, payload, no-initrd runs, descriptor position, concurrent access isolation and nested image ownership. A real systemd-boot/Linux initrd handoff remains unverified. |
| Linux handoff | DtFixup | Implemented in `34e3e6e41` with atomic reservation and configuration-table updates. `.52` KVM focused tests pass for DtFixup SMP4, memory SMP1/SMP4, provider dependencies SMP1/SMP4 and the reservation failure paths. DtFixup SMP1 attempts that timed out before guest serial output were infrastructure queue timeouts. Seed, platform-fixture, EFI-boot-map, systemd-boot and hardware validation remain open. |
| Linux handoff | RNG | Raw, SP800-90 CTR-256 and Arm RNDR are offered when their sources are available. QEMU KVM SMP1/SMP4 tests pass; RNDR hardware and reseed/removal races remain unverified. |
| Linux handoff | SMBIOS | Enumeration and record mutation publish retained SMBIOS2/3 configuration views. Focused SMP1/SMP4 and native EFI fixture tests pass; real Linux handoff, hardware, long-running memory pressure and concurrent teardown remain unverified. Configuration mutations have a per-domain view budget. |
| Linux handoff | Hash v1 | Service binding and child protocol provide the six padded algorithms. Extend and no-padding algorithms return unsupported; Hash2 has a different output ABI. SMP1 and SMP4 native fixtures pass. |
| Linux handoff | ResetSystem and ResetNotification | Boot-stage notification and authorized reset are implemented. QEMU KVM SMP1/SMP4 tests cover registration, denied reset and callback before shutdown; concurrent teardown, non-ARM builds and hardware remain unverified. |
| Linux handoff | Timestamp | ARM architectural-counter provider. Native ABI and timing checks pass on QEMU KVM SMP1 and SMP4; hardware remains unverified. |
| TPM | TCG2 and event log | `84d4174de` publishes TCG2 only after a real identified TIS `/dev/tpm0` is discovered. On this host no TPM exists, so `.56` SMP1/SMP4 no-TPM tests pass and publish neither TCG2 nor Final Events. Event history, PCR extension, event-log provenance, Final Events retention and MOR are not implemented or verified; no synthetic TPM or log is used. |
| TPM | TrEE and MOR | The provider accepts the shorter TrEE 1.0 capability prefix when a real TPM is present. MOR, reset-memory-clearing semantics, and complete TCG2 handoff remain open. |
| Bluetooth | Config | Missing provider. Scanning, pairing, connections and persistent keys need Bluetooth stack and service integration. |
| Bluetooth | LE Config | Missing provider. LE discovery, connection and key management need Bluetooth stack and service integration. |
| Bluetooth | HC | `T10` implementation provides the UEFI Bluetooth HC ABI over the shared HCI controller with authorization and event isolation. `.56` TCG focused HC, access and event tests pass on SMP1/SMP4: 12/0, 3/0 and 13/0. Controller ownership, overflow and teardown races, send timeout semantics, ACL connection ownership, asynchronous callbacks and concurrent hot-removal races remain open. |
| Bluetooth | IO | Missing provider and service binding for L2CAP connections. |
| Bluetooth | Attribute | Missing provider and service binding for the GATT client. |

No TPM protocol should be installed when no TPM is present. Remaining
validation includes a device-tree consumer, complete TPM handoff with and
without a TPM, and a virtual Bluetooth peer exercising pairing and GATT.
Linux's EFI stub constructs its own TPM event-log configuration table from
TCG2 GetEventLog and the final-events table; those firmware interfaces must
therefore describe real measurements and retain the log through handoff.
The TPM and its PCRs are shared across EFI domains and other native users;
independent per-domain logs cannot by themselves account for other users or
measurements that happened before this provider started. Publication needs
an explicit ownership and provenance design, not an invented boot history.
The draft rejects invalid PCR bank selections but returns unsupported for
valid requests until the physical-presence backend can process them.

The Bluetooth HC provider holds a reference to a registered controller for
each provider instance. Sharing a controller also requires authorization and
isolation of its commands, connections and events. Bluetooth Config, LE Config,
Bluetooth IO and Bluetooth Attribute remain missing providers.

LoadFile2 snapshots a nonempty initrd of at most 1 GiB before
starting the EFI image. It preserves the source descriptor's file offset and
associates the snapshot with the owning Run until that Run exits.

The DT reservation draft limits one request to 4096 ranges and 1,048,576
page references, counting overlaps more than once. Larger requests return
out-of-resources. It currently accepts only guest AllocatePages memory of
boot-services-data or loader-data type, and rejects other memory. Its limits and
ownership model need review against real device trees before publication.
Already reserved host no-map pages may also be recognized without adding an
overlapping descriptor or mapping them to the guest. Other host reservations
and changes to the host physical map require further investigation.
Physical-map normalization now rejects capacity overflow without discarding
existing ranges (`82aded59e`). Early protected or no-map registration policy
and target hardware remain outside this EFI protocol round.
