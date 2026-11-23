# EFI protocol gap status

This inventory tracks the Linux handoff, TPM and Bluetooth portions of the
EFI protocol gap work. A GUID definition or a kernel backend does not by
itself mean that an EFI protocol is provided.

| Area | Component | Status and remaining work |
| --- | --- | --- |
| Linux handoff | EFI loader reservations | `ceccea44f` removes all FDT memory-reservation entries in reverse order, leaving the UEFI memory map as the source of reserved regions. The four-entry regression and loader selftest pass on QEMU KVM SMP1/SMP4. Physical hardware remains unverified. |
| Linux handoff | LoadFile2 initrd | `b5eacdf28` adds the duplicate-path regression fixture. QEMU focused SMP1/SMP4 probes pass for size negotiation, BootPolicy, payload, no-initrd runs, descriptor position, concurrent access isolation and nested image ownership. A real systemd-boot/Linux initrd handoff remains unverified pending the separate large-image LoadImage fix tip. |
| Linux handoff | DtFixup | `79c129a9e` implements DtFixup with atomic reservation and configuration-table updates. `.52` KVM focused tests pass for DtFixup SMP4, memory SMP1/SMP4, provider dependencies SMP1/SMP4 and reservation failure paths. DtFixup SMP1 attempts that timed out before guest serial output were infrastructure queue timeouts. Seed, platform-fixture, EFI-boot-map, systemd-boot and hardware validation remain open. |
| Linux handoff | RNG | `4e96c5215` offers raw, SP800-90 CTR-256 and Arm RNDR when the sources are available. QEMU KVM SMP1/SMP4 tests pass; RNDR hardware and reseed/removal races remain unverified. |
| Linux handoff | SMBIOS | `0ca44127c` provides enumeration and record mutation with retained SMBIOS2/3 configuration views. `4146f0e8d` reuses the published configuration array and memory-attributes table to avoid retaining a new page view per update. Focused SMP1/SMP4 and native EFI fixture tests pass; real Linux handoff, hardware, long-running memory pressure and concurrent teardown remain unverified. |
| Linux handoff | Hash v1 | `b8457ff3f` provides a service binding and child protocol for the six padded algorithms. Extend and no-padding algorithms return unsupported; Hash2 has a different output ABI. SMP1 and SMP4 native fixtures pass. |
| Linux handoff | ResetSystem and ResetNotification | `d2aeab5e7` implements boot-stage notification and authorized reset. QEMU KVM SMP1/SMP4 tests cover registration, denied reset and callback before shutdown; concurrent teardown, non-ARM builds and hardware remain unverified. |
| Linux handoff | Timestamp | `8125e27d1` provides the ARM architectural-counter provider. Native ABI and timing checks pass on QEMU KVM SMP1 and SMP4; hardware remains unverified. |
| TPM | TCG2 and event log | `3a37b4231` publishes TCG2 only after a real identified TIS `/dev/tpm0` is discovered. The provider implements GetCapability, SubmitCommand and GetActivePcrBanks; event-log methods and valid SetActivePcrBanks requests return unsupported. On `.52` and `.56` no TPM exists, so no-device SMP1/SMP4 tests publish neither TCG2 nor Final Events. Event history, HashLogExtendEvent/PCR extension, event-log provenance, Final Events retention, MOR and real-device operation remain unimplemented or unverified. No synthetic TPM or log is used. |
| TPM | TrEE and MOR | The TCG2 provider accepts the shorter TrEE 1.0 capability prefix when a real TPM is present. MOR, reset-memory-clearing semantics and complete TCG2 handoff remain open. |
| Bluetooth | Config | `e79ed6613` publishes Bluetooth Config and LE Config when a shared HCI controller exists. Initialization, local address queries and management power/discovery/connect requests are covered by focused SMP1/SMP4 tests. Scan result callbacks, pairing callbacks, persistent key callbacks and complete LE data plumbing remain open. |
| Bluetooth | LE Config | `e79ed6613` publishes the EDK2 LE Config ABI with the shared controller. It currently covers initialization and local address queries; LE scan results, connection parameters, SMP callbacks and key storage remain open. |
| Bluetooth | HC | `bc9b86c2e` provides synchronous HCI command/event and ACL operations over the shared HCI controller with authorization and event isolation. `.56` TCG focused HC, access and event tests pass on SMP1/SMP4: 12/0, 3/0 and 13/0. Async and SCO methods are unsupported. Controller ownership, overflow and teardown races, send timeout semantics, ACL connection ownership and concurrent hot-removal races remain open. |
| Bluetooth | IO | `b1c517d5b` publishes the EDK2 Bluetooth IO and service binding ABIs when a shared HCI controller exists. ABI discovery, authorization and the no-child-connection failure path pass on `.52` KVM SMP1/SMP4. L2CAP child ownership, receive queues, callbacks and SDP still need core connection support and a virtual peer. |
| Bluetooth | Attribute | `8fcf7c9e2` publishes the EDK2 Bluetooth Attribute and service binding ABIs when a shared HCI controller exists. ABI discovery, authorization and the no-GATT-connection failure path pass on `.52` KVM SMP1/SMP4. ATT requests, notifications, service discovery and GATT records remain unsupported until a connection-owned ATT backend exists. |

No TPM protocol should be installed when no TPM is present. Remaining
validation includes a device-tree consumer, a real TPM handoff, and a virtual
Bluetooth peer exercising discovery, pairing, L2CAP and GATT. Bluetooth Config,
LE Config, IO and Attribute now have guarded ABI providers; their complete
callback, connection and peer behavior remains open.
Linux's EFI stub constructs its own TPM event-log configuration table from
TCG2 GetEventLog and the final-events table; those firmware interfaces must
therefore describe real measurements and retain the log through handoff.
The TPM and its PCRs are shared across EFI domains and other native users;
independent per-domain logs cannot by themselves account for other users or
measurements that happened before this provider started. Publication needs
an explicit ownership and provenance design, not an invented boot history.
The draft rejects invalid PCR bank selections but returns unsupported for
valid requests until the physical-presence backend can process them.

The Bluetooth providers hold a reference to a registered controller for each
provider instance. Sharing a controller requires authorization and isolation of
its commands, connections and events. Config, LE Config, IO and Attribute
publish only the operations backed by the current core; unbacked connection
operations return `EFI_UNSUPPORTED`.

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
