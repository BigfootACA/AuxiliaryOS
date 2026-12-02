# Machine descriptions

`data/smbios/*.dts` are the built-in machine descriptions. Each file describes
one machine or SoC family, with root compatible `auxiliaryos,smbios-machine`,
and is embedded in the kernel. The `match-*` children and the selection order
are described in [smbios.md](smbios.md); the same selected description serves
every consumer, so a machine is identified by the same rules whether its running
FDT is a mainline or a vendor tree. Neither tree has to be modified.

C code contains no machine identification. Drivers read the selected description
through `machine_description()` and `machine_description_node(path)` from
`include/kernel/firmware/machine.h`. The description is read-only and lives for
the whole run. Only the embedded description is consulted for device data; an
external `smbios_dtb` replaces SMBIOS tables only.

## Root nodes

- `/smbios`: SMBIOS tables, see [smbios.md](smbios.md).
- One node per device class, beside `/smbios`, for machine data that neither
  the mainline nor the vendor device tree carries. Each such node has a
  `compatible` list naming the controllers it applies to; a driver uses it only
  when its device is compatible with one of those strings.

## `bluetooth`

Applies to Qualcomm UART Bluetooth controllers (`btqca`).

- `qcom,nvm-overrides`: a byte string of records that rewrite the controller's
  main NVM after the driver has applied its own transport settings. Each record is:

  | Field | Size | Meaning |
  |---|---|---|
  | tag | 2, big endian | NVM tag id |
  | offset | 2, big endian | byte offset inside the tag's data |
  | length | 1 | number of bytes to replace, at least 1 |
  | old | length | bytes the NVM must contain |
  | new | length | replacement bytes |

  A record is applied only when the tag exists, `offset + length` fits the tag
  and the current bytes equal `old`. Otherwise it is skipped with a warning,
  so a different NVM release is never patched blindly. A truncated record ends
  the list. Peripheral NVMs are never rewritten.

### Vendor HAL rewrites that are not applied

The Qualcomm Android HAL rewrites more NVM data per device. Only what was
measured to matter is described; the rest is listed here for reference:

- per-channel gain and RSSI compensation tables (tags 35, 39, 86, 87, 173, 178,
  211, 217 on the Brahma NVM);
- calibration data appended from `/data/vendor/bluetooth/calibration.bin`.
