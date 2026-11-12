# Firmware variable policy

The kernel authorizes Boot, EfiVariables and EfiSetVariable using their
bootadmin group permissions, including supplementary membership. Queued calls
are checked again against current method permissions using captured kernel
credentials.

EfiSetVariable permits only the EFI global namespace and Boot####, Driver####,
BootOrder, DriverOrder, BootNext, Timeout and OsIndications. This grants control
over firmware driver options and OS indication policy as well as boot options.
Security databases and arbitrary vendor variables are excluded. Values use
nonvolatile, boot-service and runtime attributes. Deletion requires zero data;
append is validated against the complete existing value under the kernel lock.

The firmware variable object at /kernel/efi/firmware/variables is restricted to
the manager-declared bootmgrd service identity. A uid of zero alone cannot use
it. Missing platform runtime services return EOPNOTSUPP. The EFI domain variable
store at /kernel/efi/variables remains the emulated firmware store.

Tests name mock daemon checks separately from OVMF firmware checks. Firmware
tests use a fresh OVMF store and the normal daemon with its default backend.
Primary and supplementary bootadmin clients call its public methods for writes,
append and deletion; nonmembers are denied. A trusted observer checks firmware
readback, read-only BootCurrent enumeration and direct service identity denial.
All native variable callers, including the RTC driver, share one runtime lock.
