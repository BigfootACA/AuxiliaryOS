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
libauxinstall's test binding, test manifest key, active slot A, and a
persistent journal outside the target. The seed is a 32 MiB GPT image
attached as a virtio block device.

    O=/path/to/build RUN_TEST_GROUPS=auxinstall-e2e utils/run-tests.sh -k

To keep or supply a bundle, select a new directory for the example:

    python3 utils/fixtures/auxinstall/prepare.py /path/to/bundle
    O=/path/to/build AUXINSTALL_E2E_BUNDLE=/path/to/bundle \
        RUN_TEST_GROUPS=auxinstall-e2e utils/run-tests.sh -k

The bundle directory contains AUXINSTALL1.manifest, its named files, a seed
raw disk and case.json. Offsets are bytes from the start of the disk. Obtain
the range from the inactive target partition in the seed GPT. The SHA-256 is
of the plaintext expected in that range. For example:

    {"disk":"seed.raw","interrupt_file":"boot.img.enc","offset":6291456,"size":2097189,"sha256":"<64 lowercase hex digits>"}

Use a multi-chunk image. During install the provider withholds a READ after
the first MiB and disconnects the private ADB transport. On reconnection
the host checks both status interfaces, runs resume on a new provider and
checks the disk after QEMU exits. A second VM interrupts the same install
on a fresh copy and verifies that abort persists result 11. Neither VM opens
the seed disk for writing.

The generated case verifies report MACs with the public test-only report key
and serial digest from the vectors. For custom cases without
`test_attestation`, the driver checks the attestation fields and result code.
Production report keys stay with the device and signing service.

The smaller provider wire test uses an ordinary R14 QEMU image and compares
the guest's captured binary replies byte for byte. Run it by itself with
`RUN_TEST_GROUPS=auxinstall-wire`. It does not run an installer transaction.
