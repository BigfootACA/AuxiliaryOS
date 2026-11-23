# SMBIOS machine descriptions

Descriptions follow DSP0134 3.8/3.9 and are compiled with CPP and dtc. Each
`data/smbios/*.dts` is one machine description, with root compatible
`auxiliaryos,smbios-machine`. C contains no machine identification rules.
The same descriptions also carry device data; see [machine.md](machine.md).
The exact named-field schema, including offset, width and introduction version,
is `kernel/firmware/tables/smbios-schema.h`. All standard types 0–46, 126 and
127 have named representations. Packed bit fields are unsigned scalar values
with the field's SMBIOS width; no C bit-field layout is used for serialization.

## Selection

A root `match-*` child describes one alternative. Every property must match
the running FDT root byte for byte, except `compatible`, where every listed
string must occur in the running root's list, and `board`, which is one
non-empty string compared with the `board=` value of the kernel command line.
An alternative with `board` never matches when `board=` is absent. Use it for
machines whose FDT root is shared with other designs (reference-design model
and board-id). Empty alternatives, malformed string lists and more than one
`board` in an alternative are invalid. The `board=` value is one token of
`A-Z a-z 0-9 , . _ + -` that fits the command line value buffer; an empty,
repeated, overlong or otherwise spelled `board=` is ignored with a warning that
names the reason, and selection then uses the FDT root alone. A
description without alternatives applies universally; this is useful for
explicitly loaded external descriptions.

Selection order is:

1. External description from `smbios_dtb=PATH` or `smbiosctl load PATH`.
2. With `board=`, the embedded description whose `board` alternative matches,
   by the same `fallback` rules as below. If none matches, a warning is logged
   and selection continues with the root rules.
3. First embedded description matching the root without the root boolean
   `fallback`; `board` alternatives are not considered here.
4. Matching `fallback` with the smallest compatible index in the running root.
5. The original generator or the firmware table that it would have inherited.

An invalid boot override logs an error and tries the embedded/default path.
An invalid runtime override returns an error and preserves the published table.
`smbiosctl clear` removes the external override and reselects the embedded/default
path; the boot command-line override is not reapplied by clear. Loading and
clearing are serialized, root-only IPCBUS operations. Existing EFI domains hold
independent copies; subsequent EFI domains receive the replacement snapshot.

All files are loaded using the VFS, including supported filesystem URLs such as
`vfat://[block:partlabel:NAME]/smbios.dtb`. No additional transport is introduced.

## Structure nodes

`/smbios/version = <major minor docrev>` selects the SMBIOS entry-point version.
The supported range is 2.0–2.8 and 3.0–3.9. Each `table@HEX` child has
`type = <SMBIOS_TYPE_...>`; its unit address is the SMBIOS handle, in hexadecimal,
below ff00. Handles must be unique, including differently spelled unit addresses.
Phandles must be valid and unique. There is at most one explicit type 127, which
is emitted last; otherwise the translator appends it.

Handle convention for includes: reserve 0000–003f for machine structures,
0040–00ff for shared SoC structures, and 0100–feff for additional structures.
These ranges are an authoring convention, not a restriction on external files.
All generated handles are relocated if necessary. The shared CPU label is `cpu`
at `table@40`; an includer can override `&cpu { processor-version = "..."; };`.
SM8750P and QCS8750 include SM8750 and override version/part number. The variant
is chosen by the include, with no SoC-ID probing.

Property names follow the spec in lower-case kebab-case. `type` always denotes
the SMBIOS structure number: the Type field of chassis, pointing devices and
management devices uses `chassis-type` or `device-type` to avoid ambiguity.
Numeric suffixes use `-2`, for example `processor-family-2`. EDK2's historical
ConfiguredMemoryClockSpeed spelling is `configured-memory-speed`.

- STRING: one DT string; equal strings share an index. An empty string means
  unspecified. The string set always has its double-NUL terminator.
- BYTE/WORD/DWORD: one cell, checked against the unsigned width.
- QWORD: exactly two cells, or `/bits/ 64 <...>`, serialized little endian.
- UUID: canonical textual UUID, encoded in SMBIOS 2.6+ byte order.
- Fixed byte array: `[ ... ]` of exactly the declared width. Examples include
  `bios-characteristics-extension-bytes`, reserved arrays and TPM `vendor-id`.
- Handle: one phandle cell referring to another table node, not a numeric SMBIOS
  handle. The referenced node may occur later in the file.

Fields newer than `version` are validated but omitted from the formatted area
and string set. Variable counts/lengths and type 31's checksum are derived.
Older type 42 descriptions omit the 3.2 interface-data length/count extension.
Unknown properties and incompatible raw/named mixtures are errors. The maximum
DTB/table allocation is one MiB; the SMBIOS formatted length remains one byte.

## Partial replacement and generated references

A described type replaces **all** structures of that type from the original
generator. Every other type retains its original structures. Generated handles
are allocated without collisions and all their handle fields are remapped.
Replacement instances correspond by their DT sibling order to generated
instances of that type. Optional references to removed instances become ffff.

Omitted scalar handle fields inherit the corresponding generated record's
reference when available. Thus a described type 4 with no cache handle properties
still links to the generated caches, and a generated type 17/19 links to a
described type 16. Otherwise an omitted handle is ffff. To explicitly select a
retained generated record, use `FIELD-type = <TYPE ZERO_BASED_INDEX>` instead of
`FIELD`: e.g. `physical-memory-array-handle-type = <16 0>`. This form fails if the
type is replaced or the requested instance does not exist. Explicit phandles
always select described records.

