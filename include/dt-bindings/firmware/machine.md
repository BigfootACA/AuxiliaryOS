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
