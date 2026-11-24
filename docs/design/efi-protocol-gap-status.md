# EFI protocol gap status

This inventory tracks the Linux handoff, TPM and Bluetooth portions of the
EFI protocol gap work. A GUID definition or a kernel backend does not by
itself mean that an EFI protocol is provided.

| Area | Component | Status and remaining work |
| --- | --- | --- |
| Linux handoff | EFI loader reservations | `1d496f9d1` removes only FDT memory-reservation entries covered by protected EFI map types, retains uncovered entries, rejects overlap, and fails closed. The exact-tip explicit loader and DtFixup reservation tests pass on `.56` TCG SMP1; the final `.52` KVM run is the separate 340/0 full suite and does not claim these explicit selectors. Physical hardware remains unverified. |
| Linux handoff | LoadFile2 initrd | `b5eacdf28` adds the duplicate-path regression fixture. QEMU focused SMP1/SMP4 probes pass for size negotiation, BootPolicy, payload, no-initrd runs, descriptor position, concurrent access isolation and nested image ownership. A real systemd-boot/Linux initrd handoff remains unverified pending the separate large-image LoadImage fix tip. |
| Linux handoff | DtFixup | `79c129a9e` implements DtFixup with atomic reservation and configuration-table updates; `9511eabd8` removes caller `rng-seed` and `kaslr-seed` even when no RNG protocol exists. Final explicit DtFixup, seed, memory and reservation tests pass. Platform-fixture, EFI-boot-map, systemd-boot and hardware validation remain open. |
| Linux handoff | RNG | `4e96c5215` offers raw, SP800-90 CTR-256 and Arm RNDR when the sources are available. QEMU KVM SMP1/SMP4 tests pass; RNDR hardware and reseed/removal races remain unverified. |
| Linux handoff | SMBIOS | `0ca44127c` provides enumeration and record mutation with retained SMBIOS2/3 configuration views. `4146f0e8d` reuses the published configuration array and memory-attributes table to avoid retaining a new page view per update. Exact-tip focused SMBIOS SMP1 and native EFI fixture tests pass on `.56` TCG; no exact-tip SMP4 SMBIOS run is claimed. Real Linux handoff, hardware, long-running memory pressure and concurrent teardown remain unverified. |
| Linux handoff | Hash v1 | `b8457ff3f` provides a service binding and child protocol for the six padded algorithms; `6be411898` validates the complete caller GUID range before copying. The final explicit boundary test passes 3/0. Extend and no-padding algorithms remain unsupported; Hash2 has a different output ABI. |
| Linux handoff | ResetSystem and ResetNotification | `d2aeab5e7` implements boot-stage notification and authorized reset. Reset notification was not rerun at exact tip `480a4d7e2`; no exact-tip SMP1/SMP4 reset coverage is claimed. Concurrent teardown, non-ARM builds and hardware remain unverified. |
| Linux handoff | Timestamp | `8125e27d1` provides the ARM architectural-counter provider. Native ABI and timing checks pass on QEMU KVM SMP1 and SMP4; hardware remains unverified. |
| TPM | TCG2 and event log | `7101b99ac` keeps TCG2 unpublished even when a TPM identity is discovered until event history and Final Events exist, and denies raw PCR-changing SubmitCommand requests. The no-TPM and injected-identity explicit tests pass; no TPM, swtpm or synthetic log is installed. Measured boot is intentionally unavailable. GetEventLog, HashLogExtendEvent/PCR extension, event-log provenance, Final Events retention, MOR and real-device operation remain unimplemented or unverified. |
| TPM | TrEE and MOR | TCG2 and the TrEE protocol are intentionally not published while event history and Final Events are incomplete. Measured boot is therefore unavailable; MOR, reset-memory-clearing semantics and complete TCG2 handoff remain open. |
| Bluetooth | Config | `e79ed6613` publishes Bluetooth Config and LE Config when a shared HCI controller exists. Final explicit initialization, local-address and guarded management tests pass. Scan result callbacks, pairing callbacks, persistent key callbacks and complete LE data plumbing remain open. |
| Bluetooth | LE Config | `e79ed6613` publishes the EDK2 LE Config ABI with the shared controller. It currently covers initialization and local address queries; LE scan results, connection parameters, SMP callbacks and key storage remain open. |
| Bluetooth | HC | `bc9b86c2e` provides synchronous HCI command/event and ACL operations over the shared HCI controller with authorization and event isolation. Final explicit HC, access and event tests pass: 12/0, 3/0 and 13/0. Async and SCO methods are unsupported. Controller ownership, overflow and teardown races, send timeout semantics, ACL connection ownership and concurrent hot-removal races remain open. |
| Bluetooth | IO | `b1c517d5b` publishes the EDK2 Bluetooth IO and service binding ABIs when a shared HCI controller exists. Final explicit ABI discovery, authorization and no-child-connection checks pass. L2CAP child ownership, receive queues, callbacks and SDP still need core connection support and a virtual peer. |
| Bluetooth | Attribute | `8fcf7c9e2` publishes the EDK2 Bluetooth Attribute and service binding ABIs when a shared HCI controller exists. Final explicit ABI discovery, authorization and no-GATT-connection checks pass. ATT requests, notifications, service discovery and GATT records remain unsupported until a connection-owned ATT backend exists. |

TCG2 and TrEE must remain unpublished when no TPM is present or when a TPM
identity is discovered without complete event history. Remaining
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
valid requests until the physical-presence backend can process them. The
positive TCG2 tests remain gated until event logging and the Final Events table
are implemented and can be restored with an end-to-end measured-boot test.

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
