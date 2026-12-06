# Web Installer QEMU regression

Run from an integrated device build containing the R14 TCP launcher, auxfs,
the installer service and its localabstract status service. The host uses
Python 3.11+ and the Android adb client. The image must trust the fixture
signer and support the fixture disk and transaction journal. The provider
serves the signed envelope and artifact bytes unchanged, including seals.
Signature, content and binding checks run on the device.

The focused group builds a temporary example bundle with clang's wasm32 target,
wasm-ld, sfdisk and Python cryptography. Its module asks the
service to write and verify signed item zero. Configure the guest with
libauxinstall's test binding, test manifest key, and a persistent journal
outside the target. The resume VM boots as slot A and the abort VM as slot B
through `androidboot.slot_suffix`; the logical `boot` label must resolve to
the other slot's partition each time. The seed is a 32 MiB GPT image
attached as a virtio block device.

    O=/path/to/build RUN_TEST_GROUPS=auxinstall-e2e utils/run-tests.sh -k

To keep or supply a bundle, select a new directory for the example:

    python3 utils/fixtures/auxinstall/prepare.py /path/to/bundle
    O=/path/to/build AUXINSTALL_E2E_BUNDLE=/path/to/bundle \
        RUN_TEST_GROUPS=auxinstall-e2e utils/run-tests.sh -k

The bundle directory contains AUXINSTALL1.manifest, its named files, a seed
raw disk and case.json. Offsets are bytes from the start of the disk. Give
the start of both slot partitions in the seed GPT. The SHA-256 is of the
plaintext expected in the inactive slot's range. For example:

    {"disk":"seed.raw","interrupt_file":"boot.img.enc","offsets":{"a":1048576,"b":5242880},"size":2097189,"sha256":"<64 lowercase hex digits>"}

Use a multi-chunk image. During install the provider withholds a READ after
the first MiB. While the worker is blocked, the host sends a second install
and a resume command and expects the busy exit code 8 for both. It then
disconnects the private ADB transport. On reconnection
the host checks both status interfaces, holds idle clients to the shell
user's share of the service's sessions, and expects the transaction exit code 9
for an install while the interrupted transaction is unfinished. It runs resume
on a new provider, then installs the same plan signed with the next version
(`newer.manifest`) on the same guest, which must complete in a journal of its
own. The original manifest is now below the floor: a provider offering it is
refused by the mount helper, the host watches the guest's process list until
the relay and its helpers are gone, and a provider with the newer manifest
must then mount. The disk is checked after QEMU exits. A second VM interrupts the same install
on a fresh copy and verifies that abort persists result 11. After each VM the
host checks that the running slot's range is unchanged. A third VM gets a
provider that flips one byte of the second chunk after the digest pass; the
install must stop in front of that chunk and leave the rest of the partition
untouched. A fourth VM has no board serial and must refuse preflight. No VM
opens the seed disk for writing.

The generated case verifies report MACs with the public test-only report key
and serial digest from the vectors. For custom cases without
`test_attestation`, the driver checks the attestation fields and result code.
Production report keys stay with the device and signing service.

The smaller provider wire test uses an ordinary R14 QEMU image and compares
the guest's captured binary replies byte for byte. Run it by itself with
`RUN_TEST_GROUPS=auxinstall-wire`. It does not run an installer transaction.
