# What may be done with the Android userdata

On a boot with `qcom_qtee.query=keymint-ro-fbe` the kernel mounts the decrypted Android userdata
read-only on `/android-data` and publishes it as `/system/storage/AndroidData`. AuxiliaryOS never
writes it. Three things go beyond reading, and each is off by default:

| Option | Effect | Boot parameter | Setting (confd, namespace `system`) |
| --- | --- | --- | --- |
| `vhdx-scan` | map its VHDX files as read-only disks | `vhdmap.scan` | `/storage/android-data/vhdx-scan` |
| `key-handoff` | hand its wrapped keys to the next OS | `qcom_ufs.key_handoff` | `/storage/android-data/key-handoff` |
| `next-os-write` | let that OS write the blocks of the mapped VHDX files | `qcom_ufs.key_handoff_write` | `/storage/android-data/next-os-write` |

`next-os-write` needs `key-handoff` and is switched on separately. Switching `key-handoff` off takes
it along, and it does not come back with the keys.

## Interface

| Member | Kind | Access | Value |
| --- | --- | --- | --- |
| `Options` | property | 0444 | `{option: {enabled: bool, source: "off"\|"boot"\|"config"\|"runtime", error: int}}` |
| `Enable`, `Disable` | method | 0500 and below | `{option: string}` |
| `Scan` | method | 0500 and below | none; one scan now, whatever `vhdx-scan` says |
| `Changed` | channel | 0444 | `{reason: "state"\|"option"\|"scan", option: string}` |

The methods look at the caller of each call. They take full root only: uid 0 with the admin role and
every capability, in the initial user namespace (source `runtime`), or the `android-data` service,
which applies the settings (source `config`). adb root, adb shell, apps and other services get
`EACCES`. Other errors: `EPERM` when the boot parameter says 0 or `next-os-write` lacks
`key-handoff`, `EBUSY` once a handoff started, `ENODEV` for `Scan` before the mount.

    busctl call /system/storage/AndroidData Enable '{"option":"key-handoff"}'
    confctl set /storage/android-data/key-handoff true

`error` is an errno, 0 for none. For `key-handoff` and `next-os-write` it says why the last handoff
went on without the keys, or why no handoff of this boot can carry them; `enabled` stays as chosen.
`Changed` tells once, as an `option` event of `key-handoff`, when it changes.

A choice made through the methods lasts for this boot. A setting is saved and applied on every boot,
and again whenever it changes; a missing value, one that is not a boolean, or no confd means off.

Who wins, first to last:

1. The boot parameter 0: off, and nothing switches it on.
2. A choice made through the methods.
3. The setting. It neither overrides 2 nor switches off what the boot parameter 1 switched on.

confd refuses with `EACCES` any change of these three settings, by whatever method or parent path,
unless the caller is full root as above, or esysmgr restoring the saved configuration.

That guards the settings, not their file: any uid 0 can write `/data/auxiliaryos/config.json`
directly, and the next boot applies it. uid 0 can also write the kernel's memory through `/dev/mem`,
so this is no wider than what it has. Closing it needs a MAC rule that leaves the file to confd and
esysmgr.

## The key page

The ACPI tables are made once at boot, so every boot with the FBE probe reserves and describes the
page, all zero, unless `qcom_ufs.key_handoff=0`. The next OS finds no keys in a zero page.

The page is filled while a handoff is prepared, with the keys the view holds at that time: the
metadata key, the DE keys, and the CE key only if CE is unlocked. It is wiped when the handoff is
cancelled or fails, and when an option changes. From the start of a handoff no option changes and CE
is not unlocked. If userdata is unmounted after the page was filled, the unmount wipes the page and
the handoff fails. Switching `vhdx-scan` off stops further scans; disks already mapped stay.

The keys in the page are wrapped, but uid 0 can read them there through `/dev/mem`, as it can read
the kernel's own copy.