The no-description path calls the unchanged per-type emitters in the original
order and does not pass through the translator. Its host selftest compares
against `kernel/tests/task/smbios-baseline.bin`, captured from the original
generator with deterministic CPU/platform stubs and the baseline root fixture.

## Variable data

Children are serialized in DT sibling order. A child can have the named fields
below, and no grandchildren. Counts, entry lengths, block lengths and array
lengths are computed; do not supply them as properties.

| Type | Form | Properties |
| --- | --- | --- |
| 2 | `contained-object-handles = <&a &b>` | Contained object handles |
| 3 | `element@N` | `contained-element-type`, `contained-element-minimum`, `contained-element-maximum`; three bytes per element. `sku-number` is on the parent after the elements. |
| 5 | `memory-module-configuration-handles = <&a>` | Parent `enabled-error-correcting-capabilities` follows the handle array. |
| 9 | `peer@N` | `segment-group-number`, `bus-number`, `device-function-number`, `data-bus-width`. Parent `slot-information`, `slot-physical-width`, `slot-pitch`, `slot-height` follow peers. |
| 10 | `device@N` | `device-type`, `description-string` |
| 11, 12 | `strings = "a", "b"` | String count derived from the de-duplicated string set |
| 13 | `strings = "enUS", "zhTW"` | Installable language strings, with parent `current-language` selecting a string |
| 14 | `item@N` | `item-type`, `item-handle` (or `item-handle-type`) |
| 15 | `event@N` | `log-type`, `data-format-type`; two bytes per descriptor |
| 32 | Parent `boot-status-data = [...]` | Additional bytes following `boot-status` |
| 37 | `device@N` | `device-load`, `device-handle` (or `device-handle-type`) |
| 40 | `entry@N` | `referenced-handle`, `referenced-offset`, `string`, nonempty `value = [...]` |
| 42 | Parent `interface-type-specific-data = [...]` | At least four bytes. Children `protocol@N`: `protocol-type`, `protocol-type-data = [...]`. Data length and protocol count are derived. |
| 43 | Parent named fields | Four-byte `vendor-id`, spec version, firmware versions, description, characteristics, OEM value; no implicit vendor extension |
| 44 | Exactly one `processor@N` child | `processor-architecture-type`, `processor-specific-data = [...]`; block length excludes its two-byte header |
| 45 | `associated-component-handles = <&a &b>` | Parent firmware strings, version/ID formats, image size, characteristics and state |
| 46 | Parent named fields | `string-property-id`, `string-property-value`, `parent-handle` |

The processor ID/signature/features composite uses `processor-id` (QWORD); BIOS
characteristics, processor voltage/status/characteristics, memory capability,
cache SRAM, slot, probe and supply composites are width-checked numeric fields.
Protocol payloads, type 40 values and architecture-specific processor payloads
are byte arrays because EDK2 does not define their internal layouts.

## Runtime fill

`fill-from-system` is a string list of field names. A field cannot also have an
explicit value. Values are copied from the unmodified original generator's
runtime/platform view, with string indices rebuilt. `system-index = <N>` selects
the source instance (default: the described instance's index within its type).
Unknown sources remain unknown according to the original generator; they are
not fabricated. Missing source records cause rejection.

| Type | Supported field names |
| --- | --- |
| 1 | `serial-number`, `uuid` |
| 2, 3 | `serial-number` (the system/platform serial source) |
| 4 | `processor-id`, `max-speed`, `current-speed`, `core-count`, `core-enabled`, `thread-count`, `processor-characteristics`, `core-count-2`, `core-enabled-2`, `thread-count-2`, `thread-enabled` |
| 7 | `maximum-cache-size`, `installed-size`, `maximum-cache-size-2`, `installed-size-2` |
| 16 | `maximum-capacity`, `number-of-memory-devices`, `extended-maximum-capacity` |
| 17 | `total-width`, `data-width`, `size`, `memory-type`, `speed`, `manufacturer`, `extended-size`, `configured-memory-speed`, `volatile-size` |
| 19 | `starting-address`, `ending-address`, `extended-starting-address`, `extended-ending-address` |

Other type/field combinations are errors. Firmware inventory, serial numbers
and UUIDs are never derived from an Android system image.

## Raw escape and control API

`raw-data = [...]` supplies only the formatted bytes following the four-byte
header; `strings = "a", "b"` supplies the string set. In raw mode string indices
are preserved, so this list is not de-duplicated. Only `type` and phandle metadata
can accompany raw data. All OEM types 128–255 use this form. Standard types also
accept raw data for extensions, but all have named schemas.

`/kernel/firmware/smbios` publishes `Load({path: STRING})`, `Clear()` and `Show()`.
`Show` returns `{source: STRING, size: INTEGER, table: BLOB}`; `table` is the raw
SMBIOS record stream. `smbiosctl show` prints handles, types, lengths and strings.
Loads from `smbiosctl` use kernel VFS semantics, so ordinary paths are absolute
or relative to the root; filesystem URLs are passed intact.

Host validation:

```
make O=... smbios-from-dt smbios-dt-selftest smbios-edk2-check
build-codex/utils/smbios-from-dt MACHINE.dtb RUNNING-ROOT.dtb OUTPUT.dump
dmidecode --from-dump OUTPUT.dump
python3 utils/run-smbios-tests.py --build build-codex
```

The host tool's `--baseline` mode captures the original generator without a
description. `smbios-edk2-check` uses an external, unmodified EDK2 include tree
specified by `EDK2_INCLUDE` and checks all 87 relevant typedefs. QEMU tests use
the same C tests as the host and also exercise the actual ipcbus command path.
